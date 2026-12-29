#include "SharedFrame.h"

#include <sddl.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace s24::frames {
namespace {
std::uint64_t system_time_100ns() noexcept {
    FILETIME time{};
    GetSystemTimeAsFileTime(&time);
    ULARGE_INTEGER value{};
    value.LowPart = time.dwLowDateTime;
    value.HighPart = time.dwHighDateTime;
    return value.QuadPart;
}

void initialize_layout(SharedFrameLayout* layout) noexcept {
    std::memset(layout, 0, sizeof(*layout));
    layout->signature = magic;
    layout->protocol_version = protocol_version_v2;
    layout->active_slot = 0;
    layout->consumer_format = format_none;
    for (auto& slot : layout->slots) {
        slot.format = format_nv12;
        slot.width = width;
        slot.height = height;
        slot.stride = width;
        slot.pixel_bytes = frame_bytes;
        std::memset(slot.pixels, 16, y_bytes);
        std::memset(slot.pixels + y_bytes, 128, frame_bytes - y_bytes);
    }
}

bool valid_layout(const SharedFrameLayout* layout) noexcept {
    return layout && layout->signature == magic && layout->protocol_version == protocol_version_v2;
}

void copy_rows(std::uint8_t* destination, std::ptrdiff_t destination_stride,
               const std::uint8_t* source, std::size_t source_stride,
               std::size_t row_bytes, std::uint32_t rows) noexcept {
    if (destination_stride == static_cast<std::ptrdiff_t>(row_bytes) && source_stride == row_bytes) {
        std::memcpy(destination, source, row_bytes * rows);
        return;
    }
    for (std::uint32_t row = 0; row < rows; ++row) {
        std::memcpy(destination + static_cast<std::ptrdiff_t>(row) * destination_stride,
                    source + static_cast<std::size_t>(row) * source_stride, row_bytes);
    }
}
} // namespace

std::wstring current_user_sid() {
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    DWORD bytes{};
    (void)GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    if (!bytes) { CloseHandle(token); return {}; }
    std::vector<std::uint8_t> buffer(bytes);
    if (!GetTokenInformation(token, TokenUser, buffer.data(), bytes, &bytes)) { CloseHandle(token); return {}; }
    CloseHandle(token);
    const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
    LPWSTR rawSid{};
    if (!ConvertSidToStringSidW(user->User.Sid, &rawSid)) return {};
    std::wstring result(rawSid);
    LocalFree(rawSid);
    return result;
}

std::wstring mapping_name_for_sid(const std::wstring& sid) {
    if (sid.empty()) return {};
    return L"Global\\S24WebcamFramesV2_" + sid;
}

std::wstring event_name_for_mapping(const std::wstring& mapping_name) {
    if (mapping_name.empty()) return {};
    return mapping_name + L"_Event";
}

SharedFrameWriter::~SharedFrameWriter() { close(); }

void SharedFrameWriter::set_mapping_name(std::wstring mapping_name) {
    std::lock_guard lock(write_mutex_);
    close();
    mapping_name_ = std::move(mapping_name);
}

bool SharedFrameWriter::open_existing() {
    if (view_) return true;
    if (mapping_name_.empty()) return false;
    mapping_ = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, mapping_name_.c_str());
    if (!mapping_) return false;
    view_ = static_cast<SharedFrameLayout*>(MapViewOfFile(mapping_, FILE_MAP_READ | FILE_MAP_WRITE,
        0, 0, sizeof(SharedFrameLayout)));
    if (!valid_layout(view_)) {
        close();
        return false;
    }
    const auto eventName = event_name_for_mapping(mapping_name_);
    if (!eventName.empty()) {
        frame_event_ = OpenEventW(EVENT_MODIFY_STATE, FALSE, eventName.c_str());
    }
    return true;
}

std::uint32_t SharedFrameWriter::consumer_requested_format() const noexcept {
    if (!view_) return format_none;
    return static_cast<std::uint32_t>(InterlockedCompareExchange(
        const_cast<volatile LONG*>(&view_->consumer_format), 0, 0));
}

