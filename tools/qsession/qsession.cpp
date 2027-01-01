// qsession: keep a shell running in the background and reattach to it later.
//
//   qsession [attach] [name]   attach to session (created if missing), default "main"
//   qsession list              list live sessions
//   qsession kill <name>       terminate a session
//
// Detach with Ctrl+\ or just drop the connection. Each session is served by
// its own background process that owns the pty and keeps the last
// kReplayBytes of raw output, which is replayed to the terminal on attach so
// the terminal's native scrollback can be used. Only one client is attached
// at a time; a new attach kicks the previous one.

#include "QsessionProtocol.h"
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <util.h>
#else
#include <pty.h>
#endif

namespace {
using namespace QsessionProtocol;

constexpr size_t kReplayBytes = 200 << 10;  // raw output replayed on attach
constexpr size_t kMaxPendingBytes = 8 << 20;// drop a client lagging this far behind

bool writeAll(int fd, const char *data, size_t size) {
    while (size > 0) {
        ssize_t n = write(fd, data, size);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return false;
        }
        data += n;
        size -= static_cast<size_t>(n);
    }
    return true;
}

bool sendMessage(int fd, MessageType type, const void *payload, uint32_t size) {
    const auto msg = message(type, payload, size);
    return writeAll(fd, msg.data(), msg.size());
}

void setCloexec(int fd) { fcntl(fd, F_SETFD, FD_CLOEXEC); }

std::string socketDir() {
    std::string dir = "/tmp/qsession-" + std::to_string(getuid());
    mkdir(dir.c_str(), 0700);
    struct stat st {};
    if (lstat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != getuid() ||
        (st.st_mode & 077) != 0) {
        fprintf(stderr, "qsession: unsafe socket directory %s\n", dir.c_str());
        exit(1);
    }
    return dir;
}

bool makeAddress(const std::string &path, sockaddr_un &addr) {
    if (path.size() >= sizeof(addr.sun_path))
        return false;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    return true;
}

