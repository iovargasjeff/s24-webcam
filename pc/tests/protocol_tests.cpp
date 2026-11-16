#include "VideoProtocol.h"

#include <array>
#include <iostream>

int main() {
    using namespace s24::protocol;
    PacketHeader input{version, packet_frame, flag_key_frame, 0x01020304, 0x0102030405060708ull, 3};
    const auto bytes = make_header(input);
    PacketHeader output{};
    if (parse_header(std::span(bytes), output) != ParseStatus::complete ||
        output.kind != packet_frame || output.flags != flag_key_frame ||
        output.sequence != input.sequence || output.presentation_time_us != input.presentation_time_us || output.payload_bytes != 3) return 1;
    if (parse_header(std::span(bytes).first(header_bytes - 1), output) != ParseStatus::incomplete) return 2;
    auto invalid = bytes; invalid[0] = 'X';
    if (parse_header(std::span(invalid), output) != ParseStatus::invalid) return 3;
    invalid = bytes; invalid[4] = 2;
    if (parse_header(std::span(invalid), output) != ParseStatus::invalid) return 4;
    invalid = bytes; invalid[20] = 0x80; invalid[21] = 0; invalid[22] = 0; invalid[23] = 1;
    if (parse_header(std::span(invalid), output) != ParseStatus::invalid) return 5;
    std::cout << "Protocol framing checks passed\n";
    return 0;
}