void SharedFrameWriter::signal_frame_event() noexcept {
    if (!frame_event_ && !mapping_name_.empty()) {
        const auto eventName = event_name_for_mapping(mapping_name_);
        if (!eventName.empty()) frame_event_ = OpenEventW(EVENT_MODIFY_STATE, FALSE, eventName.c_str());
    }
    if (frame_event_) (void)SetEvent(frame_event_);
}

bool SharedFrameWriter::write_nv12(const std::uint8_t* bytes, std::uint32_t src_width,
                                   std::uint32_t src_height, std::uint32_t src_stride,
                                   std::uint64_t sequence, std::uint64_t /*timestamp_100ns*/) {
    if (!bytes || src_width != width || src_height != height || src_stride < width) return false;
    return write_nv12_planes(bytes, bytes + static_cast<std::size_t>(src_stride) * src_height,
                             src_stride, sequence);
}

bool SharedFrameWriter::write_nv12_planes(const std::uint8_t* y, const std::uint8_t* uv,
                                          std::uint32_t src_stride, std::uint64_t sequence) {
    if (!y || !uv || src_stride < width) return false;
    std::lock_guard lock(write_mutex_);
    if (!open_existing()) return false;

    const LONG active = InterlockedCompareExchange(&view_->active_slot, 0, 0);
    const LONG next = (active >= 0 && active < static_cast<LONG>(slot_count))
        ? (active + 1) % static_cast<LONG>(slot_count) : 0;
    auto& slot = view_->slots[next];
    const LONG version = InterlockedCompareExchange(&slot.version, 0, 0);
    (void)InterlockedExchange(&slot.version, version | 1);
    slot.format = format_nv12;
    slot.width = width;
    slot.height = height;
    slot.stride = width;
    slot.pixel_bytes = frame_bytes;
    slot.sequence = sequence;
    slot.timestamp_100ns = system_time_100ns();

    copy_rows(slot.pixels, width, y, src_stride, width, height);
    copy_rows(slot.pixels + y_bytes, width, uv, src_stride, width, height / 2);

    (void)InterlockedIncrement(&slot.version);
    (void)InterlockedExchange(&view_->active_slot, next);
    signal_frame_event();
    return true;
}

bool SharedFrameWriter::write_bgra(const std::uint8_t* bgra, std::uint32_t src_stride,
                                   std::uint64_t sequence) {
    const std::uint32_t rowBytes = width * 4;
    if (!bgra || src_stride < rowBytes) return false;
    std::lock_guard lock(write_mutex_);
    if (!open_existing()) return false;

    const LONG active = InterlockedCompareExchange(&view_->active_slot, 0, 0);
    const LONG next = (active >= 0 && active < static_cast<LONG>(slot_count))
        ? (active + 1) % static_cast<LONG>(slot_count) : 0;
    auto& slot = view_->slots[next];
    const LONG version = InterlockedCompareExchange(&slot.version, 0, 0);
    (void)InterlockedExchange(&slot.version, version | 1);
    slot.format = format_bgra;
    slot.width = width;
    slot.height = height;
    slot.stride = rowBytes;
    slot.pixel_bytes = bgra_bytes;
    slot.sequence = sequence;
    slot.timestamp_100ns = system_time_100ns();

    copy_rows(slot.pixels, rowBytes, bgra, src_stride, rowBytes, height);

    (void)InterlockedIncrement(&slot.version);
    (void)InterlockedExchange(&view_->active_slot, next);
    signal_frame_event();
    return true;
}

void SharedFrameWriter::clear_no_signal() {
    static const std::vector<std::uint8_t> blank = [] {
        std::vector<std::uint8_t> value(frame_bytes);
        std::memset(value.data(), 16, y_bytes);
        std::memset(value.data() + y_bytes, 128, frame_bytes - y_bytes);
        return value;
    }();
    (void)write_nv12(blank.data(), width, height, width, 0, system_time_100ns());
}

