"""Exercise the active sidebar and shared SSH transport with disposable OpenSSH servers."""
from contextlib import ExitStack
import getpass
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile

sshd = shutil.which("sshd") or "/usr/sbin/sshd"
if not Path(sshd).is_file() or not shutil.which("ssh-keygen"):
    print("OpenSSH server and ssh-keygen are required")
    sys.exit(77)

with tempfile.TemporaryDirectory() as directory, ExitStack() as servers:
    base = Path(directory)
    (base / ".ssh").mkdir(mode=0o700)
    (base / "one/A/B").mkdir(parents=True)
    (base / "one/A/before").touch()
    source = base / "one/A/example.cpp"
    source.write_bytes(b"\xff\xfe" + "int a; /* comment\r\nends */ int b;\r\n".encode("utf-16le"))
    source.chmod(0o755)
    read_only = base / "one/A/readonly.txt"
    read_only.write_text("view only")
    read_only.chmod(0o444)
    (base / "one/A/startup").write_bytes("#!/bin/sh\r\necho café\n".encode("latin-1"))
    (base / "one/A/App.java").write_bytes(b"public class App {}\n")
    (base / "one/A/settings.INI").write_text('[network]\nurl = "https://host/#part;two" ; endpoint\n# disabled\nmode=auto\n')
    (base / "one/A/settings.JSON").write_text(r'{"a\"b": "true // text", "values": [-1.25e+3, true, false, null]}')
    (base / "one/A/large.txt").write_bytes((b"abcdefgh" * 32 + b"\n") * 2048)
    with (base / "one/A/too-large").open("wb") as file:
        file.truncate(8 * 1024 * 1024 + 1)
    (base / "one/A/binary").write_bytes(b"abc\x00def")
    (base / "one/C").mkdir(mode=0)
    (base / "one/bulk").mkdir()
    for index in range(2048):
        (base / "one/bulk" / str(index)).touch()
    (base / "two").mkdir()
    (base / "two/second-server").write_text("view only")
    for name in ("host", "client"):
        subprocess.run(["ssh-keygen", "-q", "-t", "ed25519", "-N", "", "-f", base / name], check=True)

    ports = []
    for name in ("one", "two"):
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        ports.append(str(port))
        config = base / (name + ".conf")
        config.write_text(f"""ListenAddress 127.0.0.1
Port {port}
PidFile {base}/{name}.pid
HostKey {base}/host
AuthorizedKeysFile {base}/client.pub
StrictModes no
AllowUsers {getpass.getuser()}
AuthenticationMethods publickey
DisableForwarding yes
UsePAM no
SetEnv HISTFILE=/dev/null
Subsystem sftp internal-sftp {"-R" if name == "two" else ""} -d {base}/{name}
""")
        process = servers.enter_context(subprocess.Popen([sshd, "-D", "-e", "-f", config], stderr=subprocess.PIPE))
        servers.callback(process.terminate)
        startup = process.stderr.readline().decode()
        if "Server listening" not in startup:
            print(startup)
            if "Missing privilege separation directory" in startup:
                sys.exit(77)
            raise RuntimeError("test SSH server failed to start")
        with (base / ".ssh/known_hosts").open("a") as hosts:
            hosts.write(f"[127.0.0.1]:{port} " + (base / "host.pub").read_text())

    env = dict(os.environ, HOME=directory, XDG_DATA_HOME=directory, XDG_CONFIG_HOME=directory,
               QT_QPA_PLATFORM="offscreen", DISPLAY="", LANG="C", SHELL="/bin/sh")
    subprocess.run([sys.argv[1], directory, getpass.getuser(), *ports], env=env, check=True, timeout=45)
