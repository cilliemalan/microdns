#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "microdns/dns_question.hpp"

using microdns::ByteReader;
using microdns::ByteWriter;
using microdns::NameCompressor;
using microdns::Question;
using microdns::WireName;

using Bytes = std::vector<std::uint8_t>;

TEST(DnsQuestion, DecodesAQuestion) {
    const Bytes data{3, 'a', 'p', 'i', 4, 't', 'e', 's', 't', 0, 0x00, 0x1c, 0x00, 0x01};
    ByteReader reader(data);
    auto question = microdns::decode_question(reader);
    ASSERT_TRUE(question.has_value()) << question.error();
    EXPECT_EQ(question->name, (WireName{{"api", "test"}}));
    EXPECT_EQ(question->type, 28);
    EXPECT_EQ(question->qclass, microdns::class_in);
    EXPECT_TRUE(reader.at_end());
}

TEST(DnsQuestion, KeepsUnknownTypesAndClasses) {
    const Bytes data{1, 'x', 0, 0xfe, 0xdc, 0x00, 0x03};
    ByteReader reader(data);
    auto question = microdns::decode_question(reader);
    ASSERT_TRUE(question.has_value());
    EXPECT_EQ(question->type, 0xfedc);
    EXPECT_EQ(question->qclass, 3);
}

TEST(DnsQuestion, RejectsTruncatedQuestions) {
    for (const Bytes& data : {Bytes{1, 'x'}, Bytes{1, 'x', 0}, Bytes{1, 'x', 0, 0, 1, 0}}) {
        ByteReader reader(data);
        EXPECT_FALSE(microdns::decode_question(reader).has_value());
    }
}

TEST(DnsQuestion, EncodesAndRoundTrips) {
    const Question question{WireName{{"Api", "test"}}, microdns::qtype_any, microdns::class_in};
    ByteWriter writer;
    NameCompressor compressor;
    microdns::encode_question(writer, compressor, question);
    EXPECT_EQ(writer.data(), (Bytes{3, 'A', 'p', 'i', 4, 't', 'e', 's', 't', 0, 0x00, 0xff, 0x00, 0x01}));

    ByteReader reader(writer.data());
    auto decoded = microdns::decode_question(reader);
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(*decoded, question);
}
