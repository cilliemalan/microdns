#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <variant>
#include <vector>

#include "microdns/dns_message.hpp"
#include "microdns/record_index.hpp"
#include "microdns/zone_set.hpp"

namespace microdns {

class Cache;
class FaultSet;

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

// Where an answer came from (spec §7, v3 spec §3.5, v4 spec §2.4): the local
// records, an upstream resolver, or a cached answer (each including a local
// CNAME chain completed that way), or a fault.
enum class QuerySource { local, forwarded, cached, fault };

// An encoded response plus what the query log needs to describe it (§4.5).
struct HandledPacket {
    std::vector<std::uint8_t> message;
    std::optional<Question> question; // as received, when it was parsed
    Rcode rcode = Rcode::noerror;
    std::size_t answers = 0;          // answer records actually sent (0 if truncated)
    QuerySource source = QuerySource::local;
    // A drop fault (v4 spec §2.2): `message` is empty and nothing is sent,
    // but the query is still logged.
    bool dropped = false;
};

// Like handle_packet, but also reports the question, RCODE and answer count.
std::optional<HandledPacket> handle_query(const RecordIndex& index, const ZoneSet& zones,
                                          std::span<const std::uint8_t> packet,
                                          Transport transport);

// A query the answer logic sends to an upstream (v2 spec §5, §6): the
// client's packet as received, or, after a local CNAME chain, a query for the
// chain's target with the client's type.
struct ForwardQuery {
    Query query;       // the client's query, parsed
    std::size_t limit; // the client's response size limit
    std::vector<std::uint8_t> message;  // what to send upstream (the client's ID)
    std::vector<ResourceRecord> chain;  // the local CNAME chain; empty for a plain forward
    // The question sent upstream, under which the reply is cached; absent
    // when there is no cache or the query bypasses it (v3 spec §3.2).
    std::optional<Question> cache_question{};
    // The cache's generation before the answer logic ran (v3 spec §3.6).
    std::uint64_t generation = 0;
};

// Whether a query may be answered from, and its reply stored in, the cache
// (v3 spec §3.2): not with DO or CD set, and not for type ANY.
bool may_use_cache(const Query& query);

// The packet is dropped (no response).
struct Dropped {};

using Handling = std::variant<Dropped, HandledPacket, ForwardQuery>;

// Like handle_query, but with forwarding in mind (v2 spec §5). With
// `forwarding` false the result is exactly handle_query's. With it true,
// every response carries RA=1, and a query that decide_question forwards is
// returned as a ForwardQuery instead of being answered, including a local
// CNAME chain whose target is forwarded.
//
// With a `cache` (v3 spec §3.2), a query to be forwarded that may use the
// cache is answered from a cached answer for the forwarded question when one
// exists (logged as `cached`): the cached_response for a plain forward, or
// the local chain followed by the cached records with the cached RCODE.
// Otherwise its ForwardQuery carries the cache_question and the generation
// read before the answer logic, for storing the reply. The cache's lock is
// never taken while the index's is held.
//
// With `faults` (v4 spec §2.2), a query that passes the REFUSED and BADVERS
// checks and matches a fault is handled by it before anything else: a
// SERVFAIL response, or a HandledPacket with `dropped` set and no message,
// both logged as `fault`.
Handling handle_or_forward(const RecordIndex& index, const ZoneSet& zones,
                           std::span<const std::uint8_t> packet, Transport transport,
                           bool forwarding, Cache* cache = nullptr,
                           const FaultSet* faults = nullptr);

// The client's response to a forwarded query (v2 spec §6), logged as
// `forwarded`. With an upstream `reply` (already carrying the client's ID) it
// is relayed as received, except that RA is set; when it exceeds `limit` the
// client gets the reply's header with TC set and only the question, so it
// retries over TCP. Without a reply (every upstream failed, or too many
// queries in flight) the response is SERVFAIL with RA=1, AA=0 and the question
// echoed.
//
// With a local CNAME `chain` (v2 spec §5) the response is built here instead:
// the client's question, the chain followed by the reply's answer records,
// the reply's RCODE, AA=0 and RA=1, truncated to `limit` as a local answer
// would be. Without a usable reply it is SERVFAIL with the chain.
HandledPacket forwarded_response(const Query& query, std::size_t limit,
                                 std::optional<std::span<const std::uint8_t>> reply,
                                 const std::vector<ResourceRecord>& chain = {});

// Parses a packet, answers it and encodes the response within the size limit
// for the transport (spec §4.4): the client's UDP limit, or 65535 over TCP.
// Returns nullopt for a dropped packet. Takes the index's read lock for the
// duration of the answer.
std::optional<std::vector<std::uint8_t>> handle_packet(const RecordIndex& index, const ZoneSet& zones,
                                                       std::span<const std::uint8_t> packet,
                                                       Transport transport);

} // namespace microdns
