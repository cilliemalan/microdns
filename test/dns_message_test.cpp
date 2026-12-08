#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <variant>
#include <vector>

#include "microdns/dns_message.hpp"

using microdns::ByteReader;
using microdns::ByteWriter;
using microdns::DropPacket;
using microdns::FormatError;
using microdns::Header;
using microdns::Ipv4Address;
using microdns::NameCompressor;
using microdns::Query;
using microdns::Question;
using microdns::Rcode;
using microdns::ResourceRecord;
using microdns::Response;
using microdns::TxtData;
using microdns::WireName;

namespace {

using Bytes = std::vector<std::uint8_t>;

const Question api_a{WireName{{"api", "test"}}, 1, microdns::class_in};

// Appends an OPT record with the given payload size and TTL field.
void write_opt(ByteWriter& writer, std::uint16_t payload, std::uint32_t ttl, std::uint8_t owner = 0) {
    if (owner != 0) {
        writer.u8(1);
        writer.u8(owner);
    }
    writer.u8(0);
    writer.u16(microdns::type_opt);
    writer.u16(payload);
    writer.u32(ttl);
    writer.u16(0);
}

// A query for api.test A followed by `opts` OPT records.
Bytes query_packet(int opts = 0, std::uint32_t opt_ttl = 0) {
    Header header{.id = 0x1234, .rd = true, .qdcount = 1, .arcount = static_cast<std::uint16_t>(opts)};
    ByteWriter writer;
    NameCompressor compressor;
    microdns::encode_header(writer, header);
    microdns::encode_question(writer, compressor, api_a);
    for (int i = 0; i < opts; ++i) {
        write_opt(writer, 4096, opt_ttl);
    }
    return writer.take();
}

Header header_of(const Bytes& message) {
    ByteReader reader(message);
    return microdns::decode_header(reader).value();
}

Response a_response(int answers) {
    Response response;
    response.id = 0x1234;
    response.rd = true;
    response.question = api_a;
    for (int i = 0; i < answers; ++i) {
        const std::string address = "192.0.2." + std::to_string(i % 250 + 1);
        response.answers.push_back({api_a.name, 60, Ipv4Address::parse(address).value()});
    }
    return response;
}

} // namespace

TEST(ParseQuery, ParsesAPlainQuery) {
    const auto parsed = microdns::parse_query(query_packet());
    ASSERT_TRUE(std::holds_alternative<Query>(parsed));
    const auto& query = std::get<Query>(parsed);
    EXPECT_EQ(query.header.id, 0x1234);
    EXPECT_TRUE(query.header.rd);
    EXPECT_EQ(query.question, api_a);
    EXPECT_FALSE(query.edns.has_value());
}

TEST(ParseQuery, ParsesTheOptRecord) {
    const auto parsed = microdns::parse_query(query_packet(1, 0x00018000));
    ASSERT_TRUE(std::holds_alternative<Query>(parsed));
    const auto& edns = std::get<Query>(parsed).edns;
    ASSERT_TRUE(edns.has_value());
    EXPECT_EQ(edns->udp_payload_size, 4096);
    EXPECT_EQ(edns->version, 1);
    EXPECT_TRUE(edns->dnssec_ok);
}

TEST(ParseQuery, DropsShortPackets) {
    Bytes packet = query_packet();
    packet.resize(11);
    EXPECT_TRUE(std::holds_alternative<DropPacket>(microdns::parse_query(packet)));
    EXPECT_TRUE(std::holds_alternative<DropPacket>(microdns::parse_query(Bytes{})));
}

TEST(ParseQuery, DropsResponses) {
    Bytes packet = query_packet();
    packet[2] |= 0x80;
    EXPECT_TRUE(std::holds_alternative<DropPacket>(microdns::parse_query(packet)));
}

TEST(ParseQuery, RejectsQdcountOtherThanOne) {
    for (std::uint8_t count : {0, 2}) {
        Bytes packet = query_packet();
        packet[5] = count;
        const auto parsed = microdns::parse_query(packet);
        ASSERT_TRUE(std::holds_alternative<FormatError>(parsed));
        EXPECT_EQ(std::get<FormatError>(parsed).header.id, 0x1234);
        EXPECT_FALSE(std::get<FormatError>(parsed).question.has_value());
    }
}

TEST(ParseQuery, RejectsATruncatedQuestion) {
    Bytes packet = query_packet();
    packet.resize(packet.size() - 1);
    const auto parsed = microdns::parse_query(packet);
    ASSERT_TRUE(std::holds_alternative<FormatError>(parsed));
    EXPECT_EQ(std::get<FormatError>(parsed).header.id, 0x1234);
    EXPECT_FALSE(std::get<FormatError>(parsed).question.has_value());
}