void SharedFrameWriter::close() noexcept {
    if (frame_event_) { CloseHandle(frame_event_); frame_event_ = nullptr; }
    if (view_) { UnmapViewOfFile(view_); view_ = nullptr; }
    if (mapping_) { CloseHandle(mapping_); mapping_ = nullptr; }
}

SharedFrameReader::~SharedFrameReader() {
    if (view_) {
        (void)InterlockedExchange(&view_->consumer_format, format_none);
        UnmapViewOfFile(view_);
    }
    if (frame_event_) CloseHandle(frame_event_);
    if (mapping_) CloseHandle(mapping_);
}

bool SharedFrameReader::open_or_create_global(const std::wstring& name, const std::wstring& user_sid) noexcept {
    if (view_) return true;
    if (name.empty() || user_sid.empty()) return false;

    const std::wstring sddl = L"D:(A;;GA;;;SY)(A;;GA;;;LS)(A;;GA;;;" + user_sid + L")";
    PSECURITY_DESCRIPTOR descriptor{};
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
            &descriptor, nullptr)) return false;
    SECURITY_ATTRIBUTES security{};
    security.nLength = sizeof(security);
    security.lpSecurityDescriptor = descriptor;
    security.bInheritHandle = FALSE;

    bool created = false;
    mapping_ = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name.c_str());
    if (!mapping_) {
        mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, &security, PAGE_READWRITE, 0,
            static_cast<DWORD>(sizeof(SharedFrameLayout)), name.c_str());
        const DWORD createError = GetLastError();
        if (!mapping_) {
            LocalFree(descriptor);
            return false;
        }
        created = createError != ERROR_ALREADY_EXISTS;
    }

    const auto eventName = event_name_for_mapping(name);
    if (!eventName.empty()) {
        frame_event_ = CreateEventW(&security, FALSE, FALSE, eventName.c_str());
    }
    LocalFree(descriptor);

    view_ = static_cast<SharedFrameLayout*>(MapViewOfFile(mapping_, FILE_MAP_READ | FILE_MAP_WRITE,
        0, 0, sizeof(SharedFrameLayout)));
    if (!view_) {
        if (frame_event_) { CloseHandle(frame_event_); frame_event_ = nullptr; }
        CloseHandle(mapping_); mapping_ = nullptr;
        return false;
    }
    if (created) initialize_layout(view_);
    else if (!valid_layout(view_)) {
        UnmapViewOfFile(view_); view_ = nullptr;
        if (frame_event_) { CloseHandle(frame_event_); frame_event_ = nullptr; }
        CloseHandle(mapping_); mapping_ = nullptr;
        return false;
    }
    return true;
}

void SharedFrameReader::set_consumer_format(std::uint32_t format) noexcept {
    if (!view_) return;
    (void)InterlockedExchange(&view_->consumer_format, static_cast<LONG>(format));
    view_->consumer_heartbeat_100ns = system_time_100ns();
}

void SharedFrameReader::wait_for_new_frame(std::uint64_t last_sequence, DWORD timeout_ms) noexcept {
    if (!view_ || !frame_event_ || timeout_ms == 0) return;
    const LONG index = InterlockedCompareExchange(&view_->active_slot, 0, 0);
    if (index >= 0 && index < static_cast<LONG>(slot_count)) {
        const auto& slot = view_->slots[index];
        if (slot.sequence != 0 && slot.sequence != last_sequence) return;
    }
    (void)WaitForSingleObject(frame_event_, timeout_ms);
}

