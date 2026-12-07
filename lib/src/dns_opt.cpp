#include "microdns/dns_opt.hpp"

#include <algorithm>

namespace microdns {

Edns Edns::from_fields(std::uint16_t rrclass, std::uint32_t ttl) {
    return Edns{
        .udp_payload_size = rrclass,
        .extended_rcode = static_cast<std::uint8_t>(ttl >> 24),
        .version = static_cast<std::uint8_t>(ttl >> 16),
        .dnssec_ok = (ttl & 0x8000) != 0,
    };
}

std::size_t udp_size_limit(const std::optional<Edns>& edns) {
    if (!edns) {
        return classic_udp_limit;
    }
    return std::clamp<std::size_t>(edns->udp_payload_size, classic_udp_limit, edns_payload_size);
}

void encode_opt(ByteWriter& writer, Rcode rcode) {
    const auto extended = static_cast<std::uint32_t>((static_cast<std::uint16_t>(rcode) >> 4) & 0xff);
    writer.u8(0); // root owner name
    writer.u16(type_opt);
    writer.u16(edns_payload_size);
    writer.u32(extended << 24); // extended RCODE, version 0, DO clear
    writer.u16(0);              // no options
}

} // namespace microdns
