#include "App.h"
#include "VirtualCameraRegistration.h"

#include <Windows.h>
#include <winrt/base.h>
#include <filesystem>
#include <fstream>

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR command_line, int show_command) {
    try {
        winrt::init_apartment(winrt::apartment_type::single_threaded);
    } catch (...) {
        MessageBoxW(nullptr, L"No se pudo inicializar Windows Runtime.", L"S24 Webcam", MB_OK | MB_ICONERROR);
        return 1;
    }
    const std::wstring command = command_line ? command_line : L"";
    if (command == L"--register-camera" || command == L"--unregister-camera" || command == L"--virtual-camera-smoke-test") {
        std::wstring result;
        const bool ok = command == L"--register-camera" ? s24::register_virtual_camera(result) :
            command == L"--unregister-camera" ? s24::unregister_virtual_camera(result) : s24::smoke_test_virtual_camera_source(result);
        wchar_t module[MAX_PATH]{};
        GetModuleFileNameW(nullptr, module, MAX_PATH);
        std::wofstream report(std::filesystem::path(module).parent_path() / L"virtual-camera-operation.txt", std::ios::trunc);
        if (report) report << (ok ? L"OK: " : L"ERROR: ") << result << L"\n";
        return ok ? 0 : 1;
    }
    s24::App app;
    return app.run(instance, show_command);
}
