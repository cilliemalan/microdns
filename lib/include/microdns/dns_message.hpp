#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

#include "microdns/dns_header.hpp"
#include "microdns/dns_opt.hpp"
#include "microdns/dns_question.hpp"
#include "microdns/dns_record.hpp"
#include "microdns/record.hpp"
#include "microdns/wire_name.hpp"

namespace microdns {

// A well-formed query: exactly one question and at most one OPT record.
struct Query {
    Header header;
    Question question;
    std::optional<Edns> edns; // present when the query carried an OPT record

    friend bool operator==(const Query&, const Query&) = default;
};

// The packet gets no response: shorter than a header, or QR set (§4.2).
struct DropPacket {
    friend bool operator==(const DropPacket&, const DropPacket&) = default;
};

// The packet gets a FORMERR response (§4.2): a malformed section, QDCOUNT
// other than 1, or more than one OPT record.
struct FormatError {
    Header header;                    // as received, for the ID, opcode and RD
    std::optional<Question> question; // echoed when it was parsed
    std::string reason;

    friend bool operator==(const FormatError&, const FormatError&) = default;
};

using ParsedQuery = std::variant<Query, DropPacket, FormatError>;

// Parses a query packet. Every section is walked so malformed records are
// caught; records in the answer, authority and additional sections other
// than the OPT are skipped. Bytes after the last section are ignored.
ParsedQuery parse_query(std::span<const std::uint8_t> packet);

// One answer or authority record. The owner is a WireName so answers can be
// named exactly as the query spelled them.
struct ResourceRecord {
    WireName name;
    std::uint32_t ttl = 0;
    ResponseData data;

    friend bool operator==(const ResourceRecord&, const ResourceRecord&) = default;
};

// A response before encoding. QR is always set.
struct Response {
    std::uint16_t id = 0;
    Opcode opcode = Opcode::query;
    bool aa = true;
    bool rd = false;
    bool ra = false; // set when an upstream is configured (v2 spec §5)
    Rcode rcode = Rcode::noerror;
    std::optional<Question> question;
    std::vector<ResourceRecord> answers;
    std::vector<ResourceRecord> authority;
    bool edns = false; // append an OPT record; forced on for extended RCODEs
};

// Largest DNS message over TCP (the 2-byte length prefix).
inline constexpr std::size_t max_message_size = 65535;

// Encodes a response with name compression. If it would exceed `size_limit`
// bytes it is re-encoded with TC set, the question kept and the answer and
// authority sections emptied (§4.4). The low four RCODE bits go in the header and the
// rest in the OPT record.
std::vector<std::uint8_t> encode_response(const Response& response,
                                          std::size_t size_limit = max_message_size);

// Encodes a query with one question, the given ID and RD, and (when `edns`)
// an OPT record advertising microdns's own UDP payload size.
std::vector<std::uint8_t> encode_query(std::uint16_t id, const Question& question, bool rd, bool edns);

// The answer section of a reply from an upstream resolver.
struct UpstreamAnswer {
    Header header;
    std::vector<ResourceRecord> records; // OpaqueData, in the reply's order
};

// Decodes the header and answer records of a reply. Owner names keep their
// spelling; names in the RDATA of the RFC 1035 types that may be compressed
// (NS, MD, MF, CNAME, SOA, MB, MG, MR, PTR, MINFO, MX; RFC 3597 §4) are
// expanded so each record stands alone. Other RDATA is copied as is. An error
// for a truncated or malformed header, question or answer record.
std::expected<UpstreamAnswer, std::string> decode_answers(std::span<const std::uint8_t> reply);

// A whole reply from an upstream resolver, as the cache keeps it (v3 spec
// §3.1): records decoded like decode_answers does.
struct UpstreamReply {
    Header header;
    Rcode rcode = Rcode::noerror; // the header's four bits plus an OPT's extended RCODE
    std::vector<ResourceRecord> answers;
    std::vector<ResourceRecord> authority;
    std::size_t sections_size = 0; // wire bytes of the answer and authority sections
};

// Decodes every section of a reply. The additional section is only checked
// for an OPT record's extended RCODE. An error for a truncated or malformed
// message, or more than one OPT record.
std::expected<UpstreamReply, std::string> decode_reply(std::span<const std::uint8_t> reply);

} // namespace microdns
