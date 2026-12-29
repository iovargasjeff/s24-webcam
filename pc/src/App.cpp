#include <WinSock2.h>
#include <ws2tcpip.h>
#include "App.h"
#include "AdbClient.h"
#include "ControlChannel.h"
#include "H264Decoder.h"
#include "VirtualCameraOutput.h"
#include "VideoProtocol.h"
#include "VirtualCameraRegistration.h"

#include <Windows.h>
#include <ShlObj.h>
#include <mfapi.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Data.Json.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <sstream>
#include <deque>
#include <condition_variable>
#include <utility>

namespace s24 {
namespace {
constexpr wchar_t app_class[] = L"S24WebcamMainWindow";
constexpr wchar_t preview_class[] = L"S24WebcamPreview";
constexpr UINT msg_status = WM_APP + 1;
constexpr UINT msg_cameras = WM_APP + 2;
constexpr UINT msg_metrics = WM_APP + 3;
constexpr int id_device = 1001;
constexpr int id_find = 1002;
constexpr int id_connect = 1003;
constexpr int id_camera = 1004;
constexpr int id_start = 1005;
constexpr int id_stop = 1006;
constexpr int id_register = 1007;
constexpr int id_unregister = 1008;
constexpr int id_auto_exposure = 1009;
constexpr int id_iso = 1010;
constexpr int id_exposure = 1011;
constexpr int id_autofocus = 1012;
constexpr int id_focus = 1013;
constexpr int id_awb = 1014;
constexpr int id_apply = 1015;
constexpr int id_profile = 1016, id_bitrate = 1017;
struct CaptureProfile { UINT width,height,fps,bitrate; const wchar_t* name; };
constexpr CaptureProfile profiles[]={{1920,1080,30,20000000,L"1080p30 · calidad"},
 {1920,1080,60,24000000,L"1080p60 · fluidez"},{3840,2160,30,40000000,L"4K30 · detalle"}};

std::wstring utf8_to_wide(const std::string& value) {
    if (value.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (!length) return {};
    std::wstring out(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), out.data(), length);
    return out;
}

std::string json_escape(const std::wstring& value) {
    std::string out;
    for (wchar_t ch : value) {
        switch (ch) {
        case L'"': out += "\\\""; break;
        case L'\\': out += "\\\\"; break;
        case L'\n': out += "\\n"; break;
        case L'\r': out += "\\r"; break;
        case L'\t': out += "\\t"; break;
        default:
            if (ch < 0x80) out.push_back(static_cast<char>(ch));
            else {
                wchar_t pair[2]{ ch, 0 };
                char bytes[8]{};
                const int count = WideCharToMultiByte(CP_UTF8, 0, pair, -1, bytes, sizeof(bytes), nullptr, nullptr);
                if (count > 1) out.append(bytes, static_cast<std::size_t>(count - 1));
            }
        }
    }
    return out;
}

unsigned short parse_port(const std::wstring& output) {
    const auto start = output.find_first_of(L"0123456789");
    if (start == std::wstring::npos) return 0;
    try {
        const auto value = std::stoul(output.substr(start));
        return value > 0 && value <= 65535 ? static_cast<unsigned short>(value) : 0;
    } catch (...) { return 0; }
}

SOCKET connect_tcp(unsigned short port) {
    SOCKET socket = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (socket == INVALID_SOCKET) return INVALID_SOCKET;
    sockaddr_in address{}; address.sin_family = AF_INET; address.sin_port = htons(port);
    InetPtonW(AF_INET, L"127.0.0.1", &address.sin_addr);
    if (::connect(socket, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == SOCKET_ERROR) { closesocket(socket); return INVALID_SOCKET; }
    BOOL noDelay = TRUE; setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
    return socket;
}

void sleep_cancelable(std::stop_token token, std::chrono::milliseconds duration) {
    const auto until = std::chrono::steady_clock::now() + duration;
    while (!token.stop_requested() && std::chrono::steady_clock::now() < until) Sleep(100);
}

std::wstring number_text(HWND edit) {
    wchar_t value[128]{}; GetWindowTextW(edit, value, static_cast<int>(std::size(value)));
    return value;
}
}

int App::run(HINSTANCE instance, int showCommand) {
    instance_ = instance;
    load_settings();
    WNDCLASSEXW main{ sizeof(main) };
    main.lpfnWndProc = window_proc; main.hInstance = instance_; main.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    main.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1); main.lpszClassName = app_class;
    if (!RegisterClassExW(&main)) return 1;
    WNDCLASSEXW previewClass{ sizeof(previewClass) };
    previewClass.lpfnWndProc = preview_proc; previewClass.hInstance = instance_; previewClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    previewClass.hbrBackground = nullptr; previewClass.lpszClassName = preview_class;
    RegisterClassExW(&previewClass);
    window_ = CreateWindowExW(0, app_class, L"S24 Webcam — Samsung Galaxy S24 por USB", WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1120, 860, nullptr, nullptr, instance_, this);
    if (!window_) return 1;
    ShowWindow(window_, showCommand); UpdateWindow(window_);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) { TranslateMessage(&message); DispatchMessageW(&message); }
    return static_cast<int>(message.wParam);
}

LRESULT CALLBACK App::window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    App* self = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = static_cast<App*>(create->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    return self ? self->handle_message(message, wparam, lparam) : DefWindowProcW(window, message, wparam, lparam);
}

