#pragma once

#include <string>
#include <vector>

namespace s24 {
struct AdbDevice { std::wstring serial; std::wstring state; std::wstring details; };
struct AdbResult { int exit_code{-1}; std::wstring output; std::wstring error; };

class AdbClient {
public:
    explicit AdbClient(std::wstring executable = {});
    bool available() const noexcept { return !executable_.empty(); }
    const std::wstring& executable() const noexcept { return executable_; }
    AdbResult devices() const;
    AdbResult forward(const std::wstring& serial, const std::wstring& endpoint) const;
    AdbResult remove_forward(const std::wstring& serial, unsigned short port) const;
    AdbResult shell(const std::vector<std::wstring>& args, unsigned timeout_ms = 10000) const;

private:
    std::wstring executable_;
};
std::vector<AdbDevice> parse_adb_devices(const std::wstring& output);
} // namespace s24
