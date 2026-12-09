#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <utility>
#include <variant>
#include <string>
#include <vector>

#include "microdns/cache.hpp"
#include "microdns/dns_opt.hpp"
#include "microdns/dns_question.hpp"
#include "microdns/fault_set.hpp"
#include "microdns/query_handler.hpp"

using namespace microdns;

namespace {

using Bytes = std::vector<std::uint8_t>;

template <typename T>
T ok(std::expected<T, std::string> result) {
    EXPECT_TRUE(result.has_value()) << result.error();
    return std::move(*result);
}

struct QueryOptions {
    std::uint16_t id = 0xbeef;
    Opcode opcode = Opcode::query;
    bool rd = true;
    std::uint16_t qclass = class_in;
    std::optional<std::uint16_t> edns_payload = std::nullopt; // adds an OPT record
    std::uint8_t edns_version = 0;
    bool dnssec_ok = false; // the DO bit; needs edns_payload
    bool cd = false;
};

Bytes make_query(const WireName& name, std::uint16_t type, const QueryOptions& options = {}) {
    ByteWriter writer;
    NameCompressor compressor;
    Header header;
    header.id = options.id;
    header.opcode = options.opcode;
    header.rd = options.rd;
    header.cd = options.cd;
    header.qdcount = 1;
    header.arcount = options.edns_payload ? 1 : 0;
    encode_header(writer, header);
    encode_question(writer, compressor, Question{name, type, options.qclass});
    if (options.edns_payload) {
        writer.u8(0);
        writer.u16(type_opt);
        writer.u16(*options.edns_payload);
        writer.u32((std::uint32_t{options.edns_version} << 16) | (options.dnssec_ok ? 0x8000u : 0u));
        writer.u16(0);
    }
    return writer.take();
}

const WireName api_test{{"api", "test"}};
const WireName big_test{{"big", "test"}};
constexpr std::uint16_t A = type_code(RecordType::A);

Header header_of(const Bytes& message) {
    ByteReader reader(message);
    return *decode_header(reader);
}

class QueryHandlerTest : public ::testing::Test {
protected:
    QueryHandlerTest() {
        add("api.test", ok(Ipv4Address::parse("192.0.2.1")));
        for (int i = 0; i < 40; ++i) {
            add("big.test", ok(Ipv4Address::parse("198.51.100." + std::to_string(i))));
        }
    }

    void add(std::string_view name, RecordData data) {
        Record r{.id = std::to_string(++next_id_), .name = ok(DomainName::parse(name)), .ttl = 60, .owner = {},
                 .data = std::move(data)};
        EXPECT_TRUE(index_.insert(std::move(r)));
    }

    std::optional<Response> respond_to(const Bytes& packet) { return respond(index_.read(), zones_, parse_query(packet)); }

    RecordIndex index_;
    ZoneSet zones_;
    int next_id_ = 0;
};

} // namespace

TEST_F(QueryHandlerTest, AnswersAQuery) {
    const auto response = respond_to(make_query(api_test, A));
    ASSERT_TRUE(response);
    EXPECT_EQ(response->id, 0xbeef);
    EXPECT_EQ(response->opcode, Opcode::query);
    EXPECT_TRUE(response->aa);
    EXPECT_TRUE(response->rd);
    EXPECT_EQ(response->rcode, Rcode::noerror);
    EXPECT_EQ(response->question, (Question{api_test, A, class_in}));
    ASSERT_EQ(response->answers.size(), 1u);
    EXPECT_EQ(response->answers[0].data, ResponseData{RecordData{ok(Ipv4Address::parse("192.0.2.1"))}});
    EXPECT_FALSE(response->edns);
}

TEST_F(QueryHandlerTest, CopiesRdAndAddsOptWhenTheQueryHadOne) {
    const auto response = respond_to(make_query(api_test, A, {.rd = false, .edns_payload = 4096}));
    ASSERT_TRUE(response);
    EXPECT_FALSE(response->rd);
    EXPECT_TRUE(response->edns);
}

TEST_F(QueryHandlerTest, NxdomainForUnknownNames) {
    const auto response = respond_to(make_query(WireName{{"nope", "test"}}, A));
    ASSERT_TRUE(response);
    EXPECT_EQ(response->rcode, Rcode::nxdomain);
    EXPECT_TRUE(response->aa);
    EXPECT_TRUE(response->answers.empty());
}

TEST_F(QueryHandlerTest, DropsResponsesAndShortPackets) {
    Bytes packet = make_query(api_test, A);
    packet[2] |= 0x80; // QR
    EXPECT_FALSE(respond_to(packet));
    EXPECT_FALSE(respond_to(Bytes(5, 0)));
}

