#pragma once

#include <cstdint>
#include <variant>
#include <vector>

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

// A record relayed from an upstream resolver (v2 spec §5): any type and
// class, with RDATA kept as bytes. Names in the RDATA of the RFC 1035 types
// that may be compressed are stored expanded, so the bytes stand alone.
struct OpaqueData {
    std::uint16_t type = 0;
    std::uint16_t rrclass = 0;
    std::vector<std::uint8_t> rdata;

    friend bool operator==(const OpaqueData&, const OpaqueData&) = default;
};

// The data of a record in a response: a stored type, a synthesized SOA, or a
// record relayed from an upstream.
using ResponseData = std::variant<RecordData, SoaData, OpaqueData>;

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
// - TLSA: usage, selector and matching type as one byte each, then the
//   association data (RFC 6698 §2.1).
// - TXT: the text split into character strings of at most 255 bytes each; an
//   empty text becomes one empty character string.
void encode_rdata(ByteWriter& writer, NameCompressor& compressor, const RecordData& data);

// Appends the RDATA of a synthesized SOA: MNAME and RNAME (compressed, as
// RFC 3597 §4 permits for SOA), then the five 32-bit counters.
void encode_rdata(ByteWriter& writer, NameCompressor& compressor, const SoaData& data);

// Appends relayed RDATA as stored.
void encode_rdata(ByteWriter& writer, NameCompressor& compressor, const OpaqueData& data);

// Appends a whole resource record (RFC 1035 §4.1.3): `name` (compressed),
// type, class (IN, or the relayed record's own), TTL, RDLENGTH and RDATA.
void encode_resource_record(ByteWriter& writer, NameCompressor& compressor, const WireName& name,
                            std::uint32_t ttl, const ResponseData& data);

} // namespace microdns
