#pragma once

#include <cstdint>
#include <expected>
#include <string>

#include "microdns/wire_bytes.hpp"
#include "microdns/wire_name.hpp"

namespace microdns {

// DNS class IN (RFC 1035 §3.2.4).
inline constexpr std::uint16_t class_in = 1;
// QTYPE ANY (RFC 1035 §3.2.3).
inline constexpr std::uint16_t qtype_any = 255;

// One entry of the question section (RFC 1035 §4.1.2). Type and class are
// raw numbers so unknown values survive decoding and are echoed unchanged.
struct Question {
    WireName name;
    std::uint16_t type = 0;
    std::uint16_t qclass = class_in;

    friend bool operator==(const Question&, const Question&) = default;
};

// Decodes a question at the reader's position; an error message if the name
// is malformed or the section is truncated.
std::expected<Question, std::string> decode_question(ByteReader& reader);

// Appends a question, compressing its name through `compressor`.
void encode_question(ByteWriter& writer, NameCompressor& compressor, const Question& question);

} // namespace microdns