int connectTo(const std::string &path) {
    sockaddr_un addr{};
    if (!makeAddress(path, addr))
        return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;
    setCloexec(fd);
    if (connect(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

// ---------------------------------------------------------------- server

class Server {
public:
    Server(int listenFd, std::string path) : listenFd_(listenFd), path_(std::move(path)) {}

    void run(termios *tio, winsize *ws) {
        int master = -1;
        child_ = forkpty(&master, nullptr, tio, ws);
        if (child_ < 0)
            return;
        if (child_ == 0) {
            const char *shell = getenv("SHELL");
            if (shell == nullptr || *shell == '\0')
                shell = "/bin/sh";
            execl(shell, shell, static_cast<char *>(nullptr));
            _exit(127);
        }
        serve(master, {});
    }

    void serve(int master, std::string history, int initialClient = -1) {
        clientFd_ = initialClient;
        ptyFd_ = master;
        history_ = std::move(history);
        // Only the server ignores these; the shell must keep default dispositions.
        signal(SIGPIPE, SIG_IGN);
        signal(SIGHUP, SIG_IGN);
        loop();
        unlink(path_.c_str());
        dropClient();
        if (newFd_ >= 0)
            close(newFd_);
        close(listenFd_);
        close(ptyFd_);// hangs up the session's terminal
        // An adopted shell is still a child of QShell.
        if (child_ > 0) {
            kill(child_, SIGHUP);
            waitpid(child_, nullptr, 0);
        }
    }

private:
    void loop() {
        char buf[16384];
        for (;;) {
            pollfd fds[4] = {{listenFd_, POLLIN, 0}, {ptyFd_, POLLIN, 0}, {-1, 0, 0}, {-1, 0, 0}};
            if (clientFd_ >= 0)
                fds[2] = {clientFd_, static_cast<short>(POLLIN | (pending_.empty() ? 0 : POLLOUT)),
                          0};
            if (newFd_ >= 0)
                fds[3] = {newFd_, POLLIN, 0};
            if (poll(fds, 4, -1) < 0) {
                if (errno == EINTR)
                    continue;
                return;
            }
            if ((fds[1].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
                ssize_t n = read(ptyFd_, buf, sizeof(buf));
                if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN))
                    return;// shell exited
                if (n > 0)
                    onOutput(buf, static_cast<size_t>(n));
            }
            if (clientFd_ >= 0 && fds[2].fd == clientFd_) {
                if ((fds[2].revents & POLLIN) != 0) {
                    ssize_t n = read(clientFd_, buf, sizeof(buf));
                    if (n <= 0) {
                        dropClient();
                    } else {
                        input_.append(buf, static_cast<size_t>(n));
                        if (!processInput())
                            return;
                    }
                } else if ((fds[2].revents & (POLLHUP | POLLERR)) != 0) {
                    dropClient();
                }
            }
            if (clientFd_ >= 0 && fds[2].fd == clientFd_ && (fds[2].revents & POLLOUT) != 0)
                flushPending();
            if (newFd_ >= 0 && (fds[3].revents & (POLLIN | POLLHUP | POLLERR)) != 0 &&
                !handleNewConnection())
                return;
            if ((fds[0].revents & POLLIN) != 0)
                acceptConnection();
        }
    }

    void onOutput(const char *data, size_t size) {
        history_.append(data, size);
        if (history_.size() > 2 * kReplayBytes)
            history_.erase(0, history_.size() - kReplayBytes);
        if (clientFd_ < 0)
            return;
        pending_.append(data, size);
        if (pending_.size() > kMaxPendingBytes)
            dropClient();
    }

    // A connection only becomes the attached client once it sends a resize
    // message, so `list` probes and `kill` requests don't kick the current one.
    void acceptConnection() {
        int fd = accept(listenFd_, nullptr, nullptr);
        if (fd < 0)
            return;
        if (newFd_ >= 0)
            close(newFd_);
        setCloexec(fd);
        fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
        newFd_ = fd;
        newInput_.clear();
    }

    // Returns false when the session should terminate.
    bool handleNewConnection() {
        char buf[4096];
        ssize_t n = read(newFd_, buf, sizeof(buf));
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            return true;
        if (n > 0)
            newInput_.append(buf, static_cast<size_t>(n));
        if (n > 0 && newInput_.size() < kHeaderBytes)
            return true;
        int fd = newFd_;
        newFd_ = -1;
        if (n <= 0 || newInput_[0] != MsgResize) {
            close(fd);
            return n <= 0 || newInput_[0] != MsgKill;
        }
        dropClient();// kick the previous client
        clientFd_ = fd;
        input_ = newInput_;
        size_t start = history_.size() > kReplayBytes ? history_.size() - kReplayBytes : 0;
        if (start > 0) {
            // Truncated buffer: start at a line boundary to avoid a cut escape sequence.
            size_t nl = history_.find('\n', start);
            start = nl == std::string::npos ? history_.size() : nl + 1;
        }
        pending_ = history_.substr(start);
        if (!processInput())
            return false;
        // A same-size attach won't generate SIGWINCH. Ask the foreground
        // program to redraw over the text snapshot even in that case.
        if (child_ < 0 && clientFd_ >= 0) {
            const pid_t foreground = tcgetpgrp(ptyFd_);
            if (foreground > 1)
                kill(-foreground, SIGWINCH);
        }
        return true;
    }

    void dropClient() {
        if (clientFd_ >= 0)
            close(clientFd_);
        clientFd_ = -1;
        pending_.clear();
        input_.clear();
    }

    void flushPending() {
        ssize_t n = write(clientFd_, pending_.data(), pending_.size());
        if (n > 0)
            pending_.erase(0, static_cast<size_t>(n));
        else if (n < 0 && errno != EAGAIN && errno != EINTR)
            dropClient();
    }

    // Returns false when the session should terminate.
    bool processInput() {
        while (input_.size() >= kHeaderBytes) {
            uint32_t size = 0;
            memcpy(&size, &input_[1], sizeof(size));
            if (size > kMaxMessageBytes) {
                dropClient();
                return true;
            }
            if (input_.size() < kHeaderBytes + size)
                break;
            const char *payload = input_.data() + kHeaderBytes;
            switch (input_[0]) {
                case MsgData:
                    writeAll(ptyFd_, payload, size);
                    break;
                case MsgResize:
                    if (size == sizeof(winsize))
                        ioctl(ptyFd_, TIOCSWINSZ, payload);// kernel delivers SIGWINCH
                    break;
                case MsgKill:
                    return false;
                default:
                    break;
            }
            input_.erase(0, kHeaderBytes + size);
        }
        return true;
    }

    int listenFd_;
    std::string path_;
    int ptyFd_ = -1;
    pid_t child_ = -1;
    int clientFd_ = -1;
    int newFd_ = -1;
    std::string newInput_;
    std::string history_;
    std::string pending_;
    std::string input_;
};

// Creates the listening socket before forking so the caller can connect right away.
int listenOn(const std::string &path, bool removeStale) {
    sockaddr_un addr{};
    if (!makeAddress(path, addr)) {
        fprintf(stderr, "qsession: session name too long\n");
        return -1;
    }
    if (removeStale)
        unlink(path.c_str());
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0 || bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        perror("qsession: bind");
        if (fd >= 0)
            close(fd);
        return -1;
    }
    if (listen(fd, 4) != 0) {
        perror("qsession: listen");
        close(fd);
        unlink(path.c_str());
        return -1;
    }
    setCloexec(fd);
    return fd;
}

void redirectToNull() {
    int devNull = open("/dev/null", O_RDWR);
    dup2(devNull, STDIN_FILENO);
    dup2(devNull, STDOUT_FILENO);
    dup2(devNull, STDERR_FILENO);
    if (devNull > STDERR_FILENO)
        close(devNull);
}

bool startServer(const std::string &path, const std::string &name, termios *tio, winsize *ws) {
    int fd = listenOn(path, true);
    if (fd < 0)
        return false;
    pid_t pid = fork();
    if (pid < 0) {
        perror("qsession: fork");
        close(fd);
        return false;
    }
    if (pid == 0) {
        setsid();
        if (fork() != 0)
            _exit(0);
        redirectToNull();
        setenv("QSESSION", name.c_str(), 1);
        Server(fd, path).run(tio, ws);
        _exit(0);
    }
    close(fd);
    waitpid(pid, nullptr, 0);
    return true;
}

int parseDescriptor(const std::string &descriptor) {
    int fd = -1;
    const char *end = descriptor.data() + descriptor.size();
    const auto parsed = std::from_chars(descriptor.data(), end, fd);
    return parsed.ec == std::errc{} && parsed.ptr == end && fd > STDERR_FILENO ? fd : -1;
}

// QShell passes the master and its client socket across exec. Stdin carries
// the plain-text snapshot of output already displayed before the handoff.
int adoptPty(const std::string &name, int master, int client) {
    termios settings{};
    if (master < 0 || ptsname(master) == nullptr || tcgetattr(master, &settings) != 0)
        return 1;
    if (client == master || (client >= 0 && fcntl(client, F_SETFL, fcntl(client, F_GETFL) | O_NONBLOCK) < 0))
        return 1;

    std::string history;
    char data[8192];
    for (;;) {
        ssize_t n = read(STDIN_FILENO, data, sizeof(data));
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0)
            return 1;
        if (n == 0)
            break;
        history.append(data, static_cast<size_t>(n));
        if (history.size() > kReplayBytes)
            history.erase(0, history.size() - kReplayBytes);
    }

    if (setsid() < 0)
        return 1;
    const std::string path = socketDir() + "/" + name;
    int fd = listenOn(path, false);// Never replace another session, even on a name race.
    if (fd < 0)
        return 1;
    pid_t pid = fork();
    if (pid < 0) {
        unlink(path.c_str());
        return 1;
    }
    if (pid > 0) {
        puts("adopted");
        return 0;
    }
    redirectToNull();
    // QShell uses nonblocking I/O. Only switch after the handoff has succeeded.
    fcntl(master, F_SETFL, fcntl(master, F_GETFL) & ~O_NONBLOCK);
    // The original terminal already displays the snapshot. Forward only new output.
    Server(fd, path).serve(master, std::move(history), client);
    _exit(0);
}

