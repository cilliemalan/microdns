#include "microdns/record.hpp"

#include <arpa/inet.h>

#include <format>

namespace microdns {

namespace {

std::string printable(std::string_view text) {
    std::string out;
    for (unsigned char c : text) {
        if (c >= 0x20 && c < 0x7f) {
            out += static_cast<char>(c);
        } else {
            out += std::format("\\x{:02x}", c);
        }
    }
    return out;
}

// Validates UTF-8 per RFC 3629 (no overlongs, surrogates or values above
// U+10FFFF). Returns the number of code points, or nullopt if invalid.
std::optional<std::size_t> utf8_length(std::string_view text) {
    std::size_t count = 0;
    std::size_t i = 0;
    while (i < text.size()) {
        auto byte = static_cast<unsigned char>(text[i]);
        std::size_t extra = 0;
        std::uint32_t cp = 0;
        std::uint32_t min = 0;
        if (byte < 0x80) {
            cp = byte;
        } else if ((byte & 0xe0) == 0xc0) {
            extra = 1;
            cp = byte & 0x1f;
            min = 0x80;
        } else if ((byte & 0xf0) == 0xe0) {
            extra = 2;
            cp = byte & 0x0f;
            min = 0x800;
        } else if ((byte & 0xf8) == 0xf0) {
            extra = 3;
            cp = byte & 0x07;
            min = 0x10000;
        } else {
            return std::nullopt;
        }
        if (i + extra >= text.size() && extra > 0) {
            return std::nullopt;
        }
        for (std::size_t k = 1; k <= extra; ++k) {
            auto next = static_cast<unsigned char>(text[i + k]);
            if ((next & 0xc0) != 0x80) {
                return std::nullopt;
            }
            cp = (cp << 6) | (next & 0x3f);
        }
        if (cp < min || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) {
            return std::nullopt;
        }
        i += extra + 1;
        ++count;
    }
    return count;
}

} // namespace

std::expected<Ipv4Address, std::string> Ipv4Address::parse(std::string_view text) {
    std::array<std::uint8_t, 4> bytes{};
    std::string buffer(text);
    if (buffer.find('\0') != std::string::npos || inet_pton(AF_INET, buffer.c_str(), bytes.data()) != 1) {
        return std::unexpected(
            std::format("'{}' is not a valid IPv4 address in dotted-quad form", printable(text)));
    }
    return Ipv4Address(bytes);
}

std::string Ipv4Address::str() const {
    return std::format("{}.{}.{}.{}", bytes_[0], bytes_[1], bytes_[2], bytes_[3]);
}

std::expected<Ipv6Address, std::string> Ipv6Address::parse(std::string_view text) {
    std::array<std::uint8_t, 16> bytes{};
    std::string buffer(text);
    if (buffer.find('\0') != std::string::npos || inet_pton(AF_INET6, buffer.c_str(), bytes.data()) != 1) {
        return std::unexpected(std::format("'{}' is not a valid IPv6 address", printable(text)));
    }
    return Ipv6Address(bytes);
}

std::string Ipv6Address::str() const {
    char buffer[INET6_ADDRSTRLEN];
    inet_ntop(AF_INET6, bytes_.data(), buffer, sizeof buffer);
    return buffer;
}

std::expected<TxtData, std::string> TxtData::parse(std::string_view text) {
    if (text.size() > max_length) {
        return std::unexpected(std::format("TXT text is {} bytes long; the maximum is {}",
                                           text.size(), max_length));
    }
    if (!utf8_length(text)) {
        return std::unexpected("TXT text is not valid UTF-8");
    }
    return TxtData(std::string(text));
}

RecordType record_type_of(const RecordData& data) {
    struct Visitor {
        RecordType operator()(const Ipv4Address&) const { return RecordType::A; }
        RecordType operator()(const Ipv6Address&) const { return RecordType::AAAA; }
        RecordType operator()(const CnameData&) const { return RecordType::CNAME; }
        RecordType operator()(const MxData&) const { return RecordType::MX; }
        RecordType operator()(const TxtData&) const { return RecordType::TXT; }
        RecordType operator()(const SrvData&) const { return RecordType::SRV; }
        RecordType operator()(const PtrData&) const { return RecordType::PTR; }
    };
    return std::visit(Visitor{}, data);
}

std::expected<std::uint32_t, std::string> parse_ttl(std::int64_t value) {
    if (value < 0 || value > max_ttl) {
        return std::unexpected(
            std::format("ttl {} is out of range; it must be between 0 and {}", value, max_ttl));
    }
    return static_cast<std::uint32_t>(value);
}

std::expected<Owner, std::string> Owner::parse(std::string_view text) {
    auto length = utf8_length(text);
    if (!length) {
        return std::unexpected("owner is not valid UTF-8");
    }
    if (*length == 0) {
        return std::unexpected("owner must not be empty");
    }
    if (*length > max_length) {
        return std::unexpected(std::format("owner is {} characters long; the maximum is {}",
                                           *length, max_length));
    }
    return Owner(std::string(text));
}

bool is_duplicate(const Record& a, const Record& b) {
    return a.owner == b.owner && a.name == b.name && a.data == b.data;
}

} // namespace microdns
