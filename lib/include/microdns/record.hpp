#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "microdns/domain_name.hpp"
#include "microdns/record_type.hpp"

namespace microdns {

// Data of an A record: an IPv4 address, parsed from dotted-quad text.
class Ipv4Address {
public:
    static std::expected<Ipv4Address, std::string> parse(std::string_view text);

    explicit Ipv4Address(std::array<std::uint8_t, 4> bytes) : bytes_(bytes) {}

    // Network byte order.
    const std::array<std::uint8_t, 4>& bytes() const { return bytes_; }

    // Dotted-quad text, e.g. "192.0.2.1".
    std::string str() const;

    friend bool operator==(const Ipv4Address&, const Ipv4Address&) = default;

private:
    std::array<std::uint8_t, 4> bytes_;
};

// Data of an AAAA record: an IPv6 address, parsed from any text form and
// formatted canonically (RFC 5952).
class Ipv6Address {
public:
    static std::expected<Ipv6Address, std::string> parse(std::string_view text);

    explicit Ipv6Address(std::array<std::uint8_t, 16> bytes) : bytes_(bytes) {}

    // Network byte order.
    const std::array<std::uint8_t, 16>& bytes() const { return bytes_; }

    // Canonical text, e.g. "2001:db8::1".
    std::string str() const;

    friend bool operator==(const Ipv6Address&, const Ipv6Address&) = default;

private:
    std::array<std::uint8_t, 16> bytes_;
};

// Data of a CNAME record: a non-wildcard target name.
struct CnameData {
    DomainName target;

    friend bool operator==(const CnameData&, const CnameData&) = default;
};

// Data of an MX record: preference and exchange (possibly the null MX ".").
struct MxData {
    std::uint16_t preference;
    MxExchange exchange;

    friend bool operator==(const MxData&, const MxData&) = default;
};

// Data of an SRV record (RFC 2782): priority, weight, port and target
// (possibly "." for "service not available").
struct SrvData {
    std::uint16_t priority;
    std::uint16_t weight;
    std::uint16_t port;
    SrvTarget target;

    friend bool operator==(const SrvData&, const SrvData&) = default;
};

// Data of a PTR record: a non-wildcard target name.
struct PtrData {
    DomainName target;

    friend bool operator==(const PtrData&, const PtrData&) = default;
};

// The certificate association data of a TLSA record: 1-4096 bytes, given
// and shown as hex (v4 spec §3.1).
class TlsaAssociation {
public:
    static constexpr std::size_t max_length = 4096;

    // Parses an even number of hex digits in either case.
    static std::expected<TlsaAssociation, std::string> parse_hex(std::string_view text);

    // Takes raw bytes, e.g. from RDATA; fails when empty or too long.
    static std::expected<TlsaAssociation, std::string> from_bytes(std::span<const std::uint8_t> bytes);

    const std::vector<std::uint8_t>& bytes() const { return bytes_; }

    // Lowercase hex.
    std::string hex() const;

    friend bool operator==(const TlsaAssociation&, const TlsaAssociation&) = default;

private:
    explicit TlsaAssociation(std::vector<std::uint8_t> bytes) : bytes_(std::move(bytes)) {}

    std::vector<std::uint8_t> bytes_;
};

// Data of a TLSA record (RFC 6698): certificate usage, selector, matching
// type and the certificate association data.
struct TlsaData {
    std::uint8_t usage;
    std::uint8_t selector;
    std::uint8_t matching_type;
    TlsaAssociation data;

    friend bool operator==(const TlsaData&, const TlsaData&) = default;
};

// Data of a TXT record: UTF-8 text of at most 4096 bytes, held joined. The
// wire encoding splits it into 255-byte character strings.
class TxtData {
public:
    static constexpr std::size_t max_length = 4096;

    static std::expected<TxtData, std::string> parse(std::string_view text);

    const std::string& text() const { return text_; }

    friend bool operator==(const TxtData&, const TxtData&) = default;

private:
    explicit TxtData(std::string text) : text_(std::move(text)) {}

    std::string text_;
};

// The type-specific data of a record; the alternative determines the type.
using RecordData =
    std::variant<Ipv4Address, Ipv6Address, CnameData, MxData, TxtData, SrvData, PtrData, TlsaData>;

RecordType record_type_of(const RecordData& data);

// A record's TTL in seconds: 0-2147483647.
inline constexpr std::int64_t max_ttl = 2147483647;
std::expected<std::uint32_t, std::string> parse_ttl(std::int64_t value);

// The optional owner label of a record: 1-255 characters (UTF-8 code points).
class Owner {
public:
    static constexpr std::size_t max_length = 255;

    static std::expected<Owner, std::string> parse(std::string_view text);

    const std::string& str() const { return text_; }

    friend bool operator==(const Owner&, const Owner&) = default;
    friend std::strong_ordering operator<=>(const Owner&, const Owner&) = default;

private:
    explicit Owner(std::string text) : text_(std::move(text)) {}

    std::string text_;
};

// A stored record (spec §3.1). The id is assigned by the store and is empty
// until then.
struct Record {
    std::string id;
    DomainName name;
    std::uint32_t ttl = 0;
    std::optional<Owner> owner;
    RecordData data;

    RecordType type() const { return record_type_of(data); }
};

// True when the records are duplicates (spec §3.2): equal owner, name, type
// and type-specific data. TTL and id are ignored.
bool is_duplicate(const Record& a, const Record& b);

} // namespace microdns
