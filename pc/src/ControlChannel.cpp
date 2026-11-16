#include "ControlChannel.h"

#include <ws2tcpip.h>
#include <algorithm>

namespace s24 {
ControlChannel::~ControlChannel() { close(); }
bool ControlChannel::connect_to(unsigned short port) {
    close();
    socket_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket_ == INVALID_SOCKET) return false;
    sockaddr_in address{}; address.sin_family = AF_INET; address.sin_port = htons(port);
    InetPtonW(AF_INET, L"127.0.0.1", &address.sin_addr);
    if (::connect(socket_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR) { close(); return false; }
    BOOL noDelay = TRUE; setsockopt(socket_, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
    return true;
}
void ControlChannel::close() noexcept {
    std::lock_guard lock(send_mutex_);
    if (socket_ != INVALID_SOCKET) { shutdown(socket_, SD_BOTH); closesocket(socket_); socket_ = INVALID_SOCKET; }
    pending_.clear();
}
void ControlChannel::interrupt() noexcept { if (socket_ != INVALID_SOCKET) shutdown(socket_, SD_BOTH); }
bool ControlChannel::send_json(const std::string& json) {
    std::lock_guard lock(send_mutex_);
    if (socket_ == INVALID_SOCKET || json.size() > 16 * 1024) return false;
    std::string message = json + "\n";
    std::size_t sent = 0;
    while (sent < message.size()) {
        const int n = ::send(socket_, message.data() + sent, static_cast<int>(message.size() - sent), 0);
        if (n <= 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
}
bool ControlChannel::read_line(std::string& line) {
    for (;;) {
        const auto newline = pending_.find('\n');
        if (newline != std::string::npos) {
            line.assign(pending_, 0, newline);
            pending_.erase(0, newline + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            return true;
        }
        if (pending_.size() >= 16 * 1024) return false;
        char buffer[2048];
        const int n = recv(socket_, buffer, sizeof(buffer), 0);
        if (n <= 0) return false;
        pending_.append(buffer, static_cast<std::size_t>(n));
    }
}

bool socket_read_exact(SOCKET socket, void* buffer, std::size_t bytes) {
    auto* out = static_cast<char*>(buffer);
    std::size_t received = 0;
    while (received < bytes) {
        const int n = recv(socket, out + received, static_cast<int>(bytes - received), 0);
        if (n <= 0) return false;
        received += static_cast<std::size_t>(n);
    }
    return true;
}
} // namespace s24
