#include "VideoProtocol.h"

namespace s24::protocol {
namespace {
std::uint16_t read_u16(const std::uint8_t* p) noexcept {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}
std::uint32_t read_u32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
}
std::uint64_t read_u64(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint64_t>(read_u32(p)) << 32) | read_u32(p + 4);
}
void write_be(std::uint8_t* p, std::uint64_t value, std::size_t bytes) noexcept {
    for (std::size_t i = 0; i < bytes; ++i) {
        p[bytes - 1 - i] = static_cast<std::uint8_t>(value & 0xffu);
        value >>= 8;
    }
}
}

ParseStatus parse_header(std::span<const std::uint8_t> bytes, PacketHeader& out) noexcept {
    if (bytes.size() < header_bytes) return ParseStatus::incomplete;
    if (bytes[0] != 'S' || bytes[1] != '2' || bytes[2] != '4' || bytes[3] != 'V') return ParseStatus::invalid;
    out.version = bytes[4];
    out.kind = bytes[5];
    out.flags = read_u16(bytes.data() + 6);
    out.sequence = read_u32(bytes.data() + 8);
    out.presentation_time_us = read_u64(bytes.data() + 12);
    out.payload_bytes = read_u32(bytes.data() + 20);
    if (out.version != version || out.payload_bytes > max_packet_bytes) return ParseStatus::invalid;
    if (out.kind != packet_config && out.kind != packet_frame && out.kind != packet_heartbeat) return ParseStatus::invalid;
    if (out.kind == packet_heartbeat && out.payload_bytes != 0) return ParseStatus::invalid;
    if (out.kind != packet_heartbeat && out.payload_bytes == 0) return ParseStatus::invalid;
    return ParseStatus::complete;
}

std::array<std::uint8_t, header_bytes> make_header(const PacketHeader& header) noexcept {
    std::array<std::uint8_t, header_bytes> bytes{};
    bytes[0] = 'S'; bytes[1] = '2'; bytes[2] = '4'; bytes[3] = 'V';
    bytes[4] = header.version; bytes[5] = header.kind;
    write_be(bytes.data() + 6, header.flags, 2);
    write_be(bytes.data() + 8, header.sequence, 4);
    write_be(bytes.data() + 12, header.presentation_time_us, 8);
    write_be(bytes.data() + 20, header.payload_bytes, 4);
    return bytes;
}
} // namespace s24::protocol