TEST_F(QueryHandlerTest, FormerrEchoesIdAndQuestion) {
    Bytes packet = make_query(api_test, A);
    packet[11] = 1; // ARCOUNT 1 with no additional record present
    const auto response = respond_to(packet);
    ASSERT_TRUE(response);
    EXPECT_EQ(response->rcode, Rcode::formerr);
    EXPECT_FALSE(response->aa);
    EXPECT_EQ(response->id, 0xbeef);
    EXPECT_EQ(response->question, (Question{api_test, A, class_in}));
    EXPECT_TRUE(response->answers.empty());
}

TEST_F(QueryHandlerTest, RefusesOtherOpcodes) {
    const auto response = respond_to(make_query(api_test, A, {.opcode = Opcode::update, .rd = true, .qclass = class_in, .edns_payload = {}}));
    ASSERT_TRUE(response);
    EXPECT_EQ(response->rcode, Rcode::refused);
    EXPECT_EQ(response->opcode, Opcode::update);
    EXPECT_FALSE(response->aa);
    EXPECT_TRUE(response->answers.empty());
}

TEST_F(QueryHandlerTest, RefusesOtherClasses) {
    const auto response = respond_to(make_query(api_test, A, {.qclass = 3, .edns_payload = {}}));
    ASSERT_TRUE(response);
    EXPECT_EQ(response->rcode, Rcode::refused);
    EXPECT_FALSE(response->aa);
    EXPECT_TRUE(response->answers.empty());
}

TEST_F(QueryHandlerTest, BadversForEdnsVersionAboveZero) {
    const auto response = respond_to(make_query(api_test, A, {.edns_payload = 1232, .edns_version = 1}));
    ASSERT_TRUE(response);
    EXPECT_EQ(response->rcode, Rcode::badvers);
    EXPECT_FALSE(response->aa);
    EXPECT_TRUE(response->edns);
    EXPECT_TRUE(response->answers.empty());
}

TEST_F(QueryHandlerTest, HandlePacketEncodesTheResponse) {
    const auto message = handle_packet(index_, zones_, make_query(api_test, A), Transport::udp);
    ASSERT_TRUE(message);
    const Header header = header_of(*message);
    EXPECT_EQ(header.id, 0xbeef);
    EXPECT_TRUE(header.qr);
    EXPECT_TRUE(header.aa);
    EXPECT_TRUE(header.rd);
    EXPECT_FALSE(header.ra);
    EXPECT_FALSE(header.tc);
    EXPECT_EQ(header.ancount, 1);
}

TEST_F(QueryHandlerTest, HandlePacketDropsResponses) {
    Bytes packet = make_query(api_test, A);
    packet[2] |= 0x80;
    EXPECT_FALSE(handle_packet(index_, zones_, packet, Transport::udp));
}

TEST_F(QueryHandlerTest, UdpWithoutEdnsTruncatesAt512Bytes) {
    // 40 A records: about 12 + 14 + 40 * 16 bytes, over 512 but under 1232.
    const auto udp = handle_packet(index_, zones_, make_query(big_test, A), Transport::udp);
    ASSERT_TRUE(udp);
    EXPECT_LE(udp->size(), 512u);
    EXPECT_TRUE(header_of(*udp).tc);
    EXPECT_EQ(header_of(*udp).ancount, 0);
    EXPECT_EQ(header_of(*udp).qdcount, 1);

    const auto tcp = handle_packet(index_, zones_, make_query(big_test, A), Transport::tcp);
    ASSERT_TRUE(tcp);
    EXPECT_FALSE(header_of(*tcp).tc);
    EXPECT_EQ(header_of(*tcp).ancount, 40);
}

TEST_F(QueryHandlerTest, UdpWithEdnsUsesTheClientLimit) {
    const auto message = handle_packet(index_, zones_, make_query(big_test, A, {.edns_payload = 1232}), Transport::udp);
    ASSERT_TRUE(message);
    EXPECT_FALSE(header_of(*message).tc);
    EXPECT_EQ(header_of(*message).ancount, 40);
    EXPECT_EQ(header_of(*message).arcount, 1);
}

TEST_F(QueryHandlerTest, HandleQueryReportsQuestionRcodeAndAnswers) {
    const auto handled = handle_query(index_, zones_, make_query(api_test, A), Transport::udp);
    ASSERT_TRUE(handled);
    ASSERT_TRUE(handled->question);
    EXPECT_EQ(handled->question->name, api_test);
    EXPECT_EQ(handled->question->type, A);
    EXPECT_EQ(handled->rcode, Rcode::noerror);
    EXPECT_EQ(handled->answers, 1u);
    EXPECT_EQ(handled->message, *handle_packet(index_, zones_, make_query(api_test, A), Transport::udp));
}