TEST(ParseQuery, RejectsACompressionLoopInTheQuestion) {
    Bytes packet = query_packet();
    packet.resize(Header::size);
    for (std::uint8_t byte : {0xc0, 12, 0, 1, 0, 1}) {
        packet.push_back(byte);
    }
    EXPECT_TRUE(std::holds_alternative<FormatError>(microdns::parse_query(packet)));
}

TEST(ParseQuery, RejectsMissingAdditionalRecordsAndKeepsTheQuestion) {
    Bytes packet = query_packet();
    packet[11] = 1; // ARCOUNT 1 with no record present
    const auto parsed = microdns::parse_query(packet);
    ASSERT_TRUE(std::holds_alternative<FormatError>(parsed));
    EXPECT_EQ(std::get<FormatError>(parsed).question, api_a);
}

TEST(ParseQuery, RejectsMoreThanOneOpt) {
    const auto parsed = microdns::parse_query(query_packet(2));
    ASSERT_TRUE(std::holds_alternative<FormatError>(parsed));
    EXPECT_EQ(std::get<FormatError>(parsed).question, api_a);
}

TEST(ParseQuery, RejectsAnOptWithANonRootOwner) {
    Bytes packet = query_packet();
    packet[11] = 1;
    ByteWriter opt;
    write_opt(opt, 1232, 0, 'x');
    packet.insert(packet.end(), opt.data().begin(), opt.data().end());
    EXPECT_TRUE(std::holds_alternative<FormatError>(microdns::parse_query(packet)));
}

TEST(ParseQuery, SkipsOtherRecordsInEverySection) {
    Bytes packet = query_packet();
    packet[7] = 1;  // ANCOUNT
    packet[9] = 1;  // NSCOUNT
    packet[11] = 2; // ARCOUNT: one A record and one OPT
    // Three A records in total for api.test (pointer to the question name at 12).
    for (int i = 0; i < 2; ++i) {
        for (std::uint8_t byte : {0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 0, 2, 1}) {
            packet.push_back(byte);
        }
    }
    for (std::uint8_t byte : {0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 0, 2, 1}) {
        packet.push_back(byte);
    }
    ByteWriter opt;
    write_opt(opt, 1232, 0);
    packet.insert(packet.end(), opt.data().begin(), opt.data().end());

    const auto parsed = microdns::parse_query(packet);
    ASSERT_TRUE(std::holds_alternative<Query>(parsed));
    EXPECT_TRUE(std::get<Query>(parsed).edns.has_value());
}

TEST(ParseQuery, RejectsRdataRunningPastTheEnd) {
    Bytes packet = query_packet();
    packet[7] = 1;
    for (std::uint8_t byte : {0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 0}) {
        packet.push_back(byte);
    }
    EXPECT_TRUE(std::holds_alternative<FormatError>(microdns::parse_query(packet)));
}

TEST(EncodeResponse, SetsResponseFlagsAndCounts) {
    const Bytes message = microdns::encode_response(a_response(2));
    const Header header = header_of(message);
    EXPECT_EQ(header.id, 0x1234);
    EXPECT_TRUE(header.qr);
    EXPECT_TRUE(header.aa);
    EXPECT_TRUE(header.rd);
    EXPECT_FALSE(header.ra);
    EXPECT_FALSE(header.tc);
    EXPECT_EQ(header.rcode, 0);
    EXPECT_EQ(header.qdcount, 1);
    EXPECT_EQ(header.ancount, 2);
    EXPECT_EQ(header.nscount, 0);
    EXPECT_EQ(header.arcount, 0);
}

TEST(EncodeResponse, CompressesAnswerNamesAgainstTheQuestion) {
    const Bytes message = microdns::encode_response(a_response(1));
    // header + question (10-byte name + 4) + answer (2-byte pointer + 10 + 4)
    ASSERT_EQ(message.size(), 12u + 14u + 16u);
    EXPECT_EQ(message[26], 0xc0);
    EXPECT_EQ(message[27], 12);
}

TEST(EncodeResponse, EncodesWithoutAQuestion) {
    Response response;
    response.id = 7;
    response.rcode = Rcode::formerr;
    const Bytes message = microdns::encode_response(response);
    ASSERT_EQ(message.size(), Header::size);
    const Header header = header_of(message);
    EXPECT_EQ(header.qdcount, 0);
    EXPECT_EQ(header.rcode, 1);
}

TEST(EncodeResponse, AppendsOptWhenRequested) {
    Response response = a_response(1);
    response.edns = true;
    const Bytes message = microdns::encode_response(response);
    EXPECT_EQ(header_of(message).arcount, 1);
    const Bytes tail(message.end() - 11, message.end());
    EXPECT_EQ(tail, (Bytes{0, 0x00, 41, 0x04, 0xd0, 0, 0, 0, 0, 0, 0}));
}

