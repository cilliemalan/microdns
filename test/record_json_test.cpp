#include <gtest/gtest.h>

#include <string>

#include "microdns/record_json.hpp"

using namespace microdns;
using nlohmann::json;

namespace {

Record parse_ok(const json& input) {
    auto result = record_from_json(input);
    EXPECT_TRUE(result.has_value()) << input.dump() << ": " << result.error();
    return std::move(*result);
}

std::string parse_error(const json& input) {
    auto result = record_from_json(input);
    EXPECT_FALSE(result.has_value()) << input.dump();
    return result ? std::string() : result.error();
}

void expect_error_contains(const json& input, std::string_view fragment) {
    auto error = parse_error(input);
    EXPECT_NE(error.find(fragment), std::string::npos) << input.dump() << " -> " << error;
}

} // namespace

TEST(RecordFromJson, ParsesARecord) {
    auto r = parse_ok({{"name", "API.Test."}, {"type", "a"}, {"address", "192.0.2.1"}});
    EXPECT_EQ(r.name.str(), "api.test");
    EXPECT_EQ(r.type(), RecordType::A);
    EXPECT_EQ(r.ttl, 0u);
    EXPECT_FALSE(r.owner.has_value());
    EXPECT_EQ(std::get<Ipv4Address>(r.data).str(), "192.0.2.1");
    EXPECT_TRUE(r.id.empty());
}

TEST(RecordFromJson, ParsesEveryType) {
    auto aaaa = parse_ok({{"name", "x.test"}, {"type", "AAAA"}, {"address", "2001:DB8:0::1"}});
    EXPECT_EQ(std::get<Ipv6Address>(aaaa.data).str(), "2001:db8::1");

    auto cname = parse_ok({{"name", "*.x.test"}, {"type", "CNAME"}, {"target", "Y.test."}});
    EXPECT_EQ(std::get<CnameData>(cname.data).target.str(), "y.test");

    auto mx = parse_ok({{"name", "x.test"}, {"type", "MX"}, {"preference", 10}, {"exchange", "mail.test"}});
    EXPECT_EQ(std::get<MxData>(mx.data).preference, 10);
    EXPECT_EQ(std::get<MxData>(mx.data).exchange.str(), "mail.test");

    auto null_mx = parse_ok({{"name", "x.test"}, {"type", "mx"}, {"preference", 0}, {"exchange", "."}});
    EXPECT_TRUE(std::get<MxData>(null_mx.data).exchange.is_null());

    auto txt = parse_ok({{"name", "x.test"}, {"type", "TXT"}, {"text", "v=spf1 -all"}});
    EXPECT_EQ(std::get<TxtData>(txt.data).text(), "v=spf1 -all");
}

