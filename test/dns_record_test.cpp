#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "microdns/dns_record.hpp"

using microdns::ByteReader;
using microdns::ByteWriter;
using microdns::CnameData;
using microdns::DomainName;
using microdns::Ipv4Address;
using microdns::Ipv6Address;
using microdns::MxData;
using microdns::MxExchange;
using microdns::NameCompressor;
using microdns::PtrData;
using microdns::SrvData;
using microdns::SrvTarget;
using microdns::TlsaAssociation;
using microdns::TlsaData;
using microdns::RecordData;
using microdns::TxtData;
using microdns::WireName;

namespace {

using Bytes = std::vector<std::uint8_t>;

DomainName name(const std::string& text) { return DomainName::parse(text).value(); }

Bytes rdata_of(const RecordData& data) {
    ByteWriter writer;
    NameCompressor compressor;
    microdns::encode_rdata(writer, compressor, data);
    return writer.take();
}

RecordData txt(const std::string& text) { return TxtData::parse(text).value(); }

// Splits TXT RDATA back into its character strings.
std::vector<std::string> character_strings(const Bytes& rdata) {
    std::vector<std::string> strings;
    std::size_t pos = 0;
    while (pos < rdata.size()) {
        const std::size_t length = rdata[pos];
        EXPECT_LE(pos + 1 + length, rdata.size());
        strings.emplace_back(rdata.begin() + static_cast<std::ptrdiff_t>(pos + 1),
                             rdata.begin() + static_cast<std::ptrdiff_t>(pos + 1 + length));
        pos += 1 + length;
    }
    return strings;
}

} // namespace

TEST(Rdata, EncodesAnIpv4Address) {
    EXPECT_EQ(rdata_of(Ipv4Address::parse("192.0.2.1").value()), (Bytes{192, 0, 2, 1}));
}

TEST(Rdata, EncodesAnIpv6Address) {
    Bytes expected(16, 0);
    expected[0] = 0x20;
    expected[1] = 0x01;
    expected[2] = 0x0d;
    expected[3] = 0xb8;
    expected[15] = 0x01;
    EXPECT_EQ(rdata_of(Ipv6Address::parse("2001:db8::1").value()), expected);
}

TEST(Rdata, EncodesACnameTarget) {
    EXPECT_EQ(rdata_of(CnameData{name("www.test")}),
              (Bytes{3, 'w', 'w', 'w', 4, 't', 'e', 's', 't', 0}));
}

TEST(Rdata, EncodesAnMx) {
    EXPECT_EQ(rdata_of(MxData{10, MxExchange::parse("mx.test").value()}),
              (Bytes{0, 10, 2, 'm', 'x', 4, 't', 'e', 's', 't', 0}));
}

TEST(Rdata, EncodesTheNullMxAsTheRoot) {
    EXPECT_EQ(rdata_of(MxData{0, MxExchange::null()}), (Bytes{0, 0, 0}));
}

TEST(Rdata, EncodesAnSrv) {
    EXPECT_EQ(rdata_of(SrvData{1, 0x0203, 8080, SrvTarget::parse("web.test").value()}),
              (Bytes{0, 1, 2, 3, 0x1f, 0x90, 3, 'w', 'e', 'b', 4, 't', 'e', 's', 't', 0}));
}

TEST(Rdata, EncodesATlsa) {
    EXPECT_EQ(rdata_of(TlsaData{3, 1, 2, TlsaAssociation::parse_hex("DEADbeef").value()}),
              (Bytes{3, 1, 2, 0xde, 0xad, 0xbe, 0xef}));
}

TEST(Rdata, EncodesAnSrvWithNoServiceAsTheRoot) {
    EXPECT_EQ(rdata_of(SrvData{0, 0, 0, SrvTarget::null()}), (Bytes{0, 0, 0, 0, 0, 0, 0}));
}

