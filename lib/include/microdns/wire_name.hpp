#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <unordered_map>
#include <vector>

#include "microdns/domain_name.hpp"
#include "microdns/wire_bytes.hpp"

namespace microdns {

// A DNS name as it appears on the wire (RFC 1035 §3.1): a sequence of labels
// of 1-63 arbitrary bytes. Unlike DomainName it can hold the root (no labels),
// any byte value and any letter case, so a query name can be echoed back
// exactly as the client sent it.
struct WireName {
    static constexpr std::size_t max_label_length = 63;
    // Wire length including every length byte and the terminating zero.
    static constexpr std::size_t max_wire_length = 255;

    std::vector<std::string> labels; // leftmost first; empty for the root

    static WireName from(const DomainName& name);

    bool is_root() const { return labels.empty(); }

    // Uncompressed wire length (length bytes, label bytes and the final zero).
    std::size_t wire_length() const;

    // Dotted text without a trailing dot ("." for the root). Bytes outside
    // printable ASCII, '.' and '\' are escaped as \DDD (RFC 1035 §5.1).
    std::string to_text() const;

    // Converts to a DomainName (lowercasing), or an error if the name is the
    // root or not a valid API name.
    std::expected<DomainName, std::string> to_domain_name() const;

    friend bool operator==(const WireName&, const WireName&) = default;
};

// Decodes a possibly compressed name at the reader's position. Compression
// pointers must point strictly backwards (which also rules out loops), and
// the expanded name must respect the label and total length limits. On
// success the reader is left just past the name (after the first pointer if
// one was followed); on failure its position is unspecified.
std::expected<WireName, std::string> decode_name(ByteReader& reader);

// Writes a name without compression.
void encode_uncompressed(ByteWriter& writer, const WireName& name);

// Writes names into a message, compressing each against suffixes written
// earlier through the same compressor (RFC 1035 §4.1.4). Suffixes are matched
// case-insensitively. One compressor belongs to one message.
class NameCompressor {
public:
    void encode(ByteWriter& writer, const WireName& name);
    void encode(ByteWriter& writer, const DomainName& name) { encode(writer, WireName::from(name)); }

private:
    // Lowercased uncompressed wire form of a suffix -> its message offset.
    std::unordered_map<std::string, std::uint16_t> offsets_;
};

} // namespace microdns