TEST_F(QueryHandlerTest, HandleQueryCountsNoAnswersWhenTruncated) {
    const auto udp = handle_query(index_, zones_, make_query(big_test, A), Transport::udp);
    ASSERT_TRUE(udp);
    EXPECT_EQ(udp->answers, 0u);
    const auto tcp = handle_query(index_, zones_, make_query(big_test, A), Transport::tcp);
    ASSERT_TRUE(tcp);
    EXPECT_EQ(tcp->answers, 40u);
}

TEST_F(QueryHandlerTest, HandleQueryReportsNxdomainAndFormerr) {
    const auto nx = handle_query(index_, zones_, make_query(WireName{{"nope", "test"}}, A), Transport::udp);
    ASSERT_TRUE(nx);
    EXPECT_EQ(nx->rcode, Rcode::nxdomain);
    EXPECT_EQ(nx->answers, 0u);

    Bytes packet = make_query(api_test, A);
    packet.resize(14); // header plus a truncated question
    const auto formerr = handle_query(index_, zones_, packet, Transport::udp);
    ASSERT_TRUE(formerr);
    EXPECT_EQ(formerr->rcode, Rcode::formerr);
    EXPECT_FALSE(formerr->question);
}

TEST_F(QueryHandlerTest, NegativeAnswerInsideAZoneCarriesTheSoaInAuthority) {
    ASSERT_TRUE(zones_.add(ok(DomainName::parse("test")), ZoneSource::api));
    const auto response = respond_to(make_query(WireName{{"nope", "test"}}, A));
    ASSERT_TRUE(response);
    EXPECT_EQ(response->rcode, Rcode::nxdomain);
    EXPECT_TRUE(response->aa);
    EXPECT_TRUE(response->answers.empty());
    ASSERT_EQ(response->authority.size(), 1u);
    EXPECT_EQ(response->authority[0].name, (WireName{{"test"}}));
    EXPECT_TRUE(std::holds_alternative<SoaData>(response->authority[0].data));

    const auto message = handle_packet(index_, zones_, make_query(WireName{{"nope", "test"}}, A), Transport::udp);
    ASSERT_TRUE(message);
    EXPECT_EQ(header_of(*message).nscount, 1);
}

TEST_F(QueryHandlerTest, WithoutForwardingHandleOrForwardEqualsHandleQuery) {
    const auto packet = make_query(WireName{{"nope", "example"}}, A);
    const auto handling = handle_or_forward(index_, zones_, packet, Transport::udp, false);
    const auto* handled = std::get_if<HandledPacket>(&handling);
    ASSERT_TRUE(handled);
    EXPECT_EQ(handled->message, *handle_packet(index_, zones_, packet, Transport::udp));
    EXPECT_FALSE(header_of(handled->message).ra);
    EXPECT_EQ(handled->rcode, Rcode::nxdomain);
}

TEST_F(QueryHandlerTest, ForwardsUnknownNamesOutsideEveryZone) {
    const auto packet = make_query(WireName{{"nope", "example"}}, A, {.edns_payload = 1232});
    const auto udp = handle_or_forward(index_, zones_, packet, Transport::udp, true);
    const auto* forward = std::get_if<ForwardQuery>(&udp);
    ASSERT_TRUE(forward);
    EXPECT_EQ(forward->query.question.name, (WireName{{"nope", "example"}}));
    EXPECT_EQ(forward->query.header.id, 0xbeef);
    EXPECT_EQ(forward->limit, 1232u);

    const auto tcp = handle_or_forward(index_, zones_, packet, Transport::tcp, true);
    ASSERT_TRUE(std::holds_alternative<ForwardQuery>(tcp));
    EXPECT_EQ(std::get<ForwardQuery>(tcp).limit, max_message_size);
}

TEST_F(QueryHandlerTest, LocalAnswersCarryRaWhenForwarding) {
    zones_.add(ok(DomainName::parse("zone.test")), ZoneSource::api);
    const auto local = handle_or_forward(index_, zones_, make_query(api_test, A), Transport::udp, true);
    ASSERT_TRUE(std::holds_alternative<HandledPacket>(local));
    const Header header = header_of(std::get<HandledPacket>(local).message);
    EXPECT_TRUE(header.ra);
    EXPECT_TRUE(header.aa);
    EXPECT_EQ(header.ancount, 1);

    // Inside a zone an unknown name stays local: NXDOMAIN, not forwarded.
    const auto in_zone = handle_or_forward(index_, zones_, make_query(WireName{{"nope", "zone", "test"}}, A),
                                           Transport::udp, true);
    ASSERT_TRUE(std::holds_alternative<HandledPacket>(in_zone));
    EXPECT_EQ(std::get<HandledPacket>(in_zone).rcode, Rcode::nxdomain);
    EXPECT_TRUE(header_of(std::get<HandledPacket>(in_zone).message).ra);
}

