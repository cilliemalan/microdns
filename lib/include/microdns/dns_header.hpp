#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

#include "microdns/wire_bytes.hpp"

namespace microdns {

// DNS opcodes (RFC 1035 §4.1.1, RFC 6895). Other 4-bit values are kept as
// raw numbers through the enum's underlying type.
enum class Opcode : std::uint8_t {
    query = 0,
    iquery = 1,
    status = 2,
    notify = 4,
    update = 5,
};

// Response codes. The values above 15 are extended RCODEs whose upper eight
// bits travel in the OPT record (RFC 6891 §6.1.3); the header holds the low
// four bits only.
enum class Rcode : std::uint16_t {
    noerror = 0,
    formerr = 1,
    servfail = 2,
    nxdomain = 3,
    notimp = 4,
    refused = 5,
    badvers = 16,
};

// The fixed 12-byte DNS message header (RFC 1035 §4.1.1).
struct Header {
    static constexpr std::size_t size = 12;

    std::uint16_t id = 0;
    bool qr = false;
    Opcode opcode = Opcode::query;
    bool aa = false;
    bool tc = false;
    bool rd = false;
    bool ra = false;
    bool z = false;
    bool ad = false;
    bool cd = false;
    std::uint8_t rcode = 0; // low four bits of the RCODE
    std::uint16_t qdcount = 0;
    std::uint16_t ancount = 0;
    std::uint16_t nscount = 0;
    std::uint16_t arcount = 0;

    friend bool operator==(const Header&, const Header&) = default;
};

// Reads a header; nullopt if fewer than 12 bytes remain.
std::optional<Header> decode_header(ByteReader& reader);

// Appends the 12-byte header. Only the low four bits of `opcode` and `rcode`
// are written.
void encode_header(ByteWriter& writer, const Header& header);

} // namespace microdns