bool SharedFrameReader::copy_latest(std::uint8_t* destination, LONG destination_stride,
                                    std::uint32_t dst_width, std::uint32_t dst_height,
                                    std::uint32_t expected_format,
                                    std::uint32_t* out_format,
                                    std::uint64_t* out_sequence) noexcept {
    if (!destination || !view_ || dst_width != width || dst_height != height || !valid_layout(view_)) return false;
    view_->consumer_heartbeat_100ns = system_time_100ns();

    for (int attempt = 0; attempt < 3; ++attempt) {
        const LONG index = InterlockedCompareExchange(&view_->active_slot, 0, 0);
        if (index < 0 || index >= static_cast<LONG>(slot_count)) return false;
        auto& slot = view_->slots[index];
        const LONG before = InterlockedCompareExchange(&slot.version, 0, 0);
        if (before & 1) continue;
        const auto timestamp = slot.timestamp_100ns;
        const auto fmt = slot.format;
        const auto seq = slot.sequence;
        if (slot.width != width || slot.height != height) return false;
        if (fmt != format_nv12 && fmt != format_bgra) return false;
        if (expected_format != format_none && fmt != expected_format) return false;
        const auto expectedBytes = fmt == format_bgra ? bgra_bytes : frame_bytes;
        const auto expectedStride = fmt == format_bgra ? width * 4 : width;
        if (slot.stride != expectedStride || slot.pixel_bytes != expectedBytes) return false;

        const auto now = system_time_100ns();
        if (now < timestamp || now - timestamp > 15'000'000ULL) return false; // 1.5 seconds

        if (fmt == format_nv12) {
            if (destination_stride < static_cast<LONG>(width)) return false;
            if (destination_stride == static_cast<LONG>(width)) {
                std::memcpy(destination, slot.pixels, frame_bytes);
            } else {
                copy_rows(destination, destination_stride, slot.pixels, width, width, height);
                auto* uv = destination + static_cast<std::size_t>(destination_stride) * height;
                copy_rows(uv, destination_stride, slot.pixels + y_bytes, width, width, height / 2);
            }
        } else {
            const auto rowBytes = static_cast<std::size_t>(width) * 4;
            const auto absStride = destination_stride < 0 ? -static_cast<std::ptrdiff_t>(destination_stride)
                                                          : static_cast<std::ptrdiff_t>(destination_stride);
            if (absStride < static_cast<std::ptrdiff_t>(rowBytes)) return false;
            copy_rows(destination, destination_stride, slot.pixels, rowBytes, rowBytes, height);
        }

        MemoryBarrier();
        if (InterlockedCompareExchange(&slot.version, 0, 0) == before) {
            if (out_format) *out_format = fmt;
            if (out_sequence) *out_sequence = seq;
            return true;
        }
    }
    return false;
}

void fill_no_signal_nv12(std::uint8_t* destination, LONG destination_stride,
                         std::uint32_t dst_width, std::uint32_t dst_height) noexcept {
    if (!destination || destination_stride < static_cast<LONG>(dst_width)) return;
    for (std::uint32_t row = 0; row < dst_height; ++row)
        std::memset(destination + static_cast<std::size_t>(row) * destination_stride, 16, dst_width);
    auto* uv = destination + static_cast<std::size_t>(destination_stride) * dst_height;
    for (std::uint32_t row = 0; row < dst_height / 2; ++row)
        std::memset(uv + static_cast<std::size_t>(row) * destination_stride, 128, dst_width);
}

void fill_no_signal_bgra(std::uint8_t* destination, LONG destination_stride,
                         std::uint32_t dst_width, std::uint32_t dst_height,
                         std::uint32_t alpha_mask) noexcept {
    if (!destination) return;
    const auto rowBytes = static_cast<std::ptrdiff_t>(dst_width) * 4;
    const auto absStride = destination_stride < 0 ? -static_cast<std::ptrdiff_t>(destination_stride)
                                                  : static_cast<std::ptrdiff_t>(destination_stride);
    if (absStride < rowBytes) return;
    for (std::uint32_t row = 0; row < dst_height; ++row) {
        auto* dst = reinterpret_cast<std::uint32_t*>(destination + static_cast<std::ptrdiff_t>(row) * destination_stride);
        std::fill_n(dst, dst_width, alpha_mask);
    }
}

} // namespace s24::frames
