#pragma once

#include <WinSock2.h>
#include <Windows.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include "GpuPreview.h"

namespace s24 {
struct CameraInfo {
    std::wstring id;
    std::wstring name;
    bool manual_sensor{};
    unsigned min_iso{}, max_iso{};
    std::uint64_t min_exposure_ns{}, max_exposure_ns{};
    float min_focus{}, max_focus{};
    bool has_1080p{};
    std::vector<int> profiles;
};

class App {
public:
    int run(HINSTANCE instance, int show_command);

private:
    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK preview_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam);
    LRESULT handle_message(UINT message, WPARAM wparam, LPARAM lparam);
    void create_controls();
    void layout(int width, int height);
    void refresh_devices();
    void begin_connection(std::wstring serial);
    void stop_connection();
    void connection_loop(std::stop_token token, std::wstring serial);
    void receive_video(SOCKET socket, std::stop_token token);
    void handle_control_message(const std::string& line, std::wstring& current_camera);
    void start_stream();
    void stop_stream();
    void apply_controls();
    void send_command(const std::string& json);
    void post_status(std::wstring text);
    void post_metrics(std::wstring text);
    void present_preview();
    void refresh_profile_controls();
    void save_profile();
    void paint_preview(HDC dc, const RECT& bounds);
    std::wstring selected_device() const;
    std::wstring selected_camera() const;
    void load_settings();
    void save_settings();
    std::wstring settings_path() const;

    HINSTANCE instance_{};
    HWND window_{};
    HWND preview_{};
    HWND device_combo_{};
    HWND camera_combo_{};
    HWND status_label_{};
    HWND metrics_label_{};
    HWND auto_exposure_{};
    HWND iso_edit_{};
    HWND exposure_edit_{};
    HWND autofocus_{};
    HWND focus_edit_{};
    HWND awb_combo_{};
    HWND profile_combo_{}, bitrate_edit_{};
    std::atomic<UINT> capture_width_{1920}, capture_height_{1080}, capture_fps_{30}, capture_bitrate_{20000000};
    std::jthread worker_;
    std::atomic<bool> streaming_desired_{ false };
    std::atomic<bool> video_connected_{ false };
    std::atomic<SOCKET> video_socket_{ INVALID_SOCKET };
    std::shared_ptr<class ControlChannel> current_control_;
    mutable std::mutex control_mutex_;
    mutable std::mutex camera_mutex_;
    mutable std::mutex settings_mutex_;
    std::vector<CameraInfo> cameras_;
    std::vector<std::wstring> device_serials_;
    struct PreviewFrame {
        std::vector<std::uint8_t> nv12;
        Microsoft::WRL::ComPtr<IMFSample> sample;
        UINT width{}, height{};
        VideoColor color{};
        std::uint64_t sequence{};
    };
    std::shared_ptr<const PreviewFrame> latest_frame_, presented_frame_, pending_camera_frame_;
    GpuPreview gpu_preview_;
    RECT last_preview_bounds_{};
    bool gpu_error_reported_{};
    mutable std::mutex preview_mutex_;
    std::condition_variable camera_frame_ready_;
    bool clear_camera_frame_{};
    std::wstring settings_file_;
    std::wstring saved_serial_;
    std::wstring saved_camera_;
};
} // namespace s24