TEST(EncodeResponse, SplitsBadversAcrossHeaderAndOpt) {
    Response response = a_response(0);
    response.rcode = Rcode::badvers;
    for (bool edns : {true, false}) {
        response.edns = edns;
        const Bytes message = microdns::encode_response(response);
        const Header header = header_of(message);
        EXPECT_EQ(header.rcode, 0);
        EXPECT_EQ(header.arcount, 1);
        EXPECT_EQ(message[message.size() - 6], 1); // extended RCODE byte of the TTL
    }
}

TEST(EncodeResponse, TruncatesOverTheLimit) {
    Response response = a_response(40); // 12 + 14 + 40 * 16 = 666 bytes
    response.edns = true;
    const Bytes full = microdns::encode_response(response);
    EXPECT_EQ(full.size(), 12u + 14u + 40u * 16u + 11u);
    EXPECT_FALSE(header_of(full).tc);
    EXPECT_EQ(microdns::encode_response(response, full.size()), full);

    const Bytes truncated = microdns::encode_response(response, 512);
    const Header header = header_of(truncated);
    EXPECT_TRUE(header.tc);
    EXPECT_EQ(header.qdcount, 1);
    EXPECT_EQ(header.ancount, 0);
    EXPECT_EQ(header.arcount, 1);
    EXPECT_EQ(truncated.size(), 12u + 14u + 11u);
}

TEST(EncodeResponse, TruncatesLongTxtRecords) {
    Response response = a_response(0);
    response.answers.push_back({api_a.name, 0, TxtData::parse(std::string(600, 'x')).value()});
    EXPECT_TRUE(header_of(microdns::encode_response(response, 512)).tc);
    EXPECT_FALSE(header_of(microdns::encode_response(response)).tc);
}

namespace {

ResourceRecord test_soa() {
    return {WireName{{"test"}}, 0,
            microdns::SoaData{WireName{{"ns", "test"}}, WireName{{"hostmaster", "test"}}, 1, 3600, 600, 86400, 0}};
}

} // namespace

TEST(EncodeResponse, EncodesTheAuthoritySectionAfterTheAnswers) {
    Response response = a_response(1);
    response.authority.push_back(test_soa());
    const Bytes message = microdns::encode_response(response);
    const Header header = header_of(message);
    EXPECT_EQ(header.ancount, 1);
    EXPECT_EQ(header.nscount, 1);

    ByteReader reader(message);
    ASSERT_TRUE(microdns::decode_header(reader));
    ASSERT_TRUE(microdns::decode_question(reader));
    ASSERT_TRUE(microdns::decode_name(reader));
    ASSERT_TRUE(reader.skip(8));
    ASSERT_TRUE(reader.skip(reader.u16().value()));
    EXPECT_EQ(microdns::decode_name(reader).value(), (WireName{{"test"}}));
    EXPECT_EQ(reader.u16(), microdns::type_soa);
}

TEST(EncodeResponse, TruncationEmptiesTheAuthoritySection) {
    Response response = a_response(40);
    response.authority.push_back(test_soa());
    const Bytes truncated = microdns::encode_response(response, 512);
    const Header header = header_of(truncated);
    EXPECT_TRUE(header.tc);
    EXPECT_EQ(header.ancount, 0);
    EXPECT_EQ(header.nscount, 0);
    EXPECT_EQ(truncated.size(), 12u + 14u);
}

TEST(EncodeResponse, AnAuthorityRecordCanPushAResponseOverTheLimit) {
    Response response = a_response(0);
    response.authority.push_back(test_soa());
    const Bytes full = microdns::encode_response(response);
    EXPECT_FALSE(header_of(full).tc);
    EXPECT_TRUE(header_of(microdns::encode_response(response, full.size() - 1)).tc);
}

TEST(EncodeQuery, EncodesTheQuestionIdAndRd) {
    const Bytes message = microdns::encode_query(0x4321, api_a, true, false);
    const auto parsed = microdns::parse_query(message);
    const auto* query = std::get_if<Query>(&parsed);
    ASSERT_TRUE(query);
    EXPECT_EQ(query->header.id, 0x4321);
    EXPECT_TRUE(query->header.rd);
    EXPECT_FALSE(query->header.qr);
    EXPECT_EQ(query->question, api_a);
    EXPECT_FALSE(query->edns.has_value());
}

TEST(EncodeQuery, AddsAnOptWhenAsked) {
    const auto parsed = microdns::parse_query(microdns::encode_query(1, api_a, false, true));
    const auto* query = std::get_if<Query>(&parsed);
    ASSERT_TRUE(query);
    EXPECT_FALSE(query->header.rd);
    ASSERT_TRUE(query->edns.has_value());
    EXPECT_EQ(query->edns->udp_payload_size, microdns::edns_payload_size);
}

