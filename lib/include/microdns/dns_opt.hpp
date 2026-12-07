#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

#include "microdns/dns_header.hpp"
#include "microdns/wire_bytes.hpp"

namespace microdns {

// RR type of the EDNS(0) OPT pseudo-record (RFC 6891 §6.1.1).
inline constexpr std::uint16_t type_opt = 41;
// UDP payload size microdns advertises in its own OPT record.
inline constexpr std::uint16_t edns_payload_size = 1232;
// UDP limit for clients without EDNS (RFC 1035 §4.2.1); also the floor for
// smaller advertised sizes (RFC 6891 §6.2.3).
inline constexpr std::size_t classic_udp_limit = 512;

// The fields of a query's OPT record (RFC 6891 §6.1.2-6.1.3). Options in the
// RDATA are not interpreted.
struct Edns {
    std::uint16_t udp_payload_size = classic_udp_limit; // the OPT's CLASS
    std::uint8_t extended_rcode = 0;                    // upper eight RCODE bits
    std::uint8_t version = 0;
    bool dnssec_ok = false;

    // Splits the OPT's CLASS and TTL fields into their EDNS meanings.
    static Edns from_fields(std::uint16_t rrclass, std::uint32_t ttl);

    friend bool operator==(const Edns&, const Edns&) = default;
};

// The largest UDP response to send a client: 512 without EDNS, otherwise its
// advertised size clamped to 512-1232.
std::size_t udp_size_limit(const std::optional<Edns>& edns);

// Appends the response OPT record: root owner, payload 1232, version 0, no
// options, and the upper eight bits of `rcode` as the extended RCODE.
void encode_opt(ByteWriter& writer, Rcode rcode);

} // namespace microdns