TEST(Rdata, EncodesAPtrTarget) {
    EXPECT_EQ(rdata_of(PtrData{name("host.test")}),
              (Bytes{4, 'h', 'o', 's', 't', 4, 't', 'e', 's', 't', 0}));
}

TEST(Rdata, EncodesShortTxtAsOneCharacterString) {
    EXPECT_EQ(rdata_of(txt("hi")), (Bytes{2, 'h', 'i'}));
}

TEST(Rdata, EncodesEmptyTxtAsOneEmptyCharacterString) {
    EXPECT_EQ(rdata_of(txt("")), (Bytes{0}));
}

TEST(Rdata, KeepsTxtOfExactly255BytesInOneString) {
    const std::string text(255, 'a');
    EXPECT_EQ(character_strings(rdata_of(txt(text))), (std::vector<std::string>{text}));
}

TEST(Rdata, SplitsLongTxtInto255ByteStrings) {
    std::string text;
    for (int i = 0; i < 600; ++i) {
        text += static_cast<char>('a' + i % 26);
    }
    const auto strings = character_strings(rdata_of(txt(text)));
    ASSERT_EQ(strings.size(), 3U);
    EXPECT_EQ(strings[0], text.substr(0, 255));
    EXPECT_EQ(strings[1], text.substr(255, 255));
    EXPECT_EQ(strings[2], text.substr(510));
}

TEST(Rdata, SplitsMaximumTxt) {
    const std::string text(TxtData::max_length, 'x');
    const auto strings = character_strings(rdata_of(txt(text)));
    ASSERT_EQ(strings.size(), 17U);
    EXPECT_EQ(strings.back().size(), 4096U - 16U * 255U);
}

TEST(ResourceRecord, EncodesHeaderFieldsAndRdataLength) {
    ByteWriter writer;
    NameCompressor compressor;
    microdns::encode_resource_record(writer, compressor, WireName{{"a", "test"}}, 300,
                                     Ipv4Address::parse("10.0.0.1").value());
    const Bytes expected{1,   'a', 4, 't', 'e', 's', 't', 0, // owner
                         0,   1,                             // type A
                         0,   1,                             // class IN
                         0,   0,   1, 44,                    // TTL 300
                         0,   4,                             // RDLENGTH
                         10,  0,   0, 1};
    EXPECT_EQ(writer.data(), expected);
}

TEST(ResourceRecord, EchoesTheOwnerNameCase) {
    ByteWriter writer;
    NameCompressor compressor;
    microdns::encode_resource_record(writer, compressor, WireName{{"WwW", "Test"}}, 0,
                                     Ipv4Address::parse("10.0.0.1").value());
    ByteReader reader(writer.data());
    EXPECT_EQ(microdns::decode_name(reader).value(), (WireName{{"WwW", "Test"}}));
}

TEST(ResourceRecord, CompressesRdataNamesAndCountsThemInRdLength) {
    ByteWriter writer;
    NameCompressor compressor;
    const WireName owner{{"alias", "test"}};
    microdns::encode_resource_record(writer, compressor, owner, 60, CnameData{name("target.test")});

    ByteReader reader(writer.data());
    ASSERT_EQ(microdns::decode_name(reader).value(), owner);
    EXPECT_EQ(reader.u16(), 5);  // CNAME
    EXPECT_EQ(reader.u16(), 1);  // IN
    EXPECT_EQ(reader.u32(), 60U);
    const auto rdlength = reader.u16();
    ASSERT_TRUE(rdlength.has_value());
    // "target" label (7 bytes) plus a 2-byte pointer to "test".
    EXPECT_EQ(*rdlength, 9);
    EXPECT_EQ(reader.remaining(), *rdlength);
    EXPECT_EQ(microdns::decode_name(reader).value(), (WireName{{"target", "test"}}));
    EXPECT_TRUE(reader.at_end());
}

