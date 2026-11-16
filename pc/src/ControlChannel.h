#pragma once

#include <WinSock2.h>
#include <mutex>
#include <string>

namespace s24 {
class ControlChannel {
public:
    ControlChannel() = default;
    ~ControlChannel();
    ControlChannel(const ControlChannel&) = delete;
    ControlChannel& operator=(const ControlChannel&) = delete;
    bool connect_to(unsigned short port);
    void close() noexcept;
    bool send_json(const std::string& json);
    bool read_line(std::string& line);
    SOCKET socket() const noexcept { return socket_; }
    void interrupt() noexcept;

private:
    SOCKET socket_{ INVALID_SOCKET };
    std::string pending_;
    std::mutex send_mutex_;
};
bool socket_read_exact(SOCKET socket, void* buffer, std::size_t bytes);
} // namespace s24