TEST_F(QueryHandlerTest, RejectedQueriesAreNeverForwarded) {
    const WireName name{{"nope", "example"}};
    Bytes malformed = make_query(name, A);
    malformed[11] = 1; // ARCOUNT 1 with no record
    const std::vector<std::pair<Bytes, Rcode>> cases{
        {malformed, Rcode::formerr},
        {make_query(name, A, {.opcode = Opcode::notify}), Rcode::refused},
        {make_query(name, A, {.qclass = 3}), Rcode::refused},
        {make_query(name, A, {.edns_payload = 1232, .edns_version = 1}), Rcode::badvers},
    };
    for (const auto& [packet, rcode] : cases) {
        const auto handling = handle_or_forward(index_, zones_, packet, Transport::udp, true);
        ASSERT_TRUE(std::holds_alternative<HandledPacket>(handling));
        EXPECT_EQ(std::get<HandledPacket>(handling).rcode, rcode);
        EXPECT_TRUE(header_of(std::get<HandledPacket>(handling).message).ra);
    }
    Bytes response = make_query(name, A);
    response[2] |= 0x80; // QR
    EXPECT_TRUE(std::holds_alternative<Dropped>(handle_or_forward(index_, zones_, response, Transport::udp, true)));
}

namespace {

Query parsed(const Bytes& packet) { return std::get<Query>(parse_query(packet)); }

// An upstream reply to `query` with `count` A records for its name.
Bytes upstream_reply(const Query& query, std::size_t count, Rcode rcode = Rcode::noerror) {
    Response response;
    response.id = query.header.id;
    response.rd = query.header.rd;
    response.aa = false;
    response.ra = true;
    response.rcode = rcode;
    response.question = query.question;
    for (std::size_t i = 0; i < count; ++i) {
        response.answers.push_back(ResourceRecord{
            query.question.name, 300,
            ResponseData{RecordData{ok(Ipv4Address::parse("203.0.113." + std::to_string(i)))}}});
    }
    return encode_response(response);
}

} // namespace

TEST(ForwardedResponseTest, RelaysTheReplyAsReceived) {
    const Query query = parsed(make_query(WireName{{"www", "example"}}, A));
    const Bytes reply = upstream_reply(query, 2, Rcode::nxdomain);
    const HandledPacket handled = forwarded_response(query, 512, reply);
    EXPECT_EQ(handled.message, reply);
    EXPECT_EQ(handled.source, QuerySource::forwarded);
    EXPECT_EQ(handled.rcode, Rcode::nxdomain);
    EXPECT_EQ(handled.answers, 2u);
    EXPECT_EQ(handled.question, query.question);
}

TEST(ForwardedResponseTest, SetsRaOnARelayedReply) {
    const Query query = parsed(make_query(WireName{{"www", "example"}}, A));
    Bytes reply = upstream_reply(query, 1);
    reply[3] &= 0x7f; // an upstream that clears RA
    const HandledPacket handled = forwarded_response(query, 512, reply);
    Bytes expected = reply;
    expected[3] |= 0x80;
    EXPECT_EQ(handled.message, expected);
}

TEST(ForwardedResponseTest, TruncatesAReplyOverTheClientsLimit) {
    const Query query = parsed(make_query(WireName{{"www", "example"}}, A));
    const Bytes reply = upstream_reply(query, 40);
    ASSERT_GT(reply.size(), 512u);
    const HandledPacket handled = forwarded_response(query, 512, reply);
    ASSERT_LE(handled.message.size(), 512u);
    ByteReader reader(handled.message);
    const Header header = *decode_header(reader);
    EXPECT_TRUE(header.tc);
    EXPECT_TRUE(header.qr);
    EXPECT_TRUE(header.ra);
    EXPECT_EQ(header.id, 0xbeef);
    EXPECT_EQ(header.qdcount, 1);
    EXPECT_EQ(header.ancount, 0);
    EXPECT_EQ(header.nscount, 0);
    EXPECT_EQ(header.arcount, 0);
    EXPECT_EQ(*decode_question(reader), query.question);
    EXPECT_TRUE(reader.at_end());
    EXPECT_EQ(handled.answers, 0u);
    EXPECT_EQ(handled.source, QuerySource::forwarded);
}

