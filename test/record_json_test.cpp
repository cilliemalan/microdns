#include <gtest/gtest.h>

#include <format>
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

    auto srv = parse_ok({{"name", "_http._tcp.api.test"}, {"type", "SRV"}, {"priority", 10},
                         {"weight", 60}, {"port", 8080}, {"target", "Web.Test."}});
    const auto& srv_data = std::get<SrvData>(srv.data);
    EXPECT_EQ(srv.name.str(), "_http._tcp.api.test");
    EXPECT_EQ(srv_data.priority, 10);
    EXPECT_EQ(srv_data.weight, 60);
    EXPECT_EQ(srv_data.port, 8080);
    EXPECT_EQ(srv_data.target.str(), "web.test");

    auto no_service = parse_ok({{"name", "_x._tcp.test"}, {"type", "srv"}, {"priority", 0},
                                {"weight", 0}, {"port", 0}, {"target", "."}});
    EXPECT_TRUE(std::get<SrvData>(no_service.data).target.is_null());

    auto ptr = parse_ok({{"name", "1.2.0.192.in-addr.arpa"}, {"type", "PTR"}, {"target", "Host.Test."}});
    EXPECT_EQ(std::get<PtrData>(ptr.data).target.str(), "host.test");
}

TEST(RecordFromJson, ValidatesSrvFields) {
    const json base = {{"name", "_s._tcp.test"}, {"type", "SRV"}, {"priority", 1},
                       {"weight", 2}, {"port", 3}, {"target", "t.test"}};
    for (const char* field : {"priority", "weight", "port", "target"}) {
        json missing = base;
        missing.erase(field);
        expect_error_contains(missing, std::format("'{}'", field));
    }
    for (const char* field : {"priority", "weight", "port"}) {
        for (json value : {json(-1), json(65536), json("1"), json(1.5)}) {
            json bad = base;
            bad[field] = value;
            expect_error_contains(bad, std::format("'{}'", field));
        }
        json max = base;
        max[field] = 65535;
        parse_ok(max);
    }
    json wildcard = base;
    wildcard["target"] = "*.t.test";
    expect_error_contains(wildcard, "target");
    json extra = base;
    extra["exchange"] = "m.test";
    expect_error_contains(extra, "unexpected field 'exchange'");
}

TEST(RecordFromJson, ValidatesPtrTarget) {
    expect_error_contains({{"name", "1.2.0.192.in-addr.arpa"}, {"type", "PTR"}}, "'target'");
    expect_error_contains({{"name", "x.test"}, {"type", "PTR"}, {"target", "*.y.test"}}, "target");
    parse_error({{"name", "x.test"}, {"type", "PTR"}, {"target", "."}});
    expect_error_contains({{"name", "x.test"}, {"type", "PTR"}, {"target", "y.test"}, {"port", 1}},
                          "unexpected field 'port'");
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
    parse_error({{"name", "x.test"}, {"type", "NS"}, {"address", "192.0.2.1"}});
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

    auto srv = parse_ok({{"name", "_s._tcp.test"}, {"type", "srv"}, {"priority", 1},
                         {"weight", 2}, {"port", 3}, {"target", "."}});
    srv.id = "9";
    EXPECT_EQ(record_to_json(srv), (json{{"id", "9"}, {"name", "_s._tcp.test"}, {"type", "SRV"},
                                         {"ttl", 0}, {"priority", 1}, {"weight", 2}, {"port", 3},
                                         {"target", "."}}));

    auto ptr = record_to_json(parse_ok({{"name", "1.2.0.192.in-addr.arpa"}, {"type", "ptr"}, {"target", "H.test"}}));
    EXPECT_EQ(ptr["type"], "PTR");
    EXPECT_EQ(ptr["target"], "h.test");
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

TEST(RecordFromJson, ParsesTlsa) {
    auto r = parse_ok({{"name", "_25._tcp.MX.example.test"}, {"type", "tlsa"}, {"usage", 3},
                       {"selector", 1}, {"matching_type", 1}, {"data", "0A0b0C"}});
    EXPECT_EQ(r.name.str(), "_25._tcp.mx.example.test");
    EXPECT_EQ(r.type(), RecordType::TLSA);
    const auto& tlsa = std::get<TlsaData>(r.data);
    EXPECT_EQ(tlsa.usage, 3);
    EXPECT_EQ(tlsa.selector, 1);
    EXPECT_EQ(tlsa.matching_type, 1);
    EXPECT_EQ(tlsa.data.bytes(), (std::vector<std::uint8_t>{0x0a, 0x0b, 0x0c}));
}

TEST(RecordFromJson, ValidatesTlsaFields) {
    const json base = {{"name", "_443._tcp.test"}, {"type", "TLSA"}, {"usage", 0},
                       {"selector", 0}, {"matching_type", 0}, {"data", "ab"}};
    for (const char* field : {"usage", "selector", "matching_type", "data"}) {
        json missing = base;
        missing.erase(field);
        expect_error_contains(missing, std::format("'{}'", field));
    }
    for (const char* field : {"usage", "selector", "matching_type"}) {
        for (json value : {json(-1), json(256), json("1"), json(1.5)}) {
            json bad = base;
            bad[field] = value;
            expect_error_contains(bad, std::format("'{}'", field));
        }
        json max = base;
        max[field] = 255;
        parse_ok(max);
    }
    for (json value : {json(""), json("abc"), json("xy"), json("ab cd"), json(12)}) {
        json bad = base;
        bad["data"] = value;
        auto error = parse_error(bad);
        EXPECT_TRUE(error.find("data") != std::string::npos || error.find("TLSA") != std::string::npos)
            << value.dump() << " -> " << error;
    }
    json extra = base;
    extra["target"] = "t.test";
    expect_error_contains(extra, "unexpected field 'target'");
}

TEST(RecordToJson, WritesTlsaWithLowercaseHex) {
    auto r = parse_ok({{"name", "_25._tcp.mx.test"}, {"type", "TLSA"}, {"usage", 3}, {"selector", 1},
                       {"matching_type", 2}, {"data", "DEADBEEF"}, {"ttl", 60}});
    r.id = "4";
    EXPECT_EQ(record_to_json(r), (json{{"id", "4"}, {"name", "_25._tcp.mx.test"}, {"type", "TLSA"},
                                       {"ttl", 60}, {"usage", 3}, {"selector", 1}, {"matching_type", 2},
                                       {"data", "deadbeef"}}));
}
