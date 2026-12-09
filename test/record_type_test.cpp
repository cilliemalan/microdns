#include <gtest/gtest.h>

#include "microdns/record_type.hpp"

using microdns::RecordType;

TEST(RecordType, ParsesCaseInsensitively) {
    EXPECT_EQ(microdns::parse_record_type("A"), RecordType::A);
    EXPECT_EQ(microdns::parse_record_type("aaaa"), RecordType::AAAA);
    EXPECT_EQ(microdns::parse_record_type("Cname"), RecordType::CNAME);
    EXPECT_EQ(microdns::parse_record_type("txt"), RecordType::TXT);
    EXPECT_EQ(microdns::parse_record_type("mX"), RecordType::MX);
    EXPECT_EQ(microdns::parse_record_type("srv"), RecordType::SRV);
    EXPECT_EQ(microdns::parse_record_type("Ptr"), RecordType::PTR);
    EXPECT_EQ(microdns::parse_record_type("tlsa"), RecordType::TLSA);
}

TEST(RecordType, RejectsUnsupportedTypes) {
    for (const char* text : {"", "NS", "SOA", "AA", "A ", " A", "ANY", "PTRX"}) {
        auto parsed = microdns::parse_record_type(text);
        ASSERT_FALSE(parsed.has_value()) << text;
        EXPECT_NE(parsed.error().find("unsupported record type"), std::string::npos);
    }
}

TEST(RecordType, FormatsUppercase) {
    EXPECT_EQ(microdns::to_string(RecordType::A), "A");
    EXPECT_EQ(microdns::to_string(RecordType::AAAA), "AAAA");
    EXPECT_EQ(microdns::to_string(RecordType::CNAME), "CNAME");
    EXPECT_EQ(microdns::to_string(RecordType::TXT), "TXT");
    EXPECT_EQ(microdns::to_string(RecordType::MX), "MX");
    EXPECT_EQ(microdns::to_string(RecordType::SRV), "SRV");
    EXPECT_EQ(microdns::to_string(RecordType::PTR), "PTR");
    EXPECT_EQ(microdns::to_string(RecordType::TLSA), "TLSA");
}

TEST(RecordType, HasDnsTypeCodes) {
    EXPECT_EQ(microdns::type_code(RecordType::A), 1);
    EXPECT_EQ(microdns::type_code(RecordType::CNAME), 5);
    EXPECT_EQ(microdns::type_code(RecordType::MX), 15);
    EXPECT_EQ(microdns::type_code(RecordType::TXT), 16);
    EXPECT_EQ(microdns::type_code(RecordType::AAAA), 28);
    EXPECT_EQ(microdns::type_code(RecordType::PTR), 12);
    EXPECT_EQ(microdns::type_code(RecordType::SRV), 33);
    EXPECT_EQ(microdns::type_code(RecordType::TLSA), 52);
}

TEST(RecordType, MapsCodesBack) {
    EXPECT_EQ(microdns::record_type_from_code(28), RecordType::AAAA);
    EXPECT_EQ(microdns::record_type_from_code(15), RecordType::MX);
    EXPECT_EQ(microdns::record_type_from_code(12), RecordType::PTR);
    EXPECT_EQ(microdns::record_type_from_code(33), RecordType::SRV);
    EXPECT_EQ(microdns::record_type_from_code(52), RecordType::TLSA);
    EXPECT_EQ(microdns::record_type_from_code(2), std::nullopt);   // NS
    EXPECT_EQ(microdns::record_type_from_code(255), std::nullopt); // ANY
}
