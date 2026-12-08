#include "microdns/query_handler.hpp"

#include <type_traits>
#include <variant>

#include "microdns/answer.hpp"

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

Response respond_to_query(const RecordIndex::Reader& index, const ZoneSet& zones, const Query& query) {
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
    Answer answer = answer_question(index, zones, query.question.name, query.question.type);
    response.rcode = answer.rcode;
    response.answers = std::move(answer.records);
    response.authority = std::move(answer.authority);
    return response;
}

} // namespace

std::optional<Response> respond(const RecordIndex::Reader& index, const ZoneSet& zones,
                                const ParsedQuery& query) {
    auto response = std::visit(
        [&](const auto& parsed) -> std::optional<Response> {
            using T = std::decay_t<decltype(parsed)>;
            if constexpr (std::is_same_v<T, DropPacket>) {
                return std::nullopt;
            } else if constexpr (std::is_same_v<T, FormatError>) {
                return response_to(parsed.header, parsed.question, Rcode::formerr);
            } else {
                return respond_to_query(index, zones, parsed);
            }
        },
        query);
    if (response) {
        // AA only on local answers that are NOERROR or NXDOMAIN (spec §2).
        response->aa = response->rcode == Rcode::noerror || response->rcode == Rcode::nxdomain;
    }
    return response;
}

std::optional<HandledPacket> handle_query(const RecordIndex& index, const ZoneSet& zones,
                                          std::span<const std::uint8_t> packet,
                                          Transport transport) {
    const ParsedQuery parsed = parse_query(packet);
    std::optional<Response> response;
    {
        const auto reader = index.read();
        response = respond(reader, zones, parsed);
    }
    if (!response) {
        return std::nullopt;
    }
    std::size_t limit = max_message_size;
    if (transport == Transport::udp) {
        const auto* query = std::get_if<Query>(&parsed);
        limit = udp_size_limit(query ? query->edns : std::nullopt);
    }
    HandledPacket handled;
    handled.message = encode_response(*response, limit);
    handled.question = std::move(response->question);
    handled.rcode = response->rcode;
    // ANCOUNT of what was encoded: zero when the response was truncated.
    handled.answers = (std::size_t{handled.message[6]} << 8) | handled.message[7];
    return handled;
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

} // namespace microdns