TEST(ResourceRecord, EncodesMxWithType15) {
    ByteWriter writer;
    NameCompressor compressor;
    microdns::encode_resource_record(writer, compressor, WireName{{"test"}}, 0,
                                     MxData{5, MxExchange::parse("mail.test").value()});
    ByteReader reader(writer.data());
    ASSERT_TRUE(microdns::decode_name(reader).has_value());
    EXPECT_EQ(reader.u16(), 15);
    reader.skip(6);
    EXPECT_EQ(reader.u16(), 9); // preference (2) + "mail" (5) + pointer (2)
    EXPECT_EQ(reader.u16(), 5);
    EXPECT_EQ(microdns::decode_name(reader).value(), (WireName{{"mail", "test"}}));
}

TEST(ResourceRecord, NeverCompressesTheSrvTarget) {
    ByteWriter writer;
    NameCompressor compressor;
    // The owner name already holds "web.test", which a compressed target would point to.
    microdns::encode_resource_record(writer, compressor, WireName{{"_http", "_tcp", "web", "test"}}, 0,
                                     SrvData{1, 2, 3, SrvTarget::parse("web.test").value()});
    ByteReader reader(writer.data());
    ASSERT_TRUE(microdns::decode_name(reader).has_value());
    EXPECT_EQ(reader.u16(), 33);
    reader.skip(6);
    EXPECT_EQ(reader.u16(), 6 + 10); // three numbers + uncompressed "web.test"
    reader.skip(6);
    EXPECT_EQ(microdns::decode_name(reader).value(), (WireName{{"web", "test"}}));
    EXPECT_TRUE(reader.at_end());
}

TEST(ResourceRecord, CompressesThePtrTarget) {
    ByteWriter writer;
    NameCompressor compressor;
    microdns::encode_resource_record(writer, compressor, WireName{{"1", "2", "0", "192", "in-addr", "arpa"}}, 0,
                                     PtrData{name("host.in-addr.arpa")});
    ByteReader reader(writer.data());
    ASSERT_TRUE(microdns::decode_name(reader).has_value());
    EXPECT_EQ(reader.u16(), 12);
    reader.skip(6);
    EXPECT_EQ(reader.u16(), 5 + 2); // "host" label + pointer to "in-addr.arpa"
    EXPECT_EQ(microdns::decode_name(reader).value(), (WireName{{"host", "in-addr", "arpa"}}));
    EXPECT_TRUE(reader.at_end());
}

TEST(ResourceRecord, EncodesASynthesizedSoa) {
    ByteWriter writer;
    NameCompressor compressor;
    const microdns::SoaData soa{.mname = WireName{{"ns", "test"}},
                                .rname = WireName{{"hostmaster", "test"}},
                                .serial = 1,
                                .refresh = 3600,
                                .retry = 600,
                                .expire = 86400,
                                .minimum = 0};
    microdns::encode_resource_record(writer, compressor, WireName{{"test"}}, 0, soa);
    ByteReader reader(writer.data());
    EXPECT_EQ(microdns::decode_name(reader).value(), (WireName{{"test"}}));
    EXPECT_EQ(reader.u16(), microdns::type_soa);
    EXPECT_EQ(reader.u16(), 1);
    EXPECT_EQ(reader.u32(), 0u);
    // "ns" + pointer, "hostmaster" + pointer, five 32-bit numbers.
    EXPECT_EQ(reader.u16(), 3 + 2 + 11 + 2 + 20);
    EXPECT_EQ(microdns::decode_name(reader).value(), (WireName{{"ns", "test"}}));
    EXPECT_EQ(microdns::decode_name(reader).value(), (WireName{{"hostmaster", "test"}}));
    EXPECT_EQ(reader.u32(), 1u);
    EXPECT_EQ(reader.u32(), 3600u);
    EXPECT_EQ(reader.u32(), 600u);
    EXPECT_EQ(reader.u32(), 86400u);
    EXPECT_EQ(reader.u32(), 0u);
    EXPECT_TRUE(reader.at_end());
}
