#pragma once

#include <cstdint>
#include <variant>

#include "microdns/record.hpp"
#include "microdns/wire_bytes.hpp"
#include "microdns/wire_name.hpp"

namespace microdns {

// Longest character-string in TXT RDATA (RFC 1035 §3.3).
inline constexpr std::size_t max_character_string = 255;

// Data of a synthesized SOA record (v2 spec §4.4). Never stored, so it is not
// part of RecordData.
struct SoaData {
    WireName mname;
    WireName rname;
    std::uint32_t serial = 0;
    std::uint32_t refresh = 0;
    std::uint32_t retry = 0;
    std::uint32_t expire = 0;
    std::uint32_t minimum = 0;

    friend bool operator==(const SoaData&, const SoaData&) = default;
};

// The data of a record in a response: a stored type or a synthesized SOA.
using ResponseData = std::variant<RecordData, SoaData>;

// The SOA type code (RFC 1035).
inline constexpr std::uint16_t type_soa = 6;

// Appends the RDATA of a record (without the RDLENGTH prefix):
// - A: the 4 address bytes; AAAA: the 16 address bytes.
// - CNAME: the target name; MX: preference, then the exchange (the root for
//   the null MX). Both names are compressed through `compressor`, which
//   RFC 3597 §4 permits for these well-known types.
// - PTR: the target name, compressed likewise.
// - SRV: priority, weight, port, then the target (the root for "."), never
//   compressed (RFC 2782).
// - TXT: the text split into character strings of at most 255 bytes each; an
//   empty text becomes one empty character string.
void encode_rdata(ByteWriter& writer, NameCompressor& compressor, const RecordData& data);

// Appends the RDATA of a synthesized SOA: MNAME and RNAME (compressed, as
// RFC 3597 §4 permits for SOA), then the five 32-bit counters.
void encode_rdata(ByteWriter& writer, NameCompressor& compressor, const SoaData& data);

// Appends a whole resource record (RFC 1035 §4.1.3) in class IN: `name`
// (compressed), type, class, TTL, RDLENGTH and RDATA.
void encode_resource_record(ByteWriter& writer, NameCompressor& compressor, const WireName& name,
                            std::uint32_t ttl, const ResponseData& data);

} // namespace microdns
