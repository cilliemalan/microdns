#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "microdns/dns_opt.hpp"
#include "microdns/dns_question.hpp"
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
    std::optional<std::uint16_t> edns_payload; // adds an OPT record
    std::uint8_t edns_version = 0;
};

Bytes make_query(const WireName& name, std::uint16_t type, const QueryOptions& options = {}) {
    ByteWriter writer;
    NameCompressor compressor;
    Header header;
    header.id = options.id;
    header.opcode = options.opcode;
    header.rd = options.rd;
    header.qdcount = 1;
    header.arcount = options.edns_payload ? 1 : 0;
    encode_header(writer, header);
    encode_question(writer, compressor, Question{name, type, options.qclass});
    if (options.edns_payload) {
        writer.u8(0);
        writer.u16(type_opt);
        writer.u16(*options.edns_payload);
        writer.u32(std::uint32_t{options.edns_version} << 16);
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
