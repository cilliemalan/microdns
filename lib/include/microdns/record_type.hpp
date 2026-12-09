#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace microdns {

// The record types microdns stores (spec §1). The enumerator values are the
// DNS numeric type codes (RFC 1035, RFC 3596, RFC 2782, RFC 6698).
enum class RecordType : std::uint16_t {
    A = 1,
    CNAME = 5,
    PTR = 12,
    MX = 15,
    TXT = 16,
    AAAA = 28,
    SRV = 33,
    TLSA = 52,
};

// Parses a type name case-insensitively ("aaaa" -> AAAA). On failure returns
// a human-readable message.
std::expected<RecordType, std::string> parse_record_type(std::string_view text);

// The uppercase type name, e.g. "AAAA".
std::string_view to_string(RecordType type);

// The DNS numeric type code, e.g. 28 for AAAA.
constexpr std::uint16_t type_code(RecordType type) { return static_cast<std::uint16_t>(type); }

// The stored type for a DNS numeric type code, or nullopt for any other code.
std::optional<RecordType> record_type_from_code(std::uint16_t code);

} // namespace microdns
