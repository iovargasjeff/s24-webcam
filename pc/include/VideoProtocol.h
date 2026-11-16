#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace s24::protocol {

inline constexpr std::uint8_t version = 1;
inline constexpr std::size_t header_bytes = 24;
inline constexpr std::uint32_t max_packet_bytes = 4u * 1024u * 1024u;
inline constexpr std::uint8_t packet_config = 1;
inline constexpr std::uint8_t packet_frame = 2;
inline constexpr std::uint8_t packet_heartbeat = 3;
inline constexpr std::uint16_t flag_key_frame = 1;

struct PacketHeader {
    std::uint8_t version{};
    std::uint8_t kind{};
    std::uint16_t flags{};
    std::uint32_t sequence{};
    std::uint64_t presentation_time_us{};
    std::uint32_t payload_bytes{};
};

enum class ParseStatus { complete, incomplete, invalid };

// Parses the Android wire header (big-endian) and rejects unbounded or unknown packets.
ParseStatus parse_header(std::span<const std::uint8_t> bytes, PacketHeader& out) noexcept;
std::array<std::uint8_t, header_bytes> make_header(const PacketHeader& header) noexcept;

} // namespace s24::protocol