TEST(ForwardedResponseTest, ServfailWithoutAReply) {
    const Query query = parsed(make_query(WireName{{"www", "example"}}, A, {.rd = true, .edns_payload = 1232}));
    const HandledPacket handled = forwarded_response(query, 1232, std::nullopt);
    ByteReader reader(handled.message);
    const Header header = *decode_header(reader);
    EXPECT_EQ(header.rcode, static_cast<std::uint8_t>(Rcode::servfail));
    EXPECT_TRUE(header.ra);
    EXPECT_FALSE(header.aa);
    EXPECT_TRUE(header.rd);
    EXPECT_EQ(header.id, 0xbeef);
    EXPECT_EQ(header.qdcount, 1);
    EXPECT_EQ(header.arcount, 1); // the client's OPT is answered
    EXPECT_EQ(handled.rcode, Rcode::servfail);
    EXPECT_EQ(handled.source, QuerySource::forwarded);
}

TEST_F(QueryHandlerTest, PlainForwardSendsTheClientsPacket) {
    const auto packet = make_query(WireName{{"nope", "example"}}, A);
    const auto handling = handle_or_forward(index_, zones_, packet, Transport::udp, true);
    const auto* forward = std::get_if<ForwardQuery>(&handling);
    ASSERT_TRUE(forward);
    EXPECT_EQ(forward->message, packet);
    EXPECT_TRUE(forward->chain.empty());
}

TEST_F(QueryHandlerTest, ACnameToAnOutsideNameForwardsItsTarget) {
    add("alias.test", CnameData{ok(DomainName::parse("www.example"))});
    const auto packet = make_query(WireName{{"ALIAS", "test"}}, A, {.edns_payload = 4096});
    const auto handling = handle_or_forward(index_, zones_, packet, Transport::udp, true);
    const auto* forward = std::get_if<ForwardQuery>(&handling);
    ASSERT_TRUE(forward);
    ASSERT_EQ(forward->chain.size(), 1u);
    EXPECT_EQ(forward->chain[0].name, (WireName{{"ALIAS", "test"}}));
    EXPECT_EQ(forward->query.question.name, (WireName{{"ALIAS", "test"}}));

    const auto sent = parse_query(forward->message);
    const auto* query = std::get_if<Query>(&sent);
    ASSERT_TRUE(query);
    EXPECT_EQ(query->header.id, 0xbeef);
    EXPECT_TRUE(query->header.rd);
    EXPECT_EQ(query->question, (Question{WireName{{"www", "example"}}, A, class_in}));
    EXPECT_TRUE(query->edns.has_value());

    // Without forwarding the chain is answered locally, as in v1.
    const auto local = handle_or_forward(index_, zones_, packet, Transport::udp, false);
    ASSERT_TRUE(std::holds_alternative<HandledPacket>(local));
    EXPECT_EQ(std::get<HandledPacket>(local).rcode, Rcode::nxdomain);
}

namespace {

const WireName alias_test{{"alias", "test"}};
const WireName www_example{{"www", "example"}};

std::vector<ResourceRecord> alias_chain() {
    return {ResourceRecord{alias_test, 60, ResponseData{RecordData{CnameData{ok(DomainName::parse("www.example"))}}}}};
}

// The query microdns sends for the chain's target, parsed.
Query target_query(bool edns = false) {
    return parsed(encode_query(0xbeef, Question{www_example, A, class_in}, true, edns));
}

std::vector<ResourceRecord> answers_of(const Bytes& message) {
    auto decoded = decode_answers(message);
    EXPECT_TRUE(decoded.has_value());
    return decoded ? decoded->records : std::vector<ResourceRecord>{};
}

} // namespace