LRESULT CALLBACK App::preview_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    App* self = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = static_cast<App*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if(self && message==WM_ERASEBKGND) return 1;
    if(self && message==WM_TIMER) {self->present_preview();return 0;}
    if(self && message==WM_PAINT) {
        PAINTSTRUCT paint{}; HDC dc=BeginPaint(window,&paint);
        std::shared_ptr<const PreviewFrame> frame;
        {std::lock_guard lock(self->preview_mutex_);frame=self->latest_frame_;}
        if(!frame) {RECT rect{};GetClientRect(window,&rect);self->paint_preview(dc,rect);}
        EndPaint(window,&paint);return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void App::create_controls() {
    auto make = [&](const wchar_t* cls, const wchar_t* label, DWORD style, int id, int x, int y, int w, int h) {
        return CreateWindowExW(0, cls, label, WS_CHILD | WS_VISIBLE | style, x, y, w, h, window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
    };
    make(L"STATIC", L"Dispositivo ADB:", 0, 0, 16, 16, 120, 22);
    device_combo_ = make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, id_device, 136, 12, 390, 300);
    make(L"BUTTON", L"Buscar", BS_PUSHBUTTON, id_find, 535, 12, 84, 28);
    make(L"BUTTON", L"Conectar", BS_PUSHBUTTON, id_connect, 625, 12, 100, 28);
    make(L"STATIC", L"Cámara/lente:", 0, 0, 16, 52, 120, 22);
    camera_combo_ = make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, id_camera, 136, 48, 390, 320);
    make(L"BUTTON", L"Iniciar", BS_PUSHBUTTON, id_start, 535, 48, 84, 28);
    make(L"BUTTON", L"Detener", BS_PUSHBUTTON, id_stop, 625, 48, 84, 28);
    make(L"BUTTON", L"Registrar cámara virtual", BS_PUSHBUTTON, id_register, 730, 12, 178, 28);
    make(L"BUTTON", L"Retirar cámara", BS_PUSHBUTTON, id_unregister, 916, 12, 150, 28);
    make(L"STATIC", L"Controles Camera2:", 0, 0, 16, 91, 138, 22);
    auto_exposure_ = make(L"BUTTON", L"Exposición automática", BS_AUTOCHECKBOX, id_auto_exposure, 152, 87, 190, 24);
    make(L"STATIC", L"ISO", 0, 0, 353, 91, 35, 22);
    iso_edit_ = make(L"EDIT", L"400", WS_BORDER | ES_AUTOHSCROLL, id_iso, 388, 88, 65, 24);
    make(L"STATIC", L"Obturación ms", 0, 0, 462, 91, 92, 22);
    exposure_edit_ = make(L"EDIT", L"8", WS_BORDER | ES_AUTOHSCROLL, id_exposure, 555, 88, 60, 24);
    autofocus_ = make(L"BUTTON", L"Enfoque automático", BS_AUTOCHECKBOX, id_autofocus, 626, 87, 170, 24);
    make(L"STATIC", L"Enfoque", 0, 0, 806, 91, 60, 22);
    focus_edit_ = make(L"EDIT", L"0.0", WS_BORDER | ES_AUTOHSCROLL, id_focus, 866, 88, 55, 24);
    make(L"STATIC", L"Balance", 0, 0, 930, 91, 55, 22);
    awb_combo_ = make(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL, id_awb, 985, 87, 155, 240);
    const wchar_t* awbNames[] = { L"Automático", L"Incandescente", L"Fluorescente", L"Fluorescente cálido", L"Luz día", L"Nublado" };
    const int awbValues[] = { 1, 2, 3, 4, 5, 6 };
    for (int i = 0; i < static_cast<int>(std::size(awbNames)); ++i) {
        const auto index = SendMessageW(awb_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(awbNames[i]));
        SendMessageW(awb_combo_, CB_SETITEMDATA, index, awbValues[i]);
    }
    SendMessageW(awb_combo_, CB_SETCURSEL, 0, 0);
    SendMessageW(auto_exposure_, BM_SETCHECK, GetPrivateProfileIntW(L"Capture", L"AutoExposure", 1, settings_path().c_str()) ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(autofocus_, BM_SETCHECK, GetPrivateProfileIntW(L"Capture", L"AutoFocus", 1, settings_path().c_str()) ? BST_CHECKED : BST_UNCHECKED, 0);
    wchar_t setting[128]{};
    GetPrivateProfileStringW(L"Capture", L"Iso", L"400", setting, static_cast<DWORD>(std::size(setting)), settings_path().c_str()); SetWindowTextW(iso_edit_, setting);
    GetPrivateProfileStringW(L"Capture", L"ExposureMs", L"8", setting, static_cast<DWORD>(std::size(setting)), settings_path().c_str()); SetWindowTextW(exposure_edit_, setting);
    GetPrivateProfileStringW(L"Capture", L"FocusDistance", L"0", setting, static_cast<DWORD>(std::size(setting)), settings_path().c_str()); SetWindowTextW(focus_edit_, setting);
    const int savedAwb = GetPrivateProfileIntW(L"Capture", L"AwbMode", 1, settings_path().c_str());
    for (int i = 0; i < static_cast<int>(std::size(awbValues)); ++i) if (awbValues[i] == savedAwb) SendMessageW(awb_combo_, CB_SETCURSEL, i, 0);
    make(L"BUTTON", L"Aplicar controles", BS_PUSHBUTTON, id_apply, 16, 122, 145, 28);
    status_label_ = make(L"STATIC", L"Conecta el Galaxy S24 por USB y pulsa Buscar.", 0, 0, 176, 125, 920, 24);
    make(L"STATIC",L"Perfil:",0,0,16,160,55,24);
    profile_combo_=make(L"COMBOBOX",L"",CBS_DROPDOWNLIST|WS_VSCROLL,id_profile,72,155,260,200);
    for(int i=0;i<3;++i) {auto row=SendMessageW(profile_combo_,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(profiles[i].name));SendMessageW(profile_combo_,CB_SETITEMDATA,row,i);}
    int savedProfile=std::clamp<int>(GetPrivateProfileIntW(L"Capture",L"Profile",0,settings_path().c_str()),0,2);
    SendMessageW(profile_combo_,CB_SETCURSEL,savedProfile,0);
    make(L"STATIC",L"Bitrate Mbit/s:",0,0,350,160,100,24);
    bitrate_edit_=make(L"EDIT",L"20",WS_BORDER|ES_NUMBER,id_bitrate,455,156,65,24);
    const auto savedBitrate=GetPrivateProfileIntW(L"Capture",L"BitrateMbps",profiles[savedProfile].bitrate/1000000,settings_path().c_str());
    SetWindowTextW(bitrate_edit_,std::to_wstring(savedBitrate).c_str());
    save_profile();
    make(L"STATIC",L"Detén, elige perfil y bitrate, e inicia de nuevo. Cámara virtual: 1080p30.",0,0,535,160,570,24);
    metrics_label_ = make(L"STATIC", L"Sin video", 0, 0, 16, 190, 1080, 22);
    preview_ = CreateWindowExW(WS_EX_CLIENTEDGE, preview_class, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
        16, 220, 1068, 580, window_, nullptr, instance_, this);
    SetTimer(preview_,1,16,nullptr);
    refresh_devices();
}

void App::layout(int width, int height) {
    if (preview_) SetWindowPos(preview_, nullptr, 16, 220, std::max(320, width - 40), std::max(180, height - 256), SWP_NOZORDER);
}

void App::refresh_devices() {
    AdbClient adb;
    SendMessageW(device_combo_, CB_RESETCONTENT, 0, 0);
    if (!adb.available()) {
        post_status(L"No se encontró ADB. Instala Android SDK Platform Tools o configura ANDROID_SDK_ROOT.");
        return;
    }
    const auto result = adb.devices();
    if (result.exit_code != 0) { post_status(L"ADB no respondió: " + result.output + result.error); return; }
    const auto devices = parse_adb_devices(result.output);
    device_serials_.clear();
    int selected = -1;
    for (std::size_t i = 0; i < devices.size(); ++i) {
        const auto label = devices[i].serial + L"  [" + devices[i].state + L"]" + devices[i].details;
        const auto row = SendMessageW(device_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        SendMessageW(device_combo_, CB_SETITEMDATA, row, static_cast<LPARAM>(i));
        device_serials_.push_back(devices[i].serial);
        if (devices[i].serial == saved_serial_ || (selected < 0 && devices[i].state == L"device")) selected = static_cast<int>(row);
    }
    if (selected >= 0) SendMessageW(device_combo_, CB_SETCURSEL, selected, 0);
    if (devices.empty()) post_status(L"No hay teléfonos ADB conectados. Activa Depuración USB y autoriza este PC en el S24.");
    else post_status(L"Elige el serial del S24. La reconexión queda fijada a ese mismo teléfono.");
}

std::wstring App::selected_device() const {
    const auto row = SendMessageW(device_combo_, CB_GETCURSEL, 0, 0);
    if (row == CB_ERR) return {};
    const auto data = SendMessageW(device_combo_, CB_GETITEMDATA, row, 0);
    return data >= 0 && static_cast<std::size_t>(data) < device_serials_.size() ? device_serials_[static_cast<std::size_t>(data)] : std::wstring{};
}

std::wstring App::selected_camera() const {
    const auto row = SendMessageW(camera_combo_, CB_GETCURSEL, 0, 0);
    if (row == CB_ERR) return {};
    const auto data = SendMessageW(camera_combo_, CB_GETITEMDATA, row, 0);
    std::lock_guard lock(camera_mutex_);
    return data >= 0 && static_cast<std::size_t>(data) < cameras_.size() ? cameras_[static_cast<std::size_t>(data)].id : std::wstring{};
}

void App::begin_connection(std::wstring serial) {
    stop_connection();
    if (serial.empty()) { post_status(L"Selecciona un dispositivo ADB antes de conectar."); return; }
    { std::lock_guard lock(settings_mutex_); saved_serial_ = serial; }
    save_settings();
    worker_ = std::jthread([this, serial = std::move(serial)](std::stop_token token) { connection_loop(token, serial); });
}

void App::stop_connection() {
    if (worker_.joinable()) {
        worker_.request_stop();
        auto control = [&] { std::lock_guard lock(control_mutex_); return current_control_; }();
        if (control) control->interrupt();
        const SOCKET video = video_socket_.load();
        if (video != INVALID_SOCKET) shutdown(video, SD_BOTH);
        worker_.join();
    }
}

void App::send_command(const std::string& json) {
    std::shared_ptr<ControlChannel> control;
    { std::lock_guard lock(control_mutex_); control = current_control_; }
    if (!control || !control->send_json(json)) post_status(L"El canal de control está desconectado. Se intentará reconectar al mismo S24.");
}

void App::save_profile() {
    auto row=SendMessageW(profile_combo_,CB_GETCURSEL,0,0);
    if(row==CB_ERR)return;
    int index=static_cast<int>(SendMessageW(profile_combo_,CB_GETITEMDATA,row,0));
    if(index<0 || index>=3)return;
    UINT mbps=20;
    try {mbps=std::stoul(number_text(bitrate_edit_));}catch(...){}
    mbps=std::clamp<UINT>(mbps,4,80);
    capture_width_=profiles[index].width;capture_height_=profiles[index].height;capture_fps_=profiles[index].fps;capture_bitrate_=mbps*1000000;
    WritePrivateProfileStringW(L"Capture",L"Profile",std::to_wstring(index).c_str(),settings_path().c_str());
    WritePrivateProfileStringW(L"Capture",L"BitrateMbps",std::to_wstring(mbps).c_str(),settings_path().c_str());
}
void App::refresh_profile_controls() {
    EnableWindow(profile_combo_,!streaming_desired_);EnableWindow(bitrate_edit_,!streaming_desired_);
}
void App::start_stream() {
    save_profile();
    if (!video_connected_.load()) {
        post_status(L"Esperando a que el canal de video USB termine de conectar; vuelve a pulsar Iniciar en un momento.");
        return;
    }
    const auto camera = selected_camera();
    if (camera.empty()) { post_status(L"Espera a que ADB lea las cámaras disponibles del teléfono."); return; }
    bool supports1080 = false;
    { std::lock_guard lock(camera_mutex_); const auto found = std::find_if(cameras_.begin(), cameras_.end(), [&](const CameraInfo& info) { return info.id == camera; }); int desired=capture_width_==3840?2:(capture_fps_==60?1:0);
        supports1080 = found != cameras_.end() && std::find(found->profiles.begin(),found->profiles.end(),desired)!=found->profiles.end(); }
    if (!supports1080) { post_status(L"Esta lente no admite el perfil elegido; selecciona otro perfil o lente."); return; }
    streaming_desired_ = true;
    refresh_profile_controls();
    { std::lock_guard lock(settings_mutex_); saved_camera_ = camera; }
    save_settings();
    const auto ae = SendMessageW(auto_exposure_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const auto af = SendMessageW(autofocus_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    std::string json = "{\"type\":\"start\",\"requestId\":\"start\",\"cameraId\":\"" + json_escape(camera) + "\",\"width\":"+std::to_string(capture_width_.load())+",\"height\":"+std::to_string(capture_height_.load())+",\"fps\":"+std::to_string(capture_fps_.load())+",\"bitrate\":"+std::to_string(capture_bitrate_.load())+",\"autoExposure\":" + (ae ? "true" : "false");
    if (!ae) {
        const auto iso = number_text(iso_edit_); const auto exposure = number_text(exposure_edit_);
        try {
            const unsigned long isoValue = std::stoul(iso);
            const double milliseconds = std::stod(exposure);
            if (!isoValue || milliseconds <= 0 || milliseconds > 1000) throw std::out_of_range("range");
            json += ",\"iso\":" + std::to_string(isoValue) + ",\"exposureNs\":" + std::to_string(static_cast<std::uint64_t>(milliseconds * 1'000'000.0));
        } catch (...) { post_status(L"ISO y obturación deben ser valores numéricos positivos (obturación hasta 1000 ms)."); streaming_desired_ = false; refresh_profile_controls(); return; }
    }
    if (af) json += ",\"autoFocus\":true";
    else {
        try { const auto distance = std::stod(number_text(focus_edit_)); if (distance < 0 || distance > 1000) throw std::out_of_range("range");
            json += ",\"focusDistance\":" + std::to_string(distance);
        } catch (...) { post_status(L"La distancia de enfoque debe ser numérica y no negativa."); streaming_desired_ = false; refresh_profile_controls(); return; }
    }
    const auto awbRow = SendMessageW(awb_combo_, CB_GETCURSEL, 0, 0);
    const auto awbValue = awbRow == CB_ERR ? 1 : static_cast<int>(SendMessageW(awb_combo_, CB_GETITEMDATA, awbRow, 0));
    json += ",\"awbMode\":" + std::to_string(awbValue) + "}";
    WritePrivateProfileStringW(L"Capture", L"AutoExposure", ae ? L"1" : L"0", settings_path().c_str());
    WritePrivateProfileStringW(L"Capture", L"AutoFocus", af ? L"1" : L"0", settings_path().c_str());
    WritePrivateProfileStringW(L"Capture", L"Iso", number_text(iso_edit_).c_str(), settings_path().c_str());
    WritePrivateProfileStringW(L"Capture", L"ExposureMs", number_text(exposure_edit_).c_str(), settings_path().c_str());
    WritePrivateProfileStringW(L"Capture", L"FocusDistance", number_text(focus_edit_).c_str(), settings_path().c_str());
    WritePrivateProfileStringW(L"Capture", L"AwbMode", std::to_wstring(awbValue).c_str(), settings_path().c_str());
    send_command(json);
    post_status(L"Solicitando el perfil elegido. Una vez iniciada la captura puedes apagar la pantalla del S24.");
}

void App::stop_stream() {
    streaming_desired_ = false;
    refresh_profile_controls();
    send_command("{\"type\":\"stop\",\"requestId\":\"stop\"}");
    {
        std::lock_guard lock(preview_mutex_);
        latest_frame_.reset();
        pending_camera_frame_.reset();
        clear_camera_frame_ = true;
    }
    camera_frame_ready_.notify_one();
    if (preview_) InvalidateRect(preview_, nullptr, FALSE);
    post_status(L"Captura detenida. El dispositivo ADB continúa conectado.");
}

void App::apply_controls() {
    const auto ae = SendMessageW(auto_exposure_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const auto af = SendMessageW(autofocus_, BM_GETCHECK, 0, 0) == BST_CHECKED;
    const auto awbRow = SendMessageW(awb_combo_, CB_GETCURSEL, 0, 0);
    const auto awbValue = awbRow == CB_ERR ? 1 : static_cast<int>(SendMessageW(awb_combo_, CB_GETITEMDATA, awbRow, 0));
    std::string exposure = "{\"type\":\"setExposure\",\"requestId\":\"exposure\",\"autoExposure\":" + std::string(ae ? "true" : "false");
    if (!ae) {
        try {
            const auto iso = std::stoul(number_text(iso_edit_));
            const auto ms = std::stod(number_text(exposure_edit_));
            if (!iso || ms <= 0 || ms > 1000) throw std::out_of_range("range");
            exposure += ",\"iso\":" + std::to_string(iso) + ",\"exposureNs\":" + std::to_string(static_cast<std::uint64_t>(ms * 1'000'000.0));
        } catch (...) { post_status(L"ISO y obturación deben ser valores numéricos positivos."); return; }
    }
    exposure += "}";
    std::string focus = af ? "{\"type\":\"setFocus\",\"requestId\":\"focus\",\"autoFocus\":true}" : "";
    if (!af) {
        try { const auto value = std::stod(number_text(focus_edit_)); if (value < 0 || value > 1000) throw std::out_of_range("range");
            focus = "{\"type\":\"setFocus\",\"requestId\":\"focus\",\"focusDistance\":" + std::to_string(value) + "}";
        } catch (...) { post_status(L"La distancia de enfoque debe ser numérica y no negativa."); return; }
    }
    send_command(exposure); send_command(focus);
    send_command("{\"type\":\"setWhiteBalance\",\"requestId\":\"awb\",\"awbMode\":" + std::to_string(awbValue) + "}");
    WritePrivateProfileStringW(L"Capture", L"AutoExposure", ae ? L"1" : L"0", settings_path().c_str());
    WritePrivateProfileStringW(L"Capture", L"AutoFocus", af ? L"1" : L"0", settings_path().c_str());
    WritePrivateProfileStringW(L"Capture", L"Iso", number_text(iso_edit_).c_str(), settings_path().c_str());
    WritePrivateProfileStringW(L"Capture", L"ExposureMs", number_text(exposure_edit_).c_str(), settings_path().c_str());
    WritePrivateProfileStringW(L"Capture", L"FocusDistance", number_text(focus_edit_).c_str(), settings_path().c_str());
    post_status(L"Enviando ajustes Camera2; el teléfono confirmará si son compatibles con esta lente.");
}

void App::connection_loop(std::stop_token token, std::wstring serial) {
    WSADATA winsock{};
    if (WSAStartup(MAKEWORD(2, 2), &winsock) != 0) { post_status(L"Winsock no pudo iniciar."); return; }
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    try { winrt::init_apartment(winrt::apartment_type::multi_threaded); } catch (...) {}
    HRESULT mfHr = MFStartup(MF_VERSION, MFSTARTUP_FULL);
    if (FAILED(mfHr)) { post_status(L"Media Foundation no pudo iniciar el receptor."); if (SUCCEEDED(comHr)) CoUninitialize(); WSACleanup(); return; }
    AdbClient adb;
    if (!adb.available()) { post_status(L"No se encontró adb.exe. Instala Android SDK Platform Tools."); MFShutdown(); if (SUCCEEDED(comHr)) CoUninitialize(); WSACleanup(); return; }
    post_status(L"Buscando el mismo dispositivo: " + serial);

    while (!token.stop_requested()) {
        const auto inventory = parse_adb_devices(adb.devices().output);
        const auto device = std::find_if(inventory.begin(), inventory.end(), [&](const AdbDevice& item) { return item.serial == serial; });
        if (device == inventory.end()) {
            post_status(L"Esperando que vuelva el mismo S24 (" + serial + L"). No se seleccionará otro teléfono.");
            sleep_cancelable(token, std::chrono::milliseconds(1200));
            continue;
        }
        if (device->state != L"device") {
            post_status(device->state == L"unauthorized" ? L"ADB no está autorizado: desbloquea el S24 y acepta el aviso de depuración USB." : L"El S24 aparece sin conexión en ADB. Revisa el cable USB.");
            sleep_cancelable(token, std::chrono::milliseconds(1500));
            continue;
        }

        const auto controlForward = adb.forward(serial, L"s24webcam_control_v1");
        const auto controlPort = parse_port(controlForward.output);
        if (controlForward.exit_code != 0 || !controlPort) {
            post_status(L"No se pudo crear el reenvío ADB al servidor del teléfono. Abre S24 Webcam y pulsa Iniciar servidor.");
            sleep_cancelable(token, std::chrono::milliseconds(1500));
            continue;
        }
        const auto videoForward = adb.forward(serial, L"s24webcam_video_v1");
        const auto videoPort = parse_port(videoForward.output);
        if (videoForward.exit_code != 0 || !videoPort) {
            adb.remove_forward(serial, controlPort);
            post_status(L"No se pudo crear el reenvío ADB de video.");
            sleep_cancelable(token, std::chrono::milliseconds(1500));
            continue;
        }

        SOCKET video = connect_tcp(videoPort);
        auto control = std::make_shared<ControlChannel>();
        if (video == INVALID_SOCKET || !control->connect_to(controlPort)) {
            if (video != INVALID_SOCKET) closesocket(video);
            adb.remove_forward(serial, controlPort); adb.remove_forward(serial, videoPort);
            post_status(L"Los reenvíos ADB están listos, pero la app del S24 aún no escucha. Inicia su servidor y deja la app activa.");
            sleep_cancelable(token, std::chrono::milliseconds(1500));
            continue;
        }
        video_socket_ = video;
        video_connected_ = false;
        { std::lock_guard lock(control_mutex_); current_control_ = control; }
        post_status(L"Conectado por ADB al S24 " + serial + L". Negociando capacidades Camera2.");
        control->send_json("{\"type\":\"hello\",\"requestId\":\"hello\",\"version\":1}");

        std::jthread videoWorker([this, video, control](std::stop_token videoToken) {
            receive_video(video, videoToken);
            control->interrupt(); // A lost video channel must rebuild both halves of the session.
        });
        bool gotCapabilities = false;
        std::wstring currentCamera;
        std::string line;
        while (!token.stop_requested() && control->read_line(line)) {
            try {
                const auto object = winrt::Windows::Data::Json::JsonObject::Parse(winrt::to_hstring(line));
                const auto messageType = object.GetNamedString(L"type", L"");
                if (messageType == L"capabilities" || (messageType == L"videoConnected" && gotCapabilities)) {
                    handle_control_message(line, currentCamera);
                    gotCapabilities = true;
                    if (streaming_desired_.load() && video_connected_.load()) {
                        std::wstring requested;
                        { std::lock_guard lock(settings_mutex_); requested = saved_camera_; }
                        std::lock_guard cameraLock(camera_mutex_);
                        if (requested.empty()) requested = currentCamera;
                        const auto found = std::find_if(cameras_.begin(), cameras_.end(), [&](const CameraInfo& item) { return item.id == requested && item.has_1080p; });
                        if (found != cameras_.end()) currentCamera = found->id;
                        else {
                            const auto fallback = std::find_if(cameras_.begin(), cameras_.end(), [](const CameraInfo& item) { return item.has_1080p; });
                            if (fallback != cameras_.end()) currentCamera = fallback->id;
                        }
                        if (!currentCamera.empty()) {
                            { std::lock_guard settingsLock(settings_mutex_); saved_camera_ = currentCamera; }
                            const auto config = settings_path();
                            const bool ae = GetPrivateProfileIntW(L"Capture", L"AutoExposure", 1, config.c_str()) != 0;
                            const bool af = GetPrivateProfileIntW(L"Capture", L"AutoFocus", 1, config.c_str()) != 0;
                            wchar_t value[128]{};
                            GetPrivateProfileStringW(L"Capture", L"Iso", L"400", value, static_cast<DWORD>(std::size(value)), config.c_str());
                            const std::wstring iso = value;
                            GetPrivateProfileStringW(L"Capture", L"ExposureMs", L"8", value, static_cast<DWORD>(std::size(value)), config.c_str());
                            const double exposureMs = std::wcstod(value, nullptr);
                            GetPrivateProfileStringW(L"Capture", L"FocusDistance", L"0", value, static_cast<DWORD>(std::size(value)), config.c_str());
                            const double focusDistance = std::wcstod(value, nullptr);
                            const int awb = GetPrivateProfileIntW(L"Capture", L"AwbMode", 1, config.c_str());
                            std::string command = "{\"type\":\"start\",\"requestId\":\"reconnect-start\",\"cameraId\":\"" + json_escape(currentCamera) + "\",\"width\":"+std::to_string(capture_width_.load())+",\"height\":"+std::to_string(capture_height_.load())+",\"fps\":"+std::to_string(capture_fps_.load())+",\"bitrate\":"+std::to_string(capture_bitrate_.load())+",\"autoExposure\":" + std::string(ae ? "true" : "false");
                            if (!ae) command += ",\"iso\":" + json_escape(iso) + ",\"exposureNs\":" + std::to_string(static_cast<std::uint64_t>(std::max(0.0, exposureMs) * 1'000'000.0));
                            command += af ? ",\"autoFocus\":true" : ",\"focusDistance\":" + std::to_string(std::max(0.0, focusDistance));
                            command += ",\"awbMode\":" + std::to_string(awb) + "}";
                            control->send_json(command);
                            post_status(L"Reconectando a la misma lente del S24.");
                        }
                    }
                } else handle_control_message(line, currentCamera);
            } catch (...) { post_status(L"El teléfono envió una respuesta de control inválida."); }
        }
        if (!gotCapabilities && !token.stop_requested()) post_status(L"La negociación con el S24 se interrumpió antes de leer las cámaras.");
        videoWorker.request_stop(); shutdown(video, SD_BOTH); videoWorker.join();
        video_connected_ = false;
        if (video_socket_.load() == video) video_socket_ = INVALID_SOCKET;
        closesocket(video);
        {
            std::lock_guard lock(control_mutex_);
            if (current_control_ == control) current_control_.reset();
        }
        control->close();
        adb.remove_forward(serial, controlPort); adb.remove_forward(serial, videoPort);
        if (!token.stop_requested()) {
            post_status(streaming_desired_.load() ? L"Se perdió la conexión. Recuperando el mismo S24…" : L"Conexión ADB interrumpida. Reintentando el mismo S24…");
            sleep_cancelable(token, std::chrono::milliseconds(700));
        }
    }
    MFShutdown();
    if (SUCCEEDED(comHr)) CoUninitialize();
    WSACleanup();
}

void App::handle_control_message(const std::string& line, std::wstring& currentCamera) {
    const auto object = winrt::Windows::Data::Json::JsonObject::Parse(winrt::to_hstring(line));
    const auto type = object.GetNamedString(L"type", L"");
    if (type == L"capabilities") {
        video_connected_ = object.GetNamedBoolean(L"videoConnected", false);
    } else if (type == L"videoConnected") {
        video_connected_ = true;
    } else if (type == L"videoDisconnected") {
        video_connected_ = false;
        if (streaming_desired_.load()) post_status(L"Video USB desconectado. Se intentará recuperar el mismo S24.");
    }
    if (type == L"capabilities") {
        std::vector<CameraInfo> cameras;
        const auto array = object.GetNamedArray(L"cameras");
        for (const auto& value : array) {
            const auto item = value.GetObject();
            CameraInfo camera;
            camera.id = item.GetNamedString(L"id", L"").c_str();
            camera.name = item.GetNamedString(L"name", L"").c_str();
            if (camera.name.empty()) camera.name = camera.id;
            camera.manual_sensor = item.GetNamedBoolean(L"manualSensor", false);
            camera.min_iso = static_cast<unsigned>(item.GetNamedNumber(L"minIso", 0));
            camera.max_iso = static_cast<unsigned>(item.GetNamedNumber(L"maxIso", 0));
            camera.min_exposure_ns = static_cast<std::uint64_t>(item.GetNamedNumber(L"minExposureNs", 0));
            camera.max_exposure_ns = static_cast<std::uint64_t>(item.GetNamedNumber(L"maxExposureNs", 0));
            camera.min_focus = static_cast<float>(item.GetNamedNumber(L"minFocus", 0));
            camera.max_focus = static_cast<float>(item.GetNamedNumber(L"maxFocus", 0));
            const auto sizes = item.GetNamedArray(L"sizes");
            for (const auto& sizeValue : sizes) {
                const auto size = sizeValue.GetObject();
                if (size.GetNamedNumber(L"width", 0) == 1920 && size.GetNamedNumber(L"height", 0) == 1080) camera.has_1080p = true;
            }
            const auto modes=item.GetNamedArray(L"profiles",winrt::Windows::Data::Json::JsonArray());
            for(const auto& mode:modes) {
                auto m=mode.GetObject();
                for(int index=0;index<3;++index) if(m.GetNamedNumber(L"width")==profiles[index].width && m.GetNamedNumber(L"height")==profiles[index].height && m.GetNamedNumber(L"fps")==profiles[index].fps) camera.profiles.push_back(index);
            }
            cameras.push_back(std::move(camera));
        }
        std::wstring savedCamera;
        { std::lock_guard lock(settings_mutex_); savedCamera = saved_camera_; }
        if (!savedCamera.empty() && std::any_of(cameras.begin(), cameras.end(), [&](const CameraInfo& item) { return item.id == savedCamera; })) currentCamera = savedCamera;
        else if (cameras.empty()) currentCamera.clear();
        else currentCamera = cameras.front().id;
        { std::lock_guard lock(camera_mutex_); cameras_ = cameras; }
        PostMessageW(window_, msg_cameras, 0, reinterpret_cast<LPARAM>(new std::vector<CameraInfo>(std::move(cameras))));
        post_status(L"Capacidades Camera2 recibidas. Selecciona una lente y pulsa Iniciar.");
    } else if (type == L"response" && !object.GetNamedBoolean(L"ok", true)) {
        post_status(L"El S24 rechazó el ajuste: " + std::wstring(object.GetNamedString(L"error", L"sin detalle").c_str()));
    } else if (type == L"captureStarted") {
        const auto width = object.GetNamedNumber(L"width", 1920);
        const auto height = object.GetNamedNumber(L"height", 1080);
        const auto fps = object.GetNamedNumber(L"fps", 30);
        post_status(L"Camera2 activa: " + std::to_wstring(static_cast<int>(width)) + L"×" + std::to_wstring(static_cast<int>(height)) + L" @ " + std::to_wstring(static_cast<int>(fps)) + L" FPS.");
    } else if (type == L"captureError" || type == L"error") {
        post_status(L"Error del teléfono: " + std::wstring(object.GetNamedString(L"message", L"sin detalle").c_str()));
    }
}

void App::post_status(std::wstring text) {
    if (window_) PostMessageW(window_, msg_status, 0, reinterpret_cast<LPARAM>(new std::wstring(std::move(text))));
}
void App::post_metrics(std::wstring text) {
    if (window_) PostMessageW(window_, msg_metrics, 0, reinterpret_cast<LPARAM>(new std::wstring(std::move(text))));
}

std::wstring App::settings_path() const {
    if (!settings_file_.empty()) return settings_file_;
    PWSTR raw{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &raw))) return L"S24Webcam.ini";
    std::filesystem::path path(raw); CoTaskMemFree(raw);
    path /= L"S24Webcam";
    std::error_code ec; std::filesystem::create_directories(path, ec);
    path /= L"settings.ini";
    const_cast<App*>(this)->settings_file_ = path.wstring();
    return settings_file_;
}

void App::load_settings() {
    const auto path = settings_path();
    wchar_t text[512]{};
    GetPrivateProfileStringW(L"Device", L"Serial", L"", text, static_cast<DWORD>(std::size(text)), path.c_str()); saved_serial_ = text;
    GetPrivateProfileStringW(L"Capture", L"CameraId", L"", text, static_cast<DWORD>(std::size(text)), path.c_str()); saved_camera_ = text;
}

void App::save_settings() {
    const auto path = settings_path();
    std::wstring serial, camera;
    { std::lock_guard lock(settings_mutex_); serial = saved_serial_; camera = saved_camera_; }
    WritePrivateProfileStringW(L"Device", L"Serial", serial.c_str(), path.c_str());
    WritePrivateProfileStringW(L"Capture", L"CameraId", camera.c_str(), path.c_str());
}

LRESULT App::handle_message(UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_CREATE:
        create_controls();
        return 0;
    case WM_SIZE:
        layout(LOWORD(lparam), HIWORD(lparam));
        return 0;
    case WM_COMMAND: {
        const int id = LOWORD(wparam);
        const int notification = HIWORD(wparam);
        if(id==id_profile && notification==CBN_SELCHANGE) {
            auto row=SendMessageW(profile_combo_,CB_GETCURSEL,0,0);
            auto index=SendMessageW(profile_combo_,CB_GETITEMDATA,row,0);
            if(index>=0 && index<3)SetWindowTextW(bitrate_edit_,std::to_wstring(profiles[index].bitrate/1000000).c_str());
            save_profile();
        }
        else if (id == id_find && notification == BN_CLICKED) refresh_devices();
        else if (id == id_connect && notification == BN_CLICKED) begin_connection(selected_device());
        else if (id == id_start && notification == BN_CLICKED) start_stream();
        else if (id == id_stop && notification == BN_CLICKED) stop_stream();
        else if (id == id_apply && notification == BN_CLICKED) apply_controls();
        else if (id == id_register && notification == BN_CLICKED) {
            std::wstring result; const bool ok = register_virtual_camera(result); post_status(result);
            if (!ok) MessageBoxW(window_, result.c_str(), L"S24 Webcam: no se pudo registrar", MB_OK | MB_ICONERROR);
        } else if (id == id_unregister && notification == BN_CLICKED) {
            std::wstring result; const bool ok = unregister_virtual_camera(result); post_status(result);
            if (!ok) MessageBoxW(window_, result.c_str(), L"S24 Webcam: no se pudo retirar", MB_OK | MB_ICONERROR);
        } else if (id == id_camera && notification == CBN_SELCHANGE) {
            const auto camera = selected_camera();
            if (!camera.empty()) {
                { std::lock_guard lock(settings_mutex_); saved_camera_ = camera; }
                save_settings();
                if (streaming_desired_) send_command("{\"type\":\"setCamera\",\"requestId\":\"lens\",\"cameraId\":\"" + json_escape(camera) + "\"}");
            }
        }
        return 0;
    }
    case msg_status:
        if (status_label_) { auto* text = reinterpret_cast<std::wstring*>(lparam); SetWindowTextW(status_label_, text->c_str()); delete text; }
        return 0;
    case msg_metrics:
        if (metrics_label_) { auto* text = reinterpret_cast<std::wstring*>(lparam); SetWindowTextW(metrics_label_, text->c_str()); delete text; }
        return 0;
    case msg_cameras: {
        std::unique_ptr<std::vector<CameraInfo>> cameras(reinterpret_cast<std::vector<CameraInfo>*>(lparam));
        if (!cameras) return 0;
        SendMessageW(camera_combo_, CB_RESETCONTENT, 0, 0);
        {
            std::lock_guard lock(camera_mutex_);
            cameras_ = *cameras;
            int selected = -1;
            std::wstring saved;
            { std::lock_guard settingsLock(settings_mutex_); saved = saved_camera_; }
            for (std::size_t i = 0; i < cameras->size(); ++i) {
                const auto label = (*cameras)[i].name + ((*cameras)[i].has_1080p ? L" · 1080p" : L" · sin 1080p");
                const auto row = SendMessageW(camera_combo_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
                SendMessageW(camera_combo_, CB_SETITEMDATA, row, static_cast<LPARAM>(i));
                if ((*cameras)[i].id == saved || (selected < 0 && (*cameras)[i].has_1080p)) selected = static_cast<int>(row);
            }
            if (selected >= 0) SendMessageW(camera_combo_, CB_SETCURSEL, selected, 0);
        }
        return 0;
    }
    case WM_CLOSE:
        if (streaming_desired_) send_command("{\"type\":\"stop\",\"requestId\":\"close\"}");
        stop_connection();
        DestroyWindow(window_);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window_, message, wparam, lparam);
}
void App::receive_video(SOCKET socket, std::stop_token token) {
    struct Packet { protocol::PacketHeader header; std::vector<std::uint8_t> payload; bool reset{}; };
    std::mutex mutex;std::condition_variable ready;std::deque<Packet> queue;
    bool done=false,awaitingKey=true;std::vector<std::uint8_t> config;
    std::atomic<unsigned> dropped{0}; std::atomic<unsigned long long> encodedBytes{0};
    std::atomic<unsigned> published{0};
    bool publicationDone = false;
    std::jthread cameraWorker([&] {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        if (FAILED(com)) {
            post_status(L"No se pudo iniciar el hilo de la cámara virtual.");
            return;
        }
        {
            frames::SharedFrameWriter writer;
            writer.set_mapping_name(frames::mapping_name_for_sid(frames::current_user_sid()));
            VirtualCameraOutput output(writer);
            bool errorReported = false;
            for (;;) {
                std::shared_ptr<const PreviewFrame> frame;
                bool clear = false;
                {
                    std::unique_lock lock(preview_mutex_);
                    camera_frame_ready_.wait(lock, [&] {
                        return publicationDone || clear_camera_frame_ || pending_camera_frame_;
                    });
                    if (publicationDone) break;
                    frame.swap(pending_camera_frame_);
                    clear = std::exchange(clear_camera_frame_, false);
                }
                if (clear) writer.clear_no_signal();
                if (!frame) continue;

                const HRESULT hr = frame->sample
                    ? output.publish(frame->sample.Get(), frame->width, frame->height, frame->color, frame->sequence)
                    : output.publish(frame->nv12, frame->width, frame->height, frame->color, frame->sequence);
                if (hr == S_OK) {
                    ++published;
                    errorReported = false;
                } else if (FAILED(hr) && !errorReported) {
                    post_status(std::format(L"No se pudo publicar en la cámara virtual: 0x{:08X}",
                                            static_cast<unsigned>(hr)));
                    errorReported = true;
                }
            }
            writer.clear_no_signal();
        }
        CoUninitialize();
    });
    std::jthread decoderWorker([&](std::stop_token) {
        const HRESULT com=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        if(FAILED(MFStartup(MF_VERSION))) {post_status(L"Media Foundation no pudo iniciar.");shutdown(socket,SD_BOTH);if(SUCCEEDED(com))CoUninitialize();return;}
        unsigned frames=0,intervalFrames=0;auto last=std::chrono::steady_clock::now();
        std::wstring error;
        auto countFrame=[&](UINT width,UINT height) {
            ++frames;++intervalFrames;
            const auto now=std::chrono::steady_clock::now();
            const double elapsed=std::chrono::duration<double>(now-last).count();
            if(elapsed>=1) {
                const auto bytes=encodedBytes.exchange(0);
                post_metrics(std::format(L"{}×{} | FPS captura: {:.1f} | FPS publicados: {:.1f} | H.264: {:.1f} Mbit/s | recuperaciones: {}",
                    width,height,intervalFrames/elapsed,published.exchange(0)/elapsed,bytes*8.0/elapsed/1000000.0,dropped.load()));
                intervalFrames=0;last=now;
            }
        };
        auto queueFrame = [&](std::shared_ptr<PreviewFrame> frame, UINT width, UINT height) {
            frame->width = width;
            frame->height = height;
            frame->sequence = frames + 1;
            {
                std::lock_guard lock(preview_mutex_);
                if (!streaming_desired_) return;
                latest_frame_ = frame;
                pending_camera_frame_ = std::move(frame);
            }
            camera_frame_ready_.notify_one();
            countFrame(width,height);
        };
        H264Decoder decoder([&](const std::vector<std::uint8_t>& nv12,std::uint64_t,UINT width,UINT height,VideoColor color) {
            auto frame = std::make_shared<PreviewFrame>();
            frame->nv12 = nv12;
            frame->color = color;
            queueFrame(std::move(frame), width, height);
        });
        decoder.set_gpu_callback([&](IMFSample* sample,UINT width,UINT height,VideoColor color) {
            auto frame = std::make_shared<PreviewFrame>();
            frame->sample = sample;
            frame->color = color;
            queueFrame(std::move(frame), width, height);
        });
        std::vector<std::uint8_t> installed;
        for(;;) {
            Packet packet;
            {std::unique_lock lock(mutex);ready.wait(lock,[&]{return done||!queue.empty();});if(queue.empty()&&done)break;packet=std::move(queue.front());queue.pop_front();}
            if(packet.header.kind==protocol::packet_config) {
                if(installed!=packet.payload) {
                    if(!decoder.configure(packet.payload,capture_width_,capture_height_,capture_fps_,error))break;
                    installed=packet.payload;
                } else if(packet.reset)decoder.flush(packet.payload);
            } else if(!decoder.decode(packet.payload,packet.header.presentation_time_us,error) && !error.empty())break;
        }
        if(!error.empty())post_status(L"Decodificación: "+error);
        shutdown(socket,SD_BOTH);
        decoder.reset();MFShutdown();if(SUCCEEDED(com))CoUninitialize();
    });
    DWORD timeout=3500;setsockopt(socket,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<const char*>(&timeout),sizeof(timeout));
    while(!token.stop_requested()) {
        std::array<std::uint8_t,protocol::header_bytes> bytes{};protocol::PacketHeader header{};
        if(!socket_read_exact(socket,bytes.data(),bytes.size()))break;
        if(protocol::parse_header(bytes,header)!=protocol::ParseStatus::complete) {post_status(L"Paquete de video inválido; recuperando sesión.");break;}
        std::vector<std::uint8_t> payload(header.payload_bytes);
        if(!payload.empty()&&!socket_read_exact(socket,payload.data(),payload.size()))break;
        encodedBytes+=payload.size();
        if(header.kind==protocol::packet_heartbeat)continue;
        std::lock_guard lock(mutex);
        if(header.kind==protocol::packet_config) {config=payload;continue;}
        const bool key=(header.flags&protocol::flag_key_frame)!=0;
        if(queue.size()>=3) {queue.clear();awaitingKey=true;++dropped;send_command("{\"type\":\"requestKeyframe\",\"requestId\":\"backpressure\"}");}
        if(awaitingKey) {
            if(!key||config.empty())continue;
            auto configHeader=header;configHeader.kind=protocol::packet_config;
            queue.push_back({configHeader,config,true});awaitingKey=false;
        }
        queue.push_back({header,std::move(payload),false});ready.notify_one();
    }
    {std::lock_guard lock(mutex);done=true;queue.clear();}ready.notify_one();decoderWorker.join();
    {
        std::lock_guard lock(preview_mutex_);
        latest_frame_.reset();
        pending_camera_frame_.reset();
        publicationDone = true;
    }
    camera_frame_ready_.notify_one();
    cameraWorker.join();
}
void App::present_preview() {
    std::shared_ptr<const PreviewFrame> frame;
    {std::lock_guard lock(preview_mutex_);frame=latest_frame_;}
    if(!frame) {
        if(presented_frame_) {gpu_preview_.reset();presented_frame_.reset();InvalidateRect(preview_,nullptr,FALSE);}
        return;
    }
    RECT bounds{};GetClientRect(preview_,&bounds);
    if(presented_frame_==frame && EqualRect(&bounds,&last_preview_bounds_))return;
    last_preview_bounds_=bounds;
    const HRESULT hr=frame->sample?gpu_preview_.render_surface(preview_,frame->sample.Get(),frame->width,frame->height,frame->color):
        gpu_preview_.render(preview_,frame->nv12,frame->width,frame->height,frame->color);
    if(FAILED(hr) && !gpu_error_reported_) {post_status(std::format(L"Direct3D no pudo presentar el video: 0x{:08X}",static_cast<unsigned>(hr)));gpu_error_reported_=true;}
    if(SUCCEEDED(hr))gpu_error_reported_=false;
    presented_frame_=std::move(frame);
}
void App::paint_preview(HDC dc,const RECT& bounds) {
    FillRect(dc,&bounds,static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
    SetTextColor(dc,RGB(230,230,230));SetBkMode(dc,TRANSPARENT);
    DrawTextW(dc,L"Sin señal — conecta el S24 e inicia la captura",-1,const_cast<RECT*>(&bounds),DT_CENTER|DT_VCENTER|DT_SINGLELINE);
}
} // namespace s24
