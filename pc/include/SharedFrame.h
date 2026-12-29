#pragma once

#include <Windows.h>
#include <cstdint>
#include <mutex>
#include <string>

namespace s24::frames {
inline constexpr std::uint32_t width = 1920;
inline constexpr std::uint32_t height = 1080;
inline constexpr std::uint32_t y_bytes = width * height;
inline constexpr std::uint32_t frame_bytes = y_bytes * 3 / 2;
inline constexpr std::uint32_t bgra_bytes = y_bytes * 4;
inline constexpr std::uint32_t default_fps = 30;
inline constexpr std::uint32_t high_fps = 60;
inline constexpr std::uint32_t magic = 0x53323446; // S24F
inline constexpr std::uint32_t protocol_version_v2 = 2;
inline constexpr std::uint32_t slot_count = 3;

inline constexpr std::uint32_t format_none = 0;
inline constexpr std::uint32_t format_nv12 = 1;
inline constexpr std::uint32_t format_bgra = 2;

struct alignas(8) SharedFrameSlot {
    volatile LONG version;
    std::uint32_t format; // format_nv12 or format_bgra
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t stride;
    std::uint32_t pixel_bytes;
    std::uint64_t sequence;
    std::uint64_t timestamp_100ns;
    std::uint8_t pixels[bgra_bytes];
};

struct alignas(8) SharedFrameLayout {
    std::uint32_t signature;
    std::uint32_t protocol_version;
    volatile LONG active_slot;
    volatile LONG consumer_format; // 0=none, 1=NV12, 2=BGRA
    std::uint64_t consumer_heartbeat_100ns;
    SharedFrameSlot slots[slot_count];
};

class SharedFrameWriter {
public:
    SharedFrameWriter() = default;
    ~SharedFrameWriter();
    SharedFrameWriter(const SharedFrameWriter&) = delete;
    SharedFrameWriter& operator=(const SharedFrameWriter&) = delete;

    void set_mapping_name(std::wstring mapping_name);
    bool open_existing();
    std::uint32_t consumer_requested_format() const noexcept;
    bool write_nv12(const std::uint8_t* bytes, std::uint32_t src_width,
                    std::uint32_t src_height, std::uint32_t src_stride,
                    std::uint64_t sequence, std::uint64_t timestamp_100ns);
    bool write_nv12_planes(const std::uint8_t* y, const std::uint8_t* uv,
                           std::uint32_t src_stride, std::uint64_t sequence);
    bool write_bgra(const std::uint8_t* bgra, std::uint32_t src_stride,
                    std::uint64_t sequence);
    void clear_no_signal();
    void close() noexcept;

private:
    void signal_frame_event() noexcept;

    std::wstring mapping_name_;
    HANDLE mapping_{};
    HANDLE frame_event_{};
    SharedFrameLayout* view_{};
    std::mutex write_mutex_;
};

class SharedFrameReader {
public:
    ~SharedFrameReader();
    SharedFrameReader() = default;
    SharedFrameReader(const SharedFrameReader&) = delete;
    SharedFrameReader& operator=(const SharedFrameReader&) = delete;

    bool open_or_create_global(const std::wstring& mapping_name, const std::wstring& user_sid) noexcept;
    void set_consumer_format(std::uint32_t format) noexcept;
    void wait_for_new_frame(std::uint64_t last_sequence, DWORD timeout_ms) noexcept;
    bool copy_latest(std::uint8_t* destination, LONG destination_stride,
                     std::uint32_t dst_width, std::uint32_t dst_height,
                     std::uint32_t expected_format = format_none,
                     std::uint32_t* out_format = nullptr,
                     std::uint64_t* out_sequence = nullptr) noexcept;

private:
    HANDLE mapping_{};
    HANDLE frame_event_{};
    SharedFrameLayout* view_{};
};

void fill_no_signal_nv12(std::uint8_t* destination, LONG destination_stride,
                         std::uint32_t dst_width, std::uint32_t dst_height) noexcept;
void fill_no_signal_bgra(std::uint8_t* destination, LONG destination_stride,
                         std::uint32_t dst_width, std::uint32_t dst_height,
                         std::uint32_t alpha_mask) noexcept;
std::wstring current_user_sid();
std::wstring mapping_name_for_sid(const std::wstring& sid);
std::wstring event_name_for_mapping(const std::wstring& mapping_name);
} // namespace s24::frames
