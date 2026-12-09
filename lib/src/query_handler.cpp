#include "microdns/query_handler.hpp"

#include <iterator>
#include <type_traits>
#include <variant>

#include "microdns/answer.hpp"
#include "microdns/cache.hpp"
#include "microdns/dns_question.hpp"
#include "microdns/fault_set.hpp"

namespace microdns {

namespace {

Response response_to(const Header& header, std::optional<Question> question, Rcode rcode) {
    Response response;
    response.id = header.id;
    response.opcode = header.opcode;
    response.rd = header.rd;
    response.rcode = rcode;
    response.question = std::move(question);
    return response;
}

// The query goes to an upstream instead of being answered here: as received
// (no `target`), or as a query for the target of a local CNAME `chain`.
struct Forward {
    std::vector<ResourceRecord> chain;
    std::optional<WireName> target;
};

std::variant<Response, Forward> respond_to_query(const RecordIndex::Reader& index, const ZoneSet& zones,
                                                 const Query& query, bool forwarding) {
    Response response = response_to(query.header, query.question, Rcode::noerror);
    response.edns = query.edns.has_value();
    if (query.header.opcode != Opcode::query || query.question.qclass != class_in) {
        response.rcode = Rcode::refused;
        return response;
    }
    if (query.edns && query.edns->version > 0) {
        response.rcode = Rcode::badvers;
        return response;
    }
    Decision decision = decide_question(index, zones, query.question.name, query.question.type, forwarding);
    switch (decision.kind) {
    case Decision::Kind::forward:
        return Forward{};
    case Decision::Kind::forward_target:
        return Forward{std::move(decision.answer.records), std::move(decision.target)};
    case Decision::Kind::local:
        break;
    }
    response.rcode = decision.answer.rcode;
    response.answers = std::move(decision.answer.records);
    response.authority = std::move(decision.answer.authority);
    return response;
}

// respond(), plus the forwarding decision.
std::variant<Dropped, Response, Forward> respond_or_forward(const RecordIndex::Reader& index,
                                                            const ZoneSet& zones, const ParsedQuery& query,
                                                            bool forwarding) {
    auto result = std::visit(
        [&](const auto& parsed) -> std::variant<Dropped, Response, Forward> {
            using T = std::decay_t<decltype(parsed)>;
            if constexpr (std::is_same_v<T, DropPacket>) {
                return Dropped{};
            } else if constexpr (std::is_same_v<T, FormatError>) {
                return response_to(parsed.header, parsed.question, Rcode::formerr);
            } else {
                auto answered = respond_to_query(index, zones, parsed, forwarding);
                if (auto* forward = std::get_if<Forward>(&answered)) {
                    return std::move(*forward);
                }
                return std::get<Response>(std::move(answered));
            }
        },
        query);
    if (auto* response = std::get_if<Response>(&result)) {
        // AA only on local answers that are NOERROR or NXDOMAIN (spec §2).
        response->aa = response->rcode == Rcode::noerror || response->rcode == Rcode::nxdomain;
        response->ra = forwarding;
    }
    return result;
}

std::size_t limit_for(const ParsedQuery& parsed, Transport transport) {
    if (transport == Transport::tcp) {
        return max_message_size;
    }
    const auto* query = std::get_if<Query>(&parsed);
    return udp_size_limit(query ? query->edns : std::nullopt);
}

std::size_t answer_count(const std::vector<std::uint8_t>& message) {
    return (std::size_t{message[6]} << 8) | message[7];
}

// A local CNAME chain completed by an upstream reply (v2 spec §5).
HandledPacket completed_chain(const Query& query, std::size_t limit,
                              std::optional<std::span<const std::uint8_t>> reply,
                              const std::vector<ResourceRecord>& chain) {
    Response response = response_to(query.header, query.question, Rcode::servfail);
    response.aa = false;
    response.ra = true;
    response.edns = query.edns.has_value();
    response.answers = chain;
    if (reply) {
        if (auto upstream = decode_answers(*reply)) {
            response.rcode = static_cast<Rcode>(upstream->header.rcode);
            response.answers.insert(response.answers.end(), std::make_move_iterator(upstream->records.begin()),
                                    std::make_move_iterator(upstream->records.end()));
        }
    }
    HandledPacket handled;
    handled.message = encode_response(response, limit);
    handled.question = query.question;
    handled.rcode = response.rcode;
    handled.answers = answer_count(handled.message);
    handled.source = QuerySource::forwarded;
    return handled;
}

// The response to `query` from a cached answer to the forwarded question,
// after the local CNAME `chain` when there is one (v3 spec §3.2).
HandledPacket served_from_cache(const Query& query, std::size_t limit, const CacheHit& hit,
                                const std::vector<ResourceRecord>& chain) {
    Response response = cached_response(query, hit);
    if (!chain.empty()) {
        response.answers.insert(response.answers.begin(), chain.begin(), chain.end());
    }
    HandledPacket handled;
    handled.message = encode_response(response, limit);
    handled.question = query.question;
    handled.rcode = response.rcode;
    handled.answers = answer_count(handled.message);
    handled.source = QuerySource::cached;
    return handled;
}

// The fault matching a query that reaches the answer logic (v4 spec §2.2),
// if any.
std::optional<FaultAction> matching_fault(const FaultSet& faults, const ParsedQuery& parsed) {
    const auto* query = std::get_if<Query>(&parsed);
    if (query == nullptr || query->header.opcode != Opcode::query || query->question.qclass != class_in ||
        (query->edns && query->edns->version > 0)) {
        return std::nullopt;
    }
    return faults.match(query->question.name, query->question.type);
}

// The handling of a query that matched a fault (v4 spec §2.2).
HandledPacket faulted(const Query& query, std::size_t limit, FaultAction action, bool forwarding) {
    HandledPacket handled;
    handled.question = query.question;
    handled.rcode = Rcode::servfail;
    handled.source = QuerySource::fault;
    if (action == FaultAction::drop) {
        handled.dropped = true;
        return handled;
    }
    Response response = response_to(query.header, query.question, Rcode::servfail);
    response.aa = false;
    response.ra = forwarding;
    response.edns = query.edns.has_value();
    handled.message = encode_response(response, limit);
    return handled;
}

} // namespace

bool may_use_cache(const Query& query) {
    return !query.header.cd && !(query.edns && query.edns->dnssec_ok) && query.question.type != qtype_any;
}

std::optional<Response> respond(const RecordIndex::Reader& index, const ZoneSet& zones,
                                const ParsedQuery& query) {
    auto result = respond_or_forward(index, zones, query, false);
    if (auto* response = std::get_if<Response>(&result)) {
        return std::move(*response);
    }
    return std::nullopt;
}

Handling handle_or_forward(const RecordIndex& index, const ZoneSet& zones,
                           std::span<const std::uint8_t> packet, Transport transport,
                           bool forwarding, Cache* cache, const FaultSet* faults) {
    // Read before the answer logic, so a change during it or during the
    // forward keeps the reply out of the cache (v3 spec §3.6).
    const std::uint64_t generation = cache != nullptr ? cache->generation() : 0;
    const ParsedQuery parsed = parse_query(packet);
    const std::size_t limit = limit_for(parsed, transport);
    if (faults != nullptr) {
        if (auto action = matching_fault(*faults, parsed)) {
            return faulted(std::get<Query>(parsed), limit, *action, forwarding);
        }
    }
    std::variant<Dropped, Response, Forward> result;
    {
        const auto reader = index.read();
        result = respond_or_forward(reader, zones, parsed, forwarding);
    }
    if (std::holds_alternative<Dropped>(result)) {
        return Dropped{};
    }
    if (auto* forward = std::get_if<Forward>(&result)) {
        const Query& query = std::get<Query>(parsed);
        const Question asked = forward->target
                                   ? Question{std::move(*forward->target), query.question.type, query.question.qclass}
                                   : query.question;
        if (cache != nullptr && may_use_cache(query)) {
            if (auto hit = cache->lookup(asked)) {
                return served_from_cache(query, limit, *hit, forward->chain);
            }
        }
        ForwardQuery forwarded{query, limit, {}, std::move(forward->chain)};
        if (forward->target) {
            forwarded.message = encode_query(query.header.id, asked, query.header.rd, query.edns.has_value());
        } else {
            forwarded.message.assign(packet.begin(), packet.end());
        }
        if (cache != nullptr && may_use_cache(query)) {
            forwarded.cache_question = asked;
            forwarded.generation = generation;
        }
        return forwarded;
    }
    Response& response = std::get<Response>(result);
    HandledPacket handled;
    handled.message = encode_response(response, limit);
    handled.question = std::move(response.question);
    handled.rcode = response.rcode;
    // ANCOUNT of what was encoded: zero when the response was truncated.
    handled.answers = answer_count(handled.message);
    return handled;
}

std::optional<HandledPacket> handle_query(const RecordIndex& index, const ZoneSet& zones,
                                          std::span<const std::uint8_t> packet,
                                          Transport transport) {
    auto handling = handle_or_forward(index, zones, packet, transport, false);
    if (auto* handled = std::get_if<HandledPacket>(&handling)) {
        return std::move(*handled);
    }
    return std::nullopt;
}

std::optional<std::vector<std::uint8_t>> handle_packet(const RecordIndex& index, const ZoneSet& zones,
                                                       std::span<const std::uint8_t> packet,
                                                       Transport transport) {
    auto handled = handle_query(index, zones, packet, transport);
    if (!handled) {
        return std::nullopt;
    }
    return std::move(handled->message);
}

HandledPacket forwarded_response(const Query& query, std::size_t limit,
                                 std::optional<std::span<const std::uint8_t>> reply,
                                 const std::vector<ResourceRecord>& chain) {
    if (!chain.empty()) {
        return completed_chain(query, limit, reply, chain);
    }
    HandledPacket handled;
    handled.question = query.question;
    handled.source = QuerySource::forwarded;
    ByteReader reader(reply ? *reply : std::span<const std::uint8_t>{});
    const auto header = reply ? decode_header(reader) : std::nullopt;
    if (!header) {
        Response response = response_to(query.header, query.question, Rcode::servfail);
        response.aa = false;
        response.ra = true;
        response.edns = query.edns.has_value();
        handled.message = encode_response(response, limit);
        handled.rcode = Rcode::servfail;
        return handled;
    }
    handled.rcode = static_cast<Rcode>(header->rcode);
    if (reply->size() <= limit) {
        handled.message.assign(reply->begin(), reply->end());
        handled.message[3] |= 0x80; // RA: recursion is available through microdns
        handled.answers = header->ancount;
        return handled;
    }
    Header truncated = *header;
    truncated.ra = true;
    truncated.tc = true;
    truncated.qdcount = 1;
    truncated.ancount = 0;
    truncated.nscount = 0;
    truncated.arcount = 0;
    ByteWriter writer;
    NameCompressor compressor;
    encode_header(writer, truncated);
    encode_question(writer, compressor, query.question);
    handled.message = writer.take();
    return handled;
}

} // namespace microdns
