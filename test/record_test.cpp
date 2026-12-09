#include <gtest/gtest.h>

#include <string>

#include "microdns/record.hpp"

using namespace microdns;

namespace {

template <typename T>
T ok(std::expected<T, std::string> result) {
    EXPECT_TRUE(result.has_value()) << result.error();
    return std::move(*result);
}

DomainName name(std::string_view text) { return ok(DomainName::parse(text)); }

Record a_record(std::string_view n, std::string_view address, std::optional<std::string> owner = {}) {
    Record r{.id = {}, .name = name(n), .ttl = 0, .owner = {}, .data = ok(Ipv4Address::parse(address))};
    if (owner) {
        r.owner = ok(Owner::parse(*owner));
    }
    return r;
}

} // namespace

TEST(Ipv4Address, ParsesDottedQuad) {
    auto address = ok(Ipv4Address::parse("192.0.2.10"));
    EXPECT_EQ(address.bytes(), (std::array<std::uint8_t, 4>{192, 0, 2, 10}));
    EXPECT_EQ(address.str(), "192.0.2.10");
    EXPECT_EQ(ok(Ipv4Address::parse("0.0.0.0")).str(), "0.0.0.0");
    EXPECT_EQ(ok(Ipv4Address::parse("255.255.255.255")).str(), "255.255.255.255");
}

TEST(Ipv4Address, RejectsOtherForms) {
    for (std::string_view text : {"", "1.2.3", "1.2.3.4.5", "256.0.0.1", "1.2.3.4 ", " 1.2.3.4",
                                  "01.2.3.4", "1.2.3.x", "::1", "0x7f.0.0.1"}) {
        auto parsed = Ipv4Address::parse(text);
        EXPECT_FALSE(parsed.has_value()) << text;
    }
    EXPECT_FALSE(Ipv4Address::parse(std::string_view("1.2.3.4\0", 8)).has_value());
    EXPECT_NE(Ipv4Address::parse("1.2.3").error().find("'1.2.3'"), std::string::npos);
}

TEST(Ipv6Address, FormatsCanonically) {
    EXPECT_EQ(ok(Ipv6Address::parse("2001:0DB8:0000:0000:0000:0000:0000:0001")).str(), "2001:db8::1");
    EXPECT_EQ(ok(Ipv6Address::parse("::1")).str(), "::1");
    EXPECT_EQ(ok(Ipv6Address::parse("::")).str(), "::");
    EXPECT_EQ(ok(Ipv6Address::parse("2001:db8:0:0:1:0:0:1")).str(), "2001:db8::1:0:0:1");
    EXPECT_EQ(ok(Ipv6Address::parse("fe80::")).str(), "fe80::");
}

TEST(Ipv6Address, KeepsBytes) {
    auto address = ok(Ipv6Address::parse("2001:db8::ff"));
    std::array<std::uint8_t, 16> expected{0x20, 0x01, 0x0d, 0xb8};
    expected[15] = 0xff;
    EXPECT_EQ(address.bytes(), expected);
}

TEST(Ipv6Address, RejectsInvalidText) {
    for (std::string_view text : {"", "1.2.3.4", "2001:db8::1::2", "12345::", "g::1", "::1 ",
                                  "1:2:3:4:5:6:7:8:9"}) {
        EXPECT_FALSE(Ipv6Address::parse(text).has_value()) << text;
    }
}

TEST(TxtData, AcceptsUpTo4096Bytes) {
    EXPECT_EQ(ok(TxtData::parse("")).text(), "");
    EXPECT_EQ(ok(TxtData::parse("v=spf1 -all")).text(), "v=spf1 -all");
    EXPECT_EQ(ok(TxtData::parse(std::string(4096, 'x'))).text().size(), 4096u);
    auto too_long = TxtData::parse(std::string(4097, 'x'));
    ASSERT_FALSE(too_long.has_value());
    EXPECT_NE(too_long.error().find("4097"), std::string::npos);
}

