#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <vector>

#include "microdns/dns_header.hpp"

using microdns::ByteReader;
using microdns::ByteWriter;
using microdns::Header;
using microdns::Opcode;

TEST(DnsHeader, DecodesAStandardQuery) {
    // ID 0x1234, RD set, one question, one additional (OPT) record.
    const std::array<std::uint8_t, 12> data{0x12, 0x34, 0x01, 0x00, 0x00, 0x01,
                                            0x00, 0x00, 0x00, 0x00, 0x00, 0x01};
    ByteReader reader(data);
    auto header = microdns::decode_header(reader);
    ASSERT_TRUE(header.has_value());
    EXPECT_EQ(header->id, 0x1234);
    EXPECT_FALSE(header->qr);
    EXPECT_EQ(header->opcode, Opcode::query);
    EXPECT_FALSE(header->aa);
    EXPECT_FALSE(header->tc);
    EXPECT_TRUE(header->rd);
    EXPECT_FALSE(header->ra);
    EXPECT_EQ(header->rcode, 0);
    EXPECT_EQ(header->qdcount, 1);
    EXPECT_EQ(header->ancount, 0);
    EXPECT_EQ(header->nscount, 0);
    EXPECT_EQ(header->arcount, 1);
    EXPECT_TRUE(reader.at_end());
}

TEST(DnsHeader, DecodesEveryFlag) {
    // QR, opcode 5 (UPDATE), AA, TC, RD, RA, Z, AD, CD, RCODE 15.
    const std::array<std::uint8_t, 12> data{0xff, 0xff, 0xaf, 0xff, 0, 0, 0, 0, 0, 0, 0, 0};
    ByteReader reader(data);
    auto header = microdns::decode_header(reader);
    ASSERT_TRUE(header.has_value());
    EXPECT_EQ(header->id, 0xffff);
    EXPECT_TRUE(header->qr);
    EXPECT_EQ(header->opcode, Opcode::update);
    EXPECT_TRUE(header->aa);
    EXPECT_TRUE(header->tc);
    EXPECT_TRUE(header->rd);
    EXPECT_TRUE(header->ra);
    EXPECT_TRUE(header->z);
    EXPECT_TRUE(header->ad);
    EXPECT_TRUE(header->cd);
    EXPECT_EQ(header->rcode, 15);
}

TEST(DnsHeader, KeepsUnknownOpcodesAsRawNumbers) {
    const std::array<std::uint8_t, 12> data{0, 0, 0x78, 0, 0, 0, 0, 0, 0, 0, 0, 0};
    ByteReader reader(data);
    auto header = microdns::decode_header(reader);
    ASSERT_TRUE(header.has_value());
    EXPECT_EQ(static_cast<int>(header->opcode), 15);
}

TEST(DnsHeader, RejectsShortInput) {
    const std::array<std::uint8_t, 11> data{};
    ByteReader reader(data);
    EXPECT_EQ(microdns::decode_header(reader), std::nullopt);
    EXPECT_EQ(reader.position(), 0u);
}

TEST(DnsHeader, EncodesAResponse) {
    Header header;
    header.id = 0xbeef;
    header.qr = true;
    header.aa = true;
    header.rd = true;
    header.rcode = static_cast<std::uint8_t>(microdns::Rcode::nxdomain);
    header.qdcount = 1;
    header.arcount = 1;
    ByteWriter writer;
    microdns::encode_header(writer, header);
    EXPECT_EQ(writer.data(), (std::vector<std::uint8_t>{0xbe, 0xef, 0x85, 0x03, 0x00, 0x01,
                                                        0x00, 0x00, 0x00, 0x00, 0x00, 0x01}));
}

TEST(DnsHeader, RoundTrips) {
    Header header;
    header.id = 7;
    header.opcode = Opcode::notify;
    header.tc = true;
    header.ra = true;
    header.cd = true;
    header.rcode = 5;
    header.qdcount = 1;
    header.ancount = 300;
    header.nscount = 2;
    header.arcount = 65535;
    ByteWriter writer;
    microdns::encode_header(writer, header);
    auto bytes = writer.take();
    ASSERT_EQ(bytes.size(), Header::size);
    ByteReader reader(bytes);
    EXPECT_EQ(microdns::decode_header(reader), header);
}

TEST(DnsHeader, EncodesOnlyTheLowFourRcodeBits) {
    Header header;
    header.rcode = static_cast<std::uint8_t>(microdns::Rcode::badvers); // 16 -> 0
    ByteWriter writer;
    microdns::encode_header(writer, header);
    EXPECT_EQ(writer.data()[3], 0x00);
}