// ---------------------------------------------------------------- client

int winchPipe[2] = {-1, -1};

void onWinch(int /*sig*/) {
    int saved = errno;
    char c = 0;
    (void) !write(winchPipe[1], &c, 1);
    errno = saved;
}

bool validName(const std::string &name) {
    if (name.empty() || name[0] == '.') {
        return false;
    }
    for (unsigned char c: name) {
        if (c == '/' || c < 0x20 || c == 0x7f) {
            return false;
        }
    }
    return true;
}

int attach(const std::string &name) {
    if (getenv("QSESSION") != nullptr) {
        fprintf(stderr, "qsession: already inside session '%s'\n", getenv("QSESSION"));
        return 1;
    }
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fprintf(stderr, "qsession: stdin/stdout must be a terminal\n");
        return 1;
    }
    std::string path = socketDir() + "/" + name;
    termios orig{};
    winsize ws{};
    tcgetattr(STDIN_FILENO, &orig);
    ioctl(STDIN_FILENO, TIOCGWINSZ, &ws);

    int fd = connectTo(path);
    bool created = false;
    if (fd < 0) {
        if (!startServer(path, name, &orig, &ws))
            return 1;
        fd = connectTo(path);
        if (fd < 0) {
            perror("qsession: connect");
            return 1;
        }
        created = true;
    }

    if (pipe(winchPipe) != 0)
        return 1;
    setCloexec(winchPipe[0]);
    setCloexec(winchPipe[1]);
    fcntl(winchPipe[1], F_SETFL, O_NONBLOCK);
    signal(SIGWINCH, onWinch);
    signal(SIGPIPE, SIG_IGN);

    termios raw = orig;
    cfmakeraw(&raw);
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);
    {
        std::string banner = "\033[2m[qsession: ";
        banner += created ? "created '" : "attached to '";
        banner += name;
        banner += "' (detach: Ctrl+\\)]\033[0m\r\n";
        writeAll(STDOUT_FILENO, banner.data(), banner.size());
    }
    sendMessage(fd, MsgResize, &ws, sizeof(ws));

    char buf[16384];
    for (bool running = true; running;) {
        pollfd fds[3] = {{STDIN_FILENO, POLLIN, 0}, {fd, POLLIN, 0}, {winchPipe[0], POLLIN, 0}};
        if (poll(fds, 3, -1) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if ((fds[1].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            ssize_t n = read(fd, buf, sizeof(buf));
            if (n <= 0 || !writeAll(STDOUT_FILENO, buf, static_cast<size_t>(n)))
                break;
        }
        if ((fds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
            ssize_t n = read(STDIN_FILENO, buf, 4096);
            if (n <= 0)
                break;
            auto len = static_cast<size_t>(n);
            const void *key = memchr(buf, kDetachKey, len);
            if (key != nullptr) {
                len = static_cast<size_t>(static_cast<const char *>(key) - buf);
                running = false;
            }
            if (len > 0 && !sendMessage(fd, MsgData, buf, static_cast<uint32_t>(len)))
                break;
        }
        if ((fds[2].revents & POLLIN) != 0) {
            while (read(winchPipe[0], buf, sizeof(buf)) == sizeof(buf)) {
            }
            ioctl(STDIN_FILENO, TIOCGWINSZ, &ws);
            sendMessage(fd, MsgResize, &ws, sizeof(ws));
        }
    }
    close(fd);
    tcsetattr(STDIN_FILENO, TCSANOW, &orig);
    // The server removes its socket on exit, so a remaining socket means detached.
    if (access(path.c_str(), F_OK) == 0)
        printf("\r\n[qsession: detached from '%s']\r\n", name.c_str());
    else
        printf("\r\n[qsession: session '%s' exited]\r\n", name.c_str());
    return 0;
}

int listSessions() {
    std::string dir = socketDir();
    DIR *d = opendir(dir.c_str());
    if (d == nullptr)
        return 1;
    while (dirent *e = readdir(d)) {
        std::string name = e->d_name;
        if (!validName(name))
            continue;
        std::string path = dir;
        path += "/";
        path += name;
        int fd = connectTo(path);
        if (fd < 0) {
            unlink(path.c_str());// stale
            continue;
        }
        close(fd);
        printf("%s\n", name.c_str());
    }
    closedir(d);
    return 0;
}

int killSession(const std::string &name) {
    int fd = connectTo(socketDir() + "/" + name);
    if (fd < 0) {
        fprintf(stderr, "qsession: no session '%s'\n", name.c_str());
        return 1;
    }
    sendMessage(fd, MsgKill, nullptr, 0);
    close(fd);
    return 0;
}

int usage() {
    fprintf(stderr, "usage: qsession [attach] [name]\n"
                    "       qsession list\n"
                    "       qsession kill <name>\n"
                    "detach: Ctrl+\\\n");
    return 2;
}

}// namespace

int main(int argc, char **argv) {
    std::string cmd = argc > 1 ? argv[1] : "attach";
    if (cmd == "--adopt-pty" && (argc == 4 || argc == 5) && validName(argv[2])) {
        const int client = argc == 5 ? parseDescriptor(argv[4]) : -1;
        if (argc == 5 && client < 0)
            return 1;
        return adoptPty(argv[2], parseDescriptor(argv[3]), client);
    }
    if (cmd == "list" && argc == 2)
        return listSessions();
    if (cmd == "kill" && argc == 3 && validName(argv[2]))
        return killSession(argv[2]);
    if (cmd == "-h" || cmd == "--help" || cmd == "list" || cmd == "kill")
        return usage();
    std::string name = "main";
    if (cmd == "attach" || cmd == "a") {
        if (argc > 3)
            return usage();
        if (argc == 3)
            name = argv[2];
    } else if (argc == 2) {
        name = cmd;
    } else {
        return usage();
    }
    if (!validName(name))
        return usage();
    return attach(name);
}
