#include "microdns/record_type.hpp"

#include <array>
#include <format>
#include <utility>

namespace microdns {

namespace {

constexpr std::array<std::pair<RecordType, std::string_view>, 8> all_types{{
    {RecordType::A, "A"},
    {RecordType::AAAA, "AAAA"},
    {RecordType::CNAME, "CNAME"},
    {RecordType::TXT, "TXT"},
    {RecordType::MX, "MX"},
    {RecordType::SRV, "SRV"},
    {RecordType::PTR, "PTR"},
    {RecordType::TLSA, "TLSA"},
}};

bool equals_ignoring_case(std::string_view text, std::string_view upper) {
    if (text.size() != upper.size()) {
        return false;
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
        if (c != upper[i]) {
            return false;
        }
    }
    return true;
}

} // namespace

std::expected<RecordType, std::string> parse_record_type(std::string_view text) {
    for (const auto& [type, name] : all_types) {
        if (equals_ignoring_case(text, name)) {
            return type;
        }
    }
    std::string shown;
    for (unsigned char c : text) {
        shown += (c >= 0x20 && c < 0x7f) ? std::string(1, static_cast<char>(c))
                                         : std::format("\\x{:02x}", c);
    }
    return std::unexpected(std::format(
        "unsupported record type '{}'; expected one of A, AAAA, CNAME, TXT, MX, SRV, PTR, TLSA", shown));
}

std::string_view to_string(RecordType type) {
    for (const auto& [t, name] : all_types) {
        if (t == type) {
            return name;
        }
    }
    std::unreachable();
}

std::optional<RecordType> record_type_from_code(std::uint16_t code) {
    for (const auto& [type, name] : all_types) {
        if (type_code(type) == code) {
            return type;
        }
    }
    return std::nullopt;
}

} // namespace microdns