TEST(RecordFromJson, ReadsOptionalFieldsAndIgnoresId) {
    auto r = parse_ok({{"id", "42"}, {"name", "x.test"}, {"type", "A"}, {"address", "192.0.2.1"},
                       {"ttl", 300}, {"owner", "tests"}});
    EXPECT_TRUE(r.id.empty());
    EXPECT_EQ(r.ttl, 300u);
    ASSERT_TRUE(r.owner.has_value());
    EXPECT_EQ(r.owner->str(), "tests");

    auto null_owner = parse_ok({{"name", "x.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"owner", nullptr}});
    EXPECT_FALSE(null_owner.owner.has_value());

    EXPECT_EQ(parse_ok({{"name", "x.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"ttl", 2147483647}}).ttl,
              2147483647u);
}

TEST(RecordFromJson, RejectsNonObjects) {
    expect_error_contains(json::array(), "object");
    expect_error_contains("A", "object");
    expect_error_contains(nullptr, "object");
}

TEST(RecordFromJson, RejectsMissingFields) {
    expect_error_contains({{"type", "A"}, {"address", "192.0.2.1"}}, "'name'");
    expect_error_contains({{"name", "x.test"}, {"address", "192.0.2.1"}}, "'type'");
    expect_error_contains({{"name", "x.test"}, {"type", "A"}}, "'address'");
    expect_error_contains({{"name", "x.test"}, {"type", "CNAME"}}, "'target'");
    expect_error_contains({{"name", "x.test"}, {"type", "MX"}, {"exchange", "m.test"}}, "'preference'");
    expect_error_contains({{"name", "x.test"}, {"type", "MX"}, {"preference", 1}}, "'exchange'");
    expect_error_contains({{"name", "x.test"}, {"type", "TXT"}}, "'text'");
}

TEST(RecordFromJson, RejectsExtraFields) {
    expect_error_contains({{"name", "x.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"text", "hi"}},
                          "'text'");
    expect_error_contains({{"name", "x.test"}, {"type", "CNAME"}, {"target", "y.test"}, {"address", "192.0.2.1"}},
                          "'address'");
    expect_error_contains({{"name", "x.test"}, {"type", "TXT"}, {"text", "hi"}, {"colour", "red"}}, "'colour'");
}

TEST(RecordFromJson, RejectsWronglyTypedFields) {
    expect_error_contains({{"name", 5}, {"type", "A"}, {"address", "192.0.2.1"}}, "'name'");
    expect_error_contains({{"name", "x.test"}, {"type", true}, {"address", "192.0.2.1"}}, "'type'");
    expect_error_contains({{"name", "x.test"}, {"type", "A"}, {"address", json::array()}}, "'address'");
    expect_error_contains({{"name", "x.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"ttl", "60"}}, "'ttl'");
    expect_error_contains({{"name", "x.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"ttl", 1.5}}, "'ttl'");
    expect_error_contains({{"name", "x.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"ttl", nullptr}}, "'ttl'");
    expect_error_contains({{"name", "x.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"owner", 7}}, "'owner'");
    expect_error_contains({{"name", "x.test"}, {"type", "MX"}, {"preference", "10"}, {"exchange", "m.test"}},
                          "'preference'");
    expect_error_contains({{"name", "x.test"}, {"type", "TXT"}, {"text", 1}}, "'text'");
}

TEST(RecordFromJson, RejectsOutOfRangeNumbers) {
    for (json ttl : {json(-1), json(2147483648), json(18446744073709551615ull)}) {
        expect_error_contains({{"name", "x.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"ttl", ttl}}, "'ttl'");
    }
    for (json preference : {json(-1), json(65536)}) {
        expect_error_contains({{"name", "x.test"}, {"type", "MX"}, {"preference", preference}, {"exchange", "m.test"}},
                              "'preference'");
    }
    EXPECT_EQ(std::get<MxData>(parse_ok({{"name", "x.test"}, {"type", "MX"}, {"preference", 65535},
                                         {"exchange", "m.test"}})
                                   .data)
                  .preference,
              65535);
}

TEST(RecordFromJson, RejectsInvalidValues) {
    expect_error_contains({{"name", "bad name"}, {"type", "A"}, {"address", "192.0.2.1"}}, "name");
    parse_error({{"name", "x.test"}, {"type", "SRV"}, {"address", "192.0.2.1"}});
    parse_error({{"name", "x.test"}, {"type", "A"}, {"address", "::1"}});
    parse_error({{"name", "x.test"}, {"type", "AAAA"}, {"address", "192.0.2.1"}});
    expect_error_contains({{"name", "x.test"}, {"type", "CNAME"}, {"target", "*.y.test"}}, "target");
    expect_error_contains({{"name", "x.test"}, {"type", "MX"}, {"preference", 1}, {"exchange", "*.m.test"}},
                          "exchange");
    parse_error({{"name", "x.test"}, {"type", "CNAME"}, {"target", "."}});
    parse_error({{"name", "x.test"}, {"type", "TXT"}, {"text", std::string(4097, 'x')}});
    parse_error({{"name", "x.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"owner", ""}});
    parse_error({{"name", "x.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"owner", std::string(256, 'o')}});
}

TEST(RecordToJson, FormatsEachType) {
    auto a = parse_ok({{"name", "API.test"}, {"type", "a"}, {"address", "192.0.2.1"}, {"ttl", 60}});
    a.id = "7";
    EXPECT_EQ(record_to_json(a),
              (json{{"id", "7"}, {"name", "api.test"}, {"type", "A"}, {"ttl", 60}, {"address", "192.0.2.1"}}));

    auto aaaa = parse_ok({{"name", "x.test"}, {"type", "aaaa"}, {"address", "2001:0db8::0001"}, {"owner", "me"}});
    aaaa.id = "8";
    EXPECT_EQ(record_to_json(aaaa), (json{{"id", "8"}, {"name", "x.test"}, {"type", "AAAA"}, {"ttl", 0},
                                          {"owner", "me"}, {"address", "2001:db8::1"}}));

    auto cname = record_to_json(parse_ok({{"name", "x.test"}, {"type", "cname"}, {"target", "Y.Test."}}));
    EXPECT_EQ(cname["type"], "CNAME");
    EXPECT_EQ(cname["target"], "y.test");

    auto mx = record_to_json(parse_ok({{"name", "x.test"}, {"type", "MX"}, {"preference", 5}, {"exchange", "."}}));
    EXPECT_EQ(mx["preference"], 5);
    EXPECT_EQ(mx["exchange"], ".");

    auto long_text = std::string(600, 't');
    auto txt = record_to_json(parse_ok({{"name", "x.test"}, {"type", "TXT"}, {"text", long_text}}));
    EXPECT_EQ(txt["text"], long_text);
}

TEST(RecordToJson, OmitsAbsentOwner) {
    auto j = record_to_json(parse_ok({{"name", "x.test"}, {"type", "A"}, {"address", "192.0.2.1"}, {"owner", nullptr}}));
    EXPECT_FALSE(j.contains("owner"));
}

TEST(RecordToJson, RoundTrips) {
    json input = {{"name", "x.test"}, {"type", "MX"}, {"preference", 10}, {"exchange", "m.test"},
                  {"ttl", 30}, {"owner", "o"}};
    auto first = parse_ok(input);
    auto second = parse_ok(record_to_json(first));
    EXPECT_TRUE(is_duplicate(first, second));
    EXPECT_EQ(second.ttl, 30u);
}