TEST(ForwardedResponseTest, AppendsUpstreamAnswersToTheChain) {
    const Query query = parsed(make_query(alias_test, A));
    const Bytes reply = upstream_reply(target_query(), 2);
    const HandledPacket handled = forwarded_response(query, 512, reply, alias_chain());
    const Header header = header_of(handled.message);
    EXPECT_EQ(header.id, 0xbeef);
    EXPECT_FALSE(header.aa);
    EXPECT_TRUE(header.ra);
    EXPECT_TRUE(header.rd);
    EXPECT_EQ(header.rcode, 0);
    EXPECT_EQ(handled.rcode, Rcode::noerror);
    EXPECT_EQ(handled.answers, 3u);
    EXPECT_EQ(handled.source, QuerySource::forwarded);
    EXPECT_EQ(handled.question, query.question);

    ByteReader reader(handled.message);
    decode_header(reader);
    EXPECT_EQ(*decode_question(reader), query.question);
    const auto answers = answers_of(handled.message);
    ASSERT_EQ(answers.size(), 3u);
    EXPECT_EQ(answers[0].name, alias_test);
    EXPECT_EQ(std::get<OpaqueData>(answers[0].data).type, type_code(RecordType::CNAME));
    EXPECT_EQ(answers[1].name, www_example);
    EXPECT_EQ(answers[1].ttl, 300u);
    EXPECT_EQ(answers[2].data, (ResponseData{OpaqueData{A, class_in, {203, 0, 113, 1}}}));
}

TEST(ForwardedResponseTest, AChainTakesTheUpstreamRcode) {
    const Query query = parsed(make_query(alias_test, A, {.edns_payload = 1232}));
    const Bytes reply = upstream_reply(target_query(true), 0, Rcode::nxdomain);
    const HandledPacket handled = forwarded_response(query, 1232, reply, alias_chain());
    const Header header = header_of(handled.message);
    EXPECT_EQ(header.rcode, static_cast<std::uint8_t>(Rcode::nxdomain));
    EXPECT_FALSE(header.aa);
    EXPECT_EQ(header.ancount, 1);
    EXPECT_EQ(header.arcount, 1); // the client's OPT is answered
    EXPECT_EQ(handled.rcode, Rcode::nxdomain);
}

TEST(ForwardedResponseTest, AChainWithoutAReplyIsServfailWithTheChain) {
    const Query query = parsed(make_query(alias_test, A));
    for (const auto& reply : {std::optional<Bytes>{}, std::optional<Bytes>{Bytes{1, 2, 3}}}) {
        std::optional<std::span<const std::uint8_t>> view;
        if (reply) {
            view = std::span<const std::uint8_t>(*reply);
        }
        const HandledPacket handled = forwarded_response(query, 512, view, alias_chain());
        const Header header = header_of(handled.message);
        EXPECT_EQ(header.rcode, static_cast<std::uint8_t>(Rcode::servfail));
        EXPECT_FALSE(header.aa);
        EXPECT_TRUE(header.ra);
        EXPECT_EQ(handled.rcode, Rcode::servfail);
        EXPECT_EQ(handled.answers, 1u);
        EXPECT_EQ(answers_of(handled.message)[0].name, alias_test);
    }
}

TEST(ForwardedResponseTest, AChainOverTheClientsLimitIsTruncated) {
    const Query query = parsed(make_query(alias_test, A));
    const Bytes reply = upstream_reply(target_query(), 40);
    const HandledPacket handled = forwarded_response(query, 512, reply, alias_chain());
    ASSERT_LE(handled.message.size(), 512u);
    const Header header = header_of(handled.message);
    EXPECT_TRUE(header.tc);
    EXPECT_EQ(header.ancount, 0);
    EXPECT_EQ(handled.answers, 0u);
    EXPECT_EQ(handled.rcode, Rcode::noerror);
}

// --- The answer cache (v3 spec §3.2) ---

namespace {

// An upstream reply to `question` with one A record of `ttl`.
Bytes a_reply(const Question& question, std::uint32_t ttl, Rcode rcode = Rcode::noerror) {
    Response response;
    response.id = 7;
    response.aa = true;
    response.ra = true;
    response.rcode = rcode;
    response.question = question;
    if (rcode == Rcode::noerror) {
        response.answers.push_back(ResourceRecord{question.name, ttl, OpaqueData{A, class_in, {203, 0, 113, 1}}});
    }
    return encode_response(response);
}

const WireName nope_example{{"nope", "example"}};

} // namespace

TEST_F(QueryHandlerTest, ServesACachedAnswerInsteadOfForwarding) {
    Cache cache(10, 300);
    const Question question{nope_example, A, class_in};
    ASSERT_TRUE(cache.store(question, a_reply(question, 120)));

    const auto packet = make_query(WireName{{"NOPE", "example"}}, A, {.id = 0x4242, .rd = false, .edns_payload = 1232});
    const auto handling = handle_or_forward(index_, zones_, packet, Transport::udp, true, &cache);
    const auto* handled = std::get_if<HandledPacket>(&handling);
    ASSERT_TRUE(handled);
    EXPECT_EQ(handled->source, QuerySource::cached);
    EXPECT_EQ(handled->rcode, Rcode::noerror);
    EXPECT_EQ(handled->answers, 1u);
    EXPECT_EQ(handled->question, (Question{WireName{{"NOPE", "example"}}, A, class_in}));

    const Header header = header_of(handled->message);
    EXPECT_EQ(header.id, 0x4242);
    EXPECT_TRUE(header.qr);
    EXPECT_FALSE(header.rd);
    EXPECT_TRUE(header.ra);
    EXPECT_FALSE(header.aa);
    EXPECT_FALSE(header.ad);
    EXPECT_FALSE(header.cd);
    EXPECT_EQ(header.arcount, 1); // the OPT record
    const auto parsed_response = decode_answers(handled->message);
    ASSERT_TRUE(parsed_response.has_value());
    ASSERT_EQ(parsed_response->records.size(), 1u);
    EXPECT_LE(parsed_response->records[0].ttl, 120u);
}

