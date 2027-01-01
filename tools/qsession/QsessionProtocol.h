#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace QsessionProtocol {
constexpr size_t kMaxMessageBytes = 1 << 16;
constexpr char kDetachKey = 0x1c; // Ctrl+backslash
constexpr size_t kHeaderBytes = 5;// type + uint32 length

// Client -> server messages: [type:1][length:4][payload]. Server -> client is raw output.
enum MessageType : char { MsgData = 'd',
                          MsgResize = 'r',
                          MsgKill = 'k' };

inline std::string message(MessageType type, const void *payload, uint32_t size) {
    std::string msg(kHeaderBytes, '\0');
    msg[0] = type;
    memcpy(&msg[1], &size, sizeof(size));
    if (size > 0)
        msg.append(static_cast<const char *>(payload), size);
    return msg;
}

}// namespace QsessionProtocol
