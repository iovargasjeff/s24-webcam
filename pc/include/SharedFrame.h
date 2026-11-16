#pragma once

#include <Windows.h>
#include <cstdint>
#include <mutex>
#include <vector>

namespace s24::frames {
inline constexpr std::uint32_t width = 1920;
inline constexpr std::uint32_t height = 1080;
inline constexpr std::uint32_t y_bytes = width * height;
inline constexpr std::uint32_t frame_bytes = y_bytes * 3 / 2;
inline constexpr std::uint32_t magic = 0x53323446; // S24F
inline constexpr std::uint32_t slot_count = 3;

struct alignas(8) SharedFrameSlot {
    volatile LONG version;
    std::uint32_t width;
    std::uint32_t height;
    std::uint32_t stride;
    std::uint32_t pixel_bytes;
    std::uint64_t sequence;
    std::uint64_t timestamp_100ns;
    std::uint8_t pixels[frame_bytes];
};

struct alignas(8) SharedFrameLayout {
    std::uint32_t signature;
    std::uint32_t protocol_version;
    volatile LONG active_slot;
    std::uint32_t reserved;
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
    bool write_nv12(const std::uint8_t* bytes, std::uint32_t src_width,
                    std::uint32_t src_height, std::uint32_t src_stride,
                    std::uint64_t sequence, std::uint64_t timestamp_100ns);
    void clear_no_signal();
    void close() noexcept;

private:
    std::wstring mapping_name_;
    HANDLE mapping_{};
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
    bool copy_latest(std::uint8_t* destination, LONG destination_stride,
                     std::uint32_t dst_width, std::uint32_t dst_height) noexcept;

private:
    HANDLE mapping_{};
    SharedFrameLayout* view_{};
    std::vector<std::uint8_t> snapshot_;
};

void fill_no_signal_nv12(std::uint8_t* destination, LONG destination_stride,
                         std::uint32_t dst_width, std::uint32_t dst_height) noexcept;
std::wstring current_user_sid();
std::wstring mapping_name_for_sid(const std::wstring& sid);
} // namespace s24::frames