TEST_F(QueryHandlerTest, ACacheMissCarriesTheQuestionAndTheGeneration) {
    Cache cache(10, 300);
    cache.advance_generation();
    cache.advance_generation();
    const auto packet = make_query(nope_example, A);
    const auto handling = handle_or_forward(index_, zones_, packet, Transport::udp, true, &cache);
    const auto* forward = std::get_if<ForwardQuery>(&handling);
    ASSERT_TRUE(forward);
    EXPECT_EQ(forward->cache_question, (Question{nope_example, A, class_in}));
    EXPECT_EQ(forward->generation, cache.generation());
    EXPECT_EQ(forward->message, packet);

    // Without a cache there is nothing to store under.
    const auto uncached = handle_or_forward(index_, zones_, packet, Transport::udp, true);
    ASSERT_TRUE(std::holds_alternative<ForwardQuery>(uncached));
    EXPECT_FALSE(std::get<ForwardQuery>(uncached).cache_question.has_value());
}

TEST_F(QueryHandlerTest, DoCdAndAnyQueriesBypassTheCache) {
    Cache cache(10, 300);
    for (std::uint16_t type : {A, qtype_any}) {
        const Question question{nope_example, type, class_in};
        ASSERT_TRUE(cache.store(question, a_reply(Question{nope_example, A, class_in}, 120))) << type;
    }
    const std::vector<Bytes> packets = {
        make_query(nope_example, A, {.edns_payload = 1232, .dnssec_ok = true}),
        make_query(nope_example, A, {.cd = true}),
        make_query(nope_example, qtype_any),
    };
    for (const Bytes& packet : packets) {
        const auto handling = handle_or_forward(index_, zones_, packet, Transport::udp, true, &cache);
        const auto* forward = std::get_if<ForwardQuery>(&handling);
        ASSERT_TRUE(forward);
        EXPECT_FALSE(forward->cache_question.has_value());
    }
    EXPECT_TRUE(may_use_cache(parsed(make_query(nope_example, A, {.edns_payload = 1232}))));
}

TEST_F(QueryHandlerTest, LocalAnswersIgnoreTheCache) {
    Cache cache(10, 300);
    const Question question{api_test, A, class_in};
    ASSERT_TRUE(cache.store(question, a_reply(question, 120)));
    const auto handling = handle_or_forward(index_, zones_, make_query(api_test, A), Transport::udp, true, &cache);
    ASSERT_TRUE(std::holds_alternative<HandledPacket>(handling));
    EXPECT_EQ(std::get<HandledPacket>(handling).source, QuerySource::local);
}

TEST_F(QueryHandlerTest, ACnameChainIsCompletedFromTheCache) {
    add("alias.test", CnameData{ok(DomainName::parse("www.example"))});
    Cache cache(10, 300);
    const auto packet = make_query(alias_test, A);

    // A miss forwards the target and caches under the target's question.
    const auto miss = handle_or_forward(index_, zones_, packet, Transport::udp, true, &cache);
    ASSERT_TRUE(std::holds_alternative<ForwardQuery>(miss));
    const Question target{www_example, A, class_in};
    EXPECT_EQ(std::get<ForwardQuery>(miss).cache_question, target);

    ASSERT_TRUE(cache.store(target, a_reply(target, 120)));
    const auto hit = handle_or_forward(index_, zones_, packet, Transport::udp, true, &cache);
    const auto* handled = std::get_if<HandledPacket>(&hit);
    ASSERT_TRUE(handled);
    EXPECT_EQ(handled->source, QuerySource::cached);
    EXPECT_EQ(handled->answers, 2u);
    const auto records = answers_of(handled->message);
    ASSERT_EQ(records.size(), 2u);
    EXPECT_EQ(records[0].name, alias_test);
    EXPECT_EQ(records[1].name, www_example);
    EXPECT_FALSE(header_of(handled->message).aa);
}

