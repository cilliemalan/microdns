#pragma once

#include <cstdint>

#include "microdns/record.hpp"
#include "microdns/wire_bytes.hpp"
#include "microdns/wire_name.hpp"

namespace microdns {

// Longest character-string in TXT RDATA (RFC 1035 §3.3).
inline constexpr std::size_t max_character_string = 255;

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

// Appends a whole resource record (RFC 1035 §4.1.3) in class IN: `name`
// (compressed), type, class, TTL, RDLENGTH and RDATA.
void encode_resource_record(ByteWriter& writer, NameCompressor& compressor, const WireName& name,
                            std::uint32_t ttl, const RecordData& data);

} // namespace microdns
