#include "AdbClient.h"

#include <Windows.h>
#include <algorithm>
#include <filesystem>
#include <sstream>

namespace s24 {
namespace {
std::wstring quote(const std::wstring& input) {
    std::wstring result = L"\"";
    std::size_t slashes = 0;
    for (wchar_t ch : input) {
        if (ch == L'\\') { ++slashes; continue; }
        if (ch == L'\"') result.append(slashes * 2 + 1, L'\\');
        else result.append(slashes, L'\\');
        slashes = 0;
        result.push_back(ch);
    }
    result.append(slashes * 2, L'\\');
    result.push_back(L'\"');
    return result;
}

std::wstring find_adb() {
    wchar_t path[MAX_PATH]{};
    if (SearchPathW(nullptr, L"adb.exe", nullptr, MAX_PATH, path, nullptr)) return path;
    for (const wchar_t* env : { L"ANDROID_SDK_ROOT", L"ANDROID_HOME" }) {
        wchar_t root[32768]{};
        const DWORD count = GetEnvironmentVariableW(env, root, static_cast<DWORD>(std::size(root)));
        if (count && count < std::size(root)) {
            const auto candidate = std::filesystem::path(root) / L"platform-tools" / L"adb.exe";
            if (std::filesystem::exists(candidate)) return candidate.wstring();
        }
    }
    wchar_t local[32768]{};
    const DWORD count = GetEnvironmentVariableW(L"LOCALAPPDATA", local, static_cast<DWORD>(std::size(local)));
    if (count && count < std::size(local)) {
        const auto candidate = std::filesystem::path(local) / L"Android" / L"Sdk" / L"platform-tools" / L"adb.exe";
        if (std::filesystem::exists(candidate)) return candidate.wstring();
    }
    return {};
}

AdbResult run_process(const std::wstring& exe, const std::vector<std::wstring>& args, unsigned timeoutMs) {
    AdbResult result;
    if (exe.empty()) { result.error = L"No se encontró adb.exe (Platform Tools)."; return result; }
    SECURITY_ATTRIBUTES security{ sizeof(security), nullptr, TRUE };
    HANDLE readPipe{}, writePipe{};
    if (!CreatePipe(&readPipe, &writePipe, &security, 0)) { result.error = L"No se pudo crear el canal de salida para ADB."; return result; }
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);
    std::wstring command = quote(exe);
    for (const auto& arg : args) command += L" " + quote(arg);
    STARTUPINFOW startup{}; startup.cb = sizeof(startup); startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE; startup.hStdOutput = writePipe; startup.hStdError = writePipe; startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
        result.error = L"No se pudo iniciar adb.exe (Win32 " + std::to_wstring(GetLastError()) + L").";
        CloseHandle(readPipe); CloseHandle(writePipe); return result;
    }
    CloseHandle(writePipe);
    const ULONGLONG deadline=GetTickCount64()+timeoutMs;
    std::string captured;
    DWORD wait=WAIT_TIMEOUT;
    for(;;) {
        DWORD available{};
        if(!PeekNamedPipe(readPipe,nullptr,0,nullptr,&available,nullptr))break;
        if(available) {
            char bytes[4096];DWORD count{};
            if(ReadFile(readPipe,bytes,std::min<DWORD>(available,sizeof(bytes)),&count,nullptr) && count)
                captured.append(bytes,count);
        }
        wait=WaitForSingleObject(process.hProcess,10);
        if(wait==WAIT_OBJECT_0) {
            if(!PeekNamedPipe(readPipe,nullptr,0,nullptr,&available,nullptr) || !available)break;
        }
        if(GetTickCount64()>=deadline) {
            TerminateProcess(process.hProcess,ERROR_TIMEOUT);
            result.error=L"ADB excedió el tiempo límite.";break;
        }
    }
    if(wait==WAIT_OBJECT_0) {DWORD code{};GetExitCodeProcess(process.hProcess,&code);result.exit_code=static_cast<int>(code);}
    if(!captured.empty()) {
        const int count=MultiByteToWideChar(CP_UTF8,0,captured.data(),static_cast<int>(captured.size()),nullptr,0);
        if(count>0) {result.output.resize(count);MultiByteToWideChar(CP_UTF8,0,captured.data(),static_cast<int>(captured.size()),result.output.data(),count);}
    }
    CloseHandle(readPipe); CloseHandle(process.hThread); CloseHandle(process.hProcess);
    return result;
}
}

AdbClient::AdbClient(std::wstring executable) : executable_(executable.empty() ? find_adb() : std::move(executable)) {}
AdbResult AdbClient::devices() const { return run_process(executable_, { L"devices", L"-l" }, 10000); }
AdbResult AdbClient::forward(const std::wstring& serial, const std::wstring& endpoint) const {
    return run_process(executable_, { L"-s", serial, L"forward", L"tcp:0", L"localabstract:" + endpoint }, 10000);
}
AdbResult AdbClient::remove_forward(const std::wstring& serial, unsigned short port) const {
    return run_process(executable_, { L"-s", serial, L"forward", L"--remove", L"tcp:" + std::to_wstring(port) }, 10000);
}
AdbResult AdbClient::shell(const std::vector<std::wstring>& args, unsigned timeoutMs) const { return run_process(executable_, args, timeoutMs); }

std::vector<AdbDevice> parse_adb_devices(const std::wstring& output) {
    std::vector<AdbDevice> devices;
    std::wistringstream lines(output);
    std::wstring line;
    while (std::getline(lines, line)) {
        if (line.empty() || line.starts_with(L"List of devices") || line.starts_with(L"*")) continue;
        std::wistringstream columns(line);
        AdbDevice device;
        columns >> device.serial >> device.state;
        std::getline(columns, device.details);
        if (!device.serial.empty() && (device.state == L"device" || device.state == L"unauthorized" || device.state == L"offline")) devices.push_back(std::move(device));
    }
    return devices;
}
} // namespace s24