TEST_F(QueryHandlerTest, ACnameChainTakesTheCachedRcode) {
    add("alias.test", CnameData{ok(DomainName::parse("www.example"))});
    Cache cache(10, 300);
    const Question target{www_example, A, class_in};
    Response negative;
    negative.rcode = Rcode::nxdomain;
    negative.question = target;
    ByteWriter soa;
    encode_uncompressed(soa, WireName{{"ns", "example"}});
    encode_uncompressed(soa, WireName{{"hostmaster", "example"}});
    for (std::uint32_t field : {1u, 3600u, 600u, 86400u, 60u}) {
        soa.u32(field);
    }
    negative.authority.push_back(ResourceRecord{WireName{{"example"}}, 60, OpaqueData{type_soa, class_in, soa.take()}});
    ASSERT_TRUE(cache.store(target, encode_response(negative)));

    const auto hit = handle_or_forward(index_, zones_, make_query(alias_test, A), Transport::udp, true, &cache);
    const auto* handled = std::get_if<HandledPacket>(&hit);
    ASSERT_TRUE(handled);
    EXPECT_EQ(handled->rcode, Rcode::nxdomain);
    EXPECT_EQ(handled->answers, 1u);
    EXPECT_EQ(header_of(handled->message).nscount, 1);
}

TEST_F(QueryHandlerTest, AServfailFaultWinsOverALocalRecord) {
    FaultSet faults;
    faults.add(Fault{.id = {}, .name = ok(DomainName::parse("api.test")), .type = A,
                     .action = FaultAction::servfail, .owner = {}});
    const auto handling = handle_or_forward(index_, zones_, make_query(api_test, A, {.edns_payload = 1232}),
                                            Transport::udp, true, nullptr, &faults);
    const auto* handled = std::get_if<HandledPacket>(&handling);
    ASSERT_TRUE(handled);
    EXPECT_FALSE(handled->dropped);
    EXPECT_EQ(handled->source, QuerySource::fault);
    EXPECT_EQ(handled->rcode, Rcode::servfail);
    EXPECT_EQ(handled->answers, 0u);
    const Header header = header_of(handled->message);
    EXPECT_EQ(header.rcode, static_cast<std::uint8_t>(Rcode::servfail));
    EXPECT_FALSE(header.aa);
    EXPECT_TRUE(header.ra);
    EXPECT_EQ(header.id, 0xbeef);
    EXPECT_EQ(header.qdcount, 1);
    EXPECT_EQ(header.ancount, 0);
    EXPECT_EQ(header.arcount, 1); // OPT, as the query had one

    // Another type at the name is answered as usual.
    const auto other = handle_or_forward(index_, zones_, make_query(api_test, 28), Transport::udp, true,
                                         nullptr, &faults);
    EXPECT_EQ(std::get<HandledPacket>(other).source, QuerySource::local);
}

TEST_F(QueryHandlerTest, ADropFaultSendsNothingAndKeepsTheQueryOutOfForwarding) {
    FaultSet faults;
    faults.add(Fault{.id = {}, .name = ok(DomainName::parse("www.example")), .type = {},
                     .action = FaultAction::drop, .owner = {}});
    const auto handling = handle_or_forward(index_, zones_, make_query(www_example, A), Transport::tcp, true,
                                            nullptr, &faults);
    const auto* handled = std::get_if<HandledPacket>(&handling);
    ASSERT_TRUE(handled);
    EXPECT_TRUE(handled->dropped);
    EXPECT_TRUE(handled->message.empty());
    EXPECT_EQ(handled->source, QuerySource::fault);
    EXPECT_EQ(handled->question, (Question{www_example, A, class_in}));
}

TEST_F(QueryHandlerTest, FaultsDoNotChangeRefusedOrBadvers) {
    FaultSet faults;
    faults.add(Fault{.id = {}, .name = ok(DomainName::parse("api.test")), .type = {},
                     .action = FaultAction::drop, .owner = {}});
    const auto refused = handle_or_forward(index_, zones_, make_query(api_test, A, {.qclass = 3}),
                                           Transport::udp, false, nullptr, &faults);
    EXPECT_EQ(std::get<HandledPacket>(refused).rcode, Rcode::refused);
    const auto badvers = handle_or_forward(index_, zones_,
                                           make_query(api_test, A, {.edns_payload = 1232, .edns_version = 1}),
                                           Transport::udp, false, nullptr, &faults);
    EXPECT_EQ(std::get<HandledPacket>(badvers).rcode, Rcode::badvers);
}