namespace {

// Appends one record with raw RDATA bytes, the owner compressed.
void write_record(ByteWriter& writer, NameCompressor& compressor, const WireName& owner, std::uint16_t type,
                  const Bytes& rdata) {
    compressor.encode(writer, owner);
    writer.u16(type);
    writer.u16(microdns::class_in);
    writer.u32(300);
    writer.u16(static_cast<std::uint16_t>(rdata.size()));
    writer.bytes(rdata);
}

Bytes wire(const WireName& name) {
    ByteWriter writer;
    microdns::encode_uncompressed(writer, name);
    return writer.take();
}

} // namespace

TEST(DecodeAnswers, ReturnsTheHeaderAndAnswerRecords) {
    Response response = a_response(2);
    response.aa = false;
    response.rcode = Rcode::nxdomain;
    const auto answer = microdns::decode_answers(microdns::encode_response(response));
    ASSERT_TRUE(answer.has_value()) << answer.error();
    EXPECT_EQ(answer->header.id, 0x1234);
    EXPECT_EQ(answer->header.rcode, static_cast<std::uint8_t>(Rcode::nxdomain));
    ASSERT_EQ(answer->records.size(), 2u);
    EXPECT_EQ(answer->records[0].name, api_a.name);
    EXPECT_EQ(answer->records[0].ttl, 60u);
    EXPECT_EQ(answer->records[1].data,
              (microdns::ResponseData{microdns::OpaqueData{1, microdns::class_in, {192, 0, 2, 2}}}));
}

TEST(DecodeAnswers, ExpandsCompressedNamesInRdata) {
    // A CNAME whose target and an MX whose exchange point back into the
    // question name; the expanded bytes must stand alone.
    Header header{.id = 7, .qr = true, .qdcount = 1, .ancount = 2};
    ByteWriter writer;
    NameCompressor compressor;
    microdns::encode_header(writer, header);
    microdns::encode_question(writer, compressor, api_a);
    const Bytes pointer{0xc0, 12}; // the question name
    write_record(writer, compressor, WireName{{"www", "test"}}, 5, pointer);
    write_record(writer, compressor, api_a.name, 15, {0, 10, 0xc0, 12});
    const auto answer = microdns::decode_answers(writer.data());
    ASSERT_TRUE(answer.has_value()) << answer.error();
    ASSERT_EQ(answer->records.size(), 2u);
    EXPECT_EQ(answer->records[0].name, (WireName{{"www", "test"}}));
    EXPECT_EQ(std::get<microdns::OpaqueData>(answer->records[0].data).rdata, wire(api_a.name));
    Bytes mx{0, 10};
    const Bytes name = wire(api_a.name);
    mx.insert(mx.end(), name.begin(), name.end());
    EXPECT_EQ(std::get<microdns::OpaqueData>(answer->records[1].data).rdata, mx);

    // Re-encoded in another message, the records keep their meaning.
    Response relayed;
    relayed.answers = answer->records;
    const auto again = microdns::decode_answers(microdns::encode_response(relayed));
    ASSERT_TRUE(again.has_value());
    EXPECT_EQ(again->records, answer->records);
}

TEST(DecodeAnswers, CopiesOtherRdataAsIs) {
    Header header{.qr = true, .qdcount = 1, .ancount = 1};
    ByteWriter writer;
    NameCompressor compressor;
    microdns::encode_header(writer, header);
    microdns::encode_question(writer, compressor, api_a);
    const Bytes rdata{0xc0, 12, 1, 2, 3}; // type 99: not interpreted
    write_record(writer, compressor, api_a.name, 99, rdata);
    const auto answer = microdns::decode_answers(writer.data());
    ASSERT_TRUE(answer.has_value());
    EXPECT_EQ(answer->records[0].data, (microdns::ResponseData{microdns::OpaqueData{99, microdns::class_in, rdata}}));
}

TEST(DecodeAnswers, RejectsMalformedReplies) {
    EXPECT_FALSE(microdns::decode_answers(Bytes{1, 2, 3}).has_value());

    Response response = a_response(1);
    Bytes truncated = microdns::encode_response(response);
    truncated.pop_back();
    EXPECT_FALSE(microdns::decode_answers(truncated).has_value());

    // A CNAME whose RDLENGTH covers more than its name.
    Header header{.qr = true, .qdcount = 1, .ancount = 1};
    ByteWriter writer;
    NameCompressor compressor;
    microdns::encode_header(writer, header);
    microdns::encode_question(writer, compressor, api_a);
    write_record(writer, compressor, api_a.name, 5, {0xc0, 12, 0});
    EXPECT_FALSE(microdns::decode_answers(writer.data()).has_value());
}