TEST(TxtData, RequiresUtf8) {
    EXPECT_TRUE(TxtData::parse("caf\xc3\xa9 \xf0\x9f\x98\x80").has_value());
    EXPECT_FALSE(TxtData::parse("\xff").has_value());
    EXPECT_FALSE(TxtData::parse("\xc3").has_value());         // truncated
    EXPECT_FALSE(TxtData::parse("\xc0\xaf").has_value());     // overlong
    EXPECT_FALSE(TxtData::parse("\xed\xa0\x80").has_value()); // surrogate
}

TEST(RecordData, DeterminesType) {
    EXPECT_EQ(record_type_of(ok(Ipv4Address::parse("1.2.3.4"))), RecordType::A);
    EXPECT_EQ(record_type_of(ok(Ipv6Address::parse("::1"))), RecordType::AAAA);
    EXPECT_EQ(record_type_of(CnameData{name("x.test")}), RecordType::CNAME);
    EXPECT_EQ(record_type_of(MxData{10, ok(MxExchange::parse("mail.test"))}), RecordType::MX);
    EXPECT_EQ(record_type_of(ok(TxtData::parse("hi"))), RecordType::TXT);
    EXPECT_EQ(record_type_of(SrvData{1, 2, 3, ok(SrvTarget::parse("t.test"))}), RecordType::SRV);
    EXPECT_EQ(record_type_of(PtrData{name("x.test")}), RecordType::PTR);
    EXPECT_EQ(record_type_of(TlsaData{3, 1, 1, ok(TlsaAssociation::parse_hex("ab"))}), RecordType::TLSA);
}

TEST(Ttl, AcceptsRange) {
    EXPECT_EQ(parse_ttl(0), 0u);
    EXPECT_EQ(parse_ttl(300), 300u);
    EXPECT_EQ(parse_ttl(2147483647), 2147483647u);
    EXPECT_FALSE(parse_ttl(-1).has_value());
    EXPECT_FALSE(parse_ttl(2147483648).has_value());
}

TEST(Owner, AcceptsOneTo255Characters) {
    EXPECT_EQ(ok(Owner::parse("ci-run-42")).str(), "ci-run-42");
    EXPECT_TRUE(Owner::parse(std::string(255, 'o')).has_value());
    EXPECT_FALSE(Owner::parse(std::string(256, 'o')).has_value());
    EXPECT_FALSE(Owner::parse("").has_value());
    // Counted in characters, not bytes: 255 two-byte characters fit.
    std::string accented;
    for (int i = 0; i < 255; ++i) {
        accented += "\xc3\xa9";
    }
    EXPECT_TRUE(Owner::parse(accented).has_value());
    EXPECT_FALSE(Owner::parse(accented + "\xc3\xa9").has_value());
    EXPECT_FALSE(Owner::parse("\xff").has_value());
}

TEST(Record, DefaultsTtlToZero) {
    Record r{.id = {}, .name = name("api.test"), .owner = {}, .data = ok(Ipv4Address::parse("1.2.3.4"))};
    EXPECT_EQ(r.ttl, 0u);
    EXPECT_FALSE(r.owner.has_value());
    EXPECT_EQ(r.type(), RecordType::A);
}

TEST(Record, DuplicatesIgnoreTtlAndId) {
    Record a = a_record("api.test", "1.2.3.4", "alice");
    Record b = a_record("API.test.", "1.2.3.4", "alice");
    a.id = "1";
    a.ttl = 60;
    b.id = "2";
    b.ttl = 300;
    EXPECT_TRUE(is_duplicate(a, b));
}

