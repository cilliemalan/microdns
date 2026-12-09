#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "microdns/cache_json.hpp"
#include "microdns/dns_question.hpp"
#include "microdns/wire_bytes.hpp"

using namespace microdns;
using nlohmann::json;

namespace {

using Bytes = std::vector<std::uint8_t>;

const WireName www{{"WWW", "Example", "com"}};

ResourceRecord opaque(std::uint16_t type, Bytes rdata, const WireName& owner = www,
                      std::uint16_t rrclass = class_in) {
    return ResourceRecord{owner, 300, OpaqueData{type, rrclass, std::move(rdata)}};
}

Bytes name_bytes(const WireName& name) {
    ByteWriter writer;
    encode_uncompressed(writer, name);
    return writer.take();
}

Bytes concat(Bytes a, const Bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

} // namespace

TEST(CachedRecordJson, AUsesRecordsFields) {
    EXPECT_EQ(cached_record_to_json(opaque(1, {93, 184, 215, 14})),
              (json{{"name", "www.example.com"}, {"type", "A"}, {"ttl", 300}, {"address", "93.184.215.14"}}));
}

TEST(CachedRecordJson, AaaaIsCanonical) {
    Bytes rdata(16, 0);
    rdata[0] = 0x20;
    rdata[1] = 0x01;
    rdata[2] = 0x0d;
    rdata[3] = 0xb8;
    rdata[15] = 1;
    EXPECT_EQ(cached_record_to_json(opaque(28, rdata))["address"], "2001:db8::1");
}

TEST(CachedRecordJson, CnameAndPtrTargetsAreLowercased) {
    const WireName target{{"CDN", "example", "net"}};
    auto cname = cached_record_to_json(opaque(5, name_bytes(target)));
    EXPECT_EQ(cname, (json{{"name", "www.example.com"}, {"type", "CNAME"}, {"ttl", 300}, {"target", "cdn.example.net"}}));
    EXPECT_EQ(cached_record_to_json(opaque(12, name_bytes(target)))["target"], "cdn.example.net");
}

TEST(CachedRecordJson, MxAndSrvIncludingTheRoot) {
    Bytes mx = concat({0, 10}, name_bytes(WireName{{"mail", "example", "com"}}));
    EXPECT_EQ(cached_record_to_json(opaque(15, mx)),
              (json{{"name", "www.example.com"}, {"type", "MX"}, {"ttl", 300}, {"preference", 10},
                    {"exchange", "mail.example.com"}}));
    EXPECT_EQ(cached_record_to_json(opaque(15, {0, 0, 0}))["exchange"], ".");

    Bytes srv = concat({0, 1, 0, 2, 0x01, 0xbb}, name_bytes(WireName{{"sip", "example", "com"}}));
    EXPECT_EQ(cached_record_to_json(opaque(33, srv)),
              (json{{"name", "www.example.com"}, {"type", "SRV"}, {"ttl", 300}, {"priority", 1},
                    {"weight", 2}, {"port", 443}, {"target", "sip.example.com"}}));
}

TEST(CachedRecordJson, TlsaUsesRecordsFields) {
    EXPECT_EQ(cached_record_to_json(opaque(52, {3, 1, 1, 0xAB, 0x0C})),
              (json{{"name", "www.example.com"}, {"type", "TLSA"}, {"ttl", 300}, {"usage", 3},
                    {"selector", 1}, {"matching_type", 1}, {"data", "ab0c"}}));
    // No association data, or too much of it.
    EXPECT_EQ(cached_record_to_json(opaque(52, {3, 1, 1}))["data"], "\\# 3 030101");
    EXPECT_TRUE(cached_record_to_json(opaque(52, Bytes(3 + 4097, 1))).contains("data"));
    EXPECT_FALSE(cached_record_to_json(opaque(52, Bytes(3 + 4097, 1))).contains("usage"));
}

TEST(CachedRecordJson, TxtStringsAreJoined) {
    Bytes rdata{3, 'a', 'b', 'c', 2, 'd', 'e'};
    EXPECT_EQ(cached_record_to_json(opaque(16, rdata))["text"], "abcde");
}

TEST(CachedRecordJson, NonUtf8TxtIsHex) {
    EXPECT_EQ(cached_record_to_json(opaque(16, {1, 0xff})),
              (json{{"name", "www.example.com"}, {"type", "TXT"}, {"ttl", 300}, {"data", "\\# 2 01FF"}}));
}

TEST(CachedRecordJson, UnsupportedTypesAreHex) {
    EXPECT_EQ(cached_record_to_json(opaque(99, {0xab, 0x01})),
              (json{{"name", "www.example.com"}, {"type", "TYPE99"}, {"ttl", 300}, {"data", "\\# 2 AB01"}}));
    EXPECT_EQ(cached_record_to_json(opaque(13, {}))["data"], "\\# 0");
    EXPECT_EQ(cached_record_to_json(opaque(6, {}))["type"], "SOA");
}

TEST(CachedRecordJson, MalformedRdataIsHex) {
    EXPECT_EQ(cached_record_to_json(opaque(1, {1, 2, 3}))["data"], "\\# 3 010203");
    // A name followed by trailing bytes.
    EXPECT_TRUE(cached_record_to_json(opaque(5, concat(name_bytes(www), {0}))).contains("data"));
    // A TXT character string running past the end.
    EXPECT_TRUE(cached_record_to_json(opaque(16, {5, 'a'})).contains("data"));
    EXPECT_TRUE(cached_record_to_json(opaque(33, {0, 1})).contains("data"));
}

TEST(CachedRecordJson, NamesOutsideTheApiRulesAreHex) {
    // A target with a byte the API does not allow.
    const WireName odd{{"a b", "example", "com"}};
    EXPECT_TRUE(cached_record_to_json(opaque(5, name_bytes(odd))).contains("data"));
    // A wildcard target.
    EXPECT_TRUE(cached_record_to_json(opaque(5, name_bytes(WireName{{"*", "example", "com"}}))).contains("data"));
    // A root CNAME target.
    EXPECT_TRUE(cached_record_to_json(opaque(5, {0})).contains("data"));
    // An owner name the API cannot hold keeps its escaped text.
    auto json_record = cached_record_to_json(opaque(1, {192, 0, 2, 1}, odd));
    EXPECT_EQ(json_record["name"], "a\\032b.example.com");
    EXPECT_EQ(json_record["data"], "\\# 4 C0000201");
}

TEST(CachedRecordJson, OtherClassesAreHex) {
    EXPECT_EQ(cached_record_to_json(opaque(1, {192, 0, 2, 1}, www, 3))["data"], "\\# 4 C0000201");
}

TEST(CachedAnswerJson, HasEveryField) {
    CachedAnswer answer;
    answer.key = CacheKey{"www.example.com", 1};
    answer.rcode = Rcode::nxdomain;
    answer.answers = {opaque(5, name_bytes(WireName{{"cdn", "example", "net"}}))};
    answer.authority = {opaque(6, {0})};
    answer.ttl = 300;
    answer.remaining = 212;
    answer.cached = std::chrono::system_clock::time_point{} + std::chrono::milliseconds(1'796'811'330'123);
    EXPECT_EQ(cached_answer_to_json(answer),
              (json{{"name", "www.example.com"},
                    {"type", "A"},
                    {"rcode", "NXDOMAIN"},
                    {"records", json::array({json{{"name", "www.example.com"}, {"type", "CNAME"}, {"ttl", 300},
                                                  {"target", "cdn.example.net"}}})},
                    {"ttl", 300},
                    {"remaining", 212},
                    {"cached", "2026-12-09T10:15:30.123Z"}}));
}
