#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "microdns/dns_message.hpp"
#include "microdns/record_index.hpp"
#include "microdns/zone_set.hpp"

namespace microdns {

// Builds the response to a parsed packet (spec §4.2), or nullopt when the
// packet is dropped:
//
// - FORMERR echoes the ID, opcode, RD and the question if it was parsed.
// - A non-QUERY opcode or a QCLASS other than IN is REFUSED.
// - An EDNS version above 0 is BADVERS.
// - Otherwise the question is answered from the index and the zones (spec
//   §4.3, v2 spec §5); a negative answer inside a zone carries its SOA in the
//   authority section.
//
// Responses carry QR=1, AA=1, RA=0 and the query's RD, echo the question,
// and include an OPT record when the query had one.
std::optional<Response> respond(const RecordIndex::Reader& index, const ZoneSet& zones,
                                const ParsedQuery& query);

enum class Transport { udp, tcp };

// Where an answer came from (spec §7): the local records, or an upstream
// resolver (including a local CNAME chain completed upstream).
enum class QuerySource { local, forwarded };

// An encoded response plus what the query log needs to describe it (§4.5).
struct HandledPacket {
    std::vector<std::uint8_t> message;
    std::optional<Question> question; // as received, when it was parsed
    Rcode rcode = Rcode::noerror;
    std::size_t answers = 0;          // answer records actually sent (0 if truncated)
    QuerySource source = QuerySource::local;
};

// Like handle_packet, but also reports the question, RCODE and answer count.
std::optional<HandledPacket> handle_query(const RecordIndex& index, const ZoneSet& zones,
                                          std::span<const std::uint8_t> packet,
                                          Transport transport);

// Parses a packet, answers it and encodes the response within the size limit
// for the transport (spec §4.4): the client's UDP limit, or 65535 over TCP.
// Returns nullopt for a dropped packet. Takes the index's read lock for the
// duration of the answer.
std::optional<std::vector<std::uint8_t>> handle_packet(const RecordIndex& index, const ZoneSet& zones,
                                                       std::span<const std::uint8_t> packet,
                                                       Transport transport);

} // namespace microdns