TEST(Record, DuplicatesCompareOwnerNameAndData) {
    Record base = a_record("api.test", "1.2.3.4", "alice");
    EXPECT_FALSE(is_duplicate(base, a_record("api.test", "1.2.3.4", "bob")));
    EXPECT_FALSE(is_duplicate(base, a_record("api.test", "1.2.3.4")));
    EXPECT_FALSE(is_duplicate(base, a_record("www.test", "1.2.3.4", "alice")));
    EXPECT_FALSE(is_duplicate(base, a_record("api.test", "1.2.3.5", "alice")));
    EXPECT_TRUE(is_duplicate(a_record("api.test", "1.2.3.4"), a_record("api.test", "1.2.3.4")));
}

TEST(Record, DuplicatesCompareType) {
    Record mx{.id = {}, .name = name("x.test"), .ttl = 0, .owner = {}, .data = MxData{10, ok(MxExchange::parse("mail.test"))}};
    Record mx_other_pref{.id = {}, .name = name("x.test"), .ttl = 0, .owner = {}, .data = MxData{20, ok(MxExchange::parse("mail.test"))}};
    Record cname{.id = {}, .name = name("x.test"), .ttl = 0, .owner = {}, .data = CnameData{name("mail.test")}};
    EXPECT_FALSE(is_duplicate(mx, mx_other_pref));
    EXPECT_FALSE(is_duplicate(mx, cname));
    Record v6a{.id = {}, .name = name("x.test"), .ttl = 0, .owner = {}, .data = ok(Ipv6Address::parse("2001:db8::1"))};
    Record v6b{.id = {}, .name = name("x.test"), .ttl = 0, .owner = {}, .data = ok(Ipv6Address::parse("2001:DB8:0::0:1"))};
    EXPECT_TRUE(is_duplicate(v6a, v6b));
}

TEST(TlsaAssociation, ParsesHexInEitherCaseAndPrintsLowercase) {
    auto data = ok(TlsaAssociation::parse_hex("00aBcDeF09"));
    EXPECT_EQ(data.bytes(), (std::vector<std::uint8_t>{0x00, 0xab, 0xcd, 0xef, 0x09}));
    EXPECT_EQ(data.hex(), "00abcdef09");
    EXPECT_EQ(ok(TlsaAssociation::parse_hex("ABCDEF")), ok(TlsaAssociation::parse_hex("abcdef")));
}

TEST(TlsaAssociation, RejectsBadHex) {
    for (const char* text : {"", "a", "abc", "zz", "0x00", "ab cd", "ab\n", "-1"}) {
        EXPECT_FALSE(TlsaAssociation::parse_hex(text).has_value()) << text;
    }
}

TEST(TlsaAssociation, LimitsTheLength) {
    EXPECT_TRUE(TlsaAssociation::parse_hex(std::string(8192, 'f')).has_value());
    auto too_long = TlsaAssociation::parse_hex(std::string(8194, 'f'));
    ASSERT_FALSE(too_long.has_value());
    EXPECT_NE(too_long.error().find("4097 bytes"), std::string::npos);

    std::vector<std::uint8_t> bytes(4096, 1);
    EXPECT_TRUE(TlsaAssociation::from_bytes(bytes).has_value());
    bytes.push_back(1);
    EXPECT_FALSE(TlsaAssociation::from_bytes(bytes).has_value());
    EXPECT_FALSE(TlsaAssociation::from_bytes({}).has_value());
}

TEST(Duplicates, TlsaComparesBytesNotHexCase) {
    auto tlsa = [](std::string_view hex, std::uint8_t usage = 3) {
        return Record{.id = {}, .name = name("_25._tcp.mx.test"), .ttl = 0, .owner = {},
                      .data = TlsaData{usage, 1, 1, ok(TlsaAssociation::parse_hex(hex))}};
    };
    EXPECT_TRUE(is_duplicate(tlsa("ABCD"), tlsa("abcd")));
    EXPECT_FALSE(is_duplicate(tlsa("abcd"), tlsa("abce")));
    EXPECT_FALSE(is_duplicate(tlsa("abcd"), tlsa("abcd", 2)));
}
