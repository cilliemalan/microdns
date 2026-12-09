// End-to-end tests (§10): a whole Server in-process, driven only through its
// HTTP API and DNS sockets.

#include <gtest/gtest.h>

#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "dns_client.hpp"
#include "http_client.hpp"
#include "server_fixture.hpp"

using namespace microdns;
using microdns::test::Bytes;
using microdns::test::decode_result;
using microdns::test::DnsResult;
using microdns::test::HttpResult;
using microdns::test::http_request;
using microdns::test::make_query;
using microdns::test::QueryOptions;
using microdns::test::ServerFixture;
using microdns::test::TcpDnsClient;
using microdns::test::udp_exchange;
using nlohmann::json;

namespace {

constexpr std::uint16_t A = 1;
constexpr std::uint16_t CNAME = 5;
constexpr std::uint16_t PTR = 12;
constexpr std::uint16_t MX = 15;
constexpr std::uint16_t TXT = 16;
constexpr std::uint16_t AAAA = 28;
constexpr std::uint16_t SRV = 33;
constexpr std::uint16_t TLSA = 52;
constexpr std::uint16_t ANY = 255;

constexpr std::uint8_t NOERROR = 0;
constexpr std::uint8_t FORMERR = 1;
constexpr std::uint8_t NXDOMAIN = 3;
constexpr std::uint8_t REFUSED = 5;

enum class Transport { udp, tcp };

class EndToEndTest : public ServerFixture {
public:
    // Sends an API request, adding the bearer token when a key is in use.
    HttpResult api(std::string_view method, std::string_view target,
                   std::string_view body = {}) {
        std::vector<std::pair<std::string, std::string>> headers;
        if (key_) {
            headers.emplace_back("Authorization", "Bearer " + *key_);
        }
        auto result = http_request(http_port(), method, target, body, headers);
        EXPECT_TRUE(result) << method << " " << target;
        return result.value_or(HttpResult{});
    }

    json add(const json& records, int status = 201) {
        auto response = api("POST", "/records", records.dump());
        EXPECT_EQ(response.status, status) << response.body;
        return json::parse(response.body, nullptr, false);
    }

    std::optional<DnsResult> query(Transport transport, const std::string& name,
                                   std::uint16_t type, const QueryOptions& options = {}) {
        const Bytes packet = make_query(name, type, options);
        std::optional<Bytes> response;
        if (transport == Transport::udp) {
            response = udp_exchange(dns_port(), packet);
        } else {
            TcpDnsClient client(dns_port());
            if (!client.connected()) {
                return std::nullopt;
            }
            response = client.exchange(packet);
        }
        if (!response) {
            return std::nullopt;
        }
        return decode_result(*response);
    }

    std::optional<std::string> key_;
};

// ---------------------------------------------------------------------------
// API end-to-end

TEST_F(EndToEndTest, ApiAddListGetAndDelete) {
    start();

    const json single = add({{"name", "WWW.Example.TEST."}, {"type", "a"},
                             {"address", "192.0.2.1"}, {"ttl", 60}, {"owner", "team-a"}});
    ASSERT_TRUE(single.is_object());
    ASSERT_TRUE(single["id"].is_string());
    EXPECT_EQ(single["name"], "www.example.test");
    EXPECT_EQ(single["type"], "A");
    EXPECT_EQ(single["ttl"], 60);
    EXPECT_EQ(single["owner"], "team-a");

    const json batch = add(json::array({
        {{"name", "v6.example.test"}, {"type", "AAAA"}, {"address", "2001:DB8:0:0::1"},
         {"owner", "team-a"}},
        {{"name", "mail.example.test"}, {"type", "MX"}, {"preference", 10},
         {"exchange", "mx.example.test"}, {"owner", "team-b"}},
        {{"name", "txt.example.test"}, {"type", "TXT"}, {"text", "hello"}},
    }));
    ASSERT_TRUE(batch.is_array());
    ASSERT_EQ(batch.size(), 3u);
    EXPECT_EQ(batch[0]["address"], "2001:db8::1");
    EXPECT_EQ(batch[1]["type"], "MX");
    EXPECT_EQ(batch[2]["text"], "hello");
    EXPECT_FALSE(batch[2].contains("owner"));

    // Adding a duplicate returns the existing record, with 200: nothing new
    // was stored.
    const json duplicate = add({{"name", "www.example.test"}, {"type", "A"},
                                {"address", "192.0.2.1"}, {"ttl", 999}, {"owner", "team-a"}},
                               200);
    EXPECT_EQ(duplicate["id"], single["id"]);
    EXPECT_EQ(duplicate["ttl"], 60);

    auto list = api("GET", "/records");
    EXPECT_EQ(list.status, 200);
    EXPECT_EQ(json::parse(list.body).size(), 4u);

    auto by_owner = api("GET", "/records?owner=team-a");
    EXPECT_EQ(by_owner.status, 200);
    EXPECT_EQ(json::parse(by_owner.body).size(), 2u);

    auto by_name_type = api("GET", "/records?name=MAIL.example.test&type=mx");
    EXPECT_EQ(by_name_type.status, 200);
    const json mx = json::parse(by_name_type.body);
    ASSERT_EQ(mx.size(), 1u);
    EXPECT_EQ(mx[0], batch[1]);

    const std::string id = single["id"];
    auto got = api("GET", "/records/" + id);
    EXPECT_EQ(got.status, 200);
    EXPECT_EQ(json::parse(got.body), single);

    auto deleted = api("DELETE", "/records/" + id);
    EXPECT_EQ(deleted.status, 204);
    EXPECT_EQ(api("GET", "/records/" + id).status, 404);
    EXPECT_EQ(api("DELETE", "/records/" + id).status, 404);

    // Bulk delete by owner removes only that owner's records.
    auto by_owner_delete = api("DELETE", "/records?owner=team-a");
    EXPECT_EQ(by_owner_delete.status, 200);
    EXPECT_EQ(json::parse(by_owner_delete.body), (json{{"deleted", 1}}));
    EXPECT_EQ(json::parse(api("GET", "/records").body).size(), 2u);

    // Filterless bulk delete is rejected; all=true clears everything.
    EXPECT_EQ(api("DELETE", "/records").status, 400);
    EXPECT_EQ(api("DELETE", "/records?all=true&owner=team-b").status, 400);
    auto all = api("DELETE", "/records?all=true");
    EXPECT_EQ(all.status, 200);
    EXPECT_EQ(json::parse(all.body), (json{{"deleted", 2}}));
    EXPECT_EQ(json::parse(api("GET", "/records").body), json::array());
}

TEST_F(EndToEndTest, ApiRejectsInvalidAndConflictingRecords) {
    start();
    auto invalid = api("POST", "/records", R"({"name":"x.test","type":"A"})");
    EXPECT_EQ(invalid.status, 400);
    EXPECT_TRUE(json::parse(invalid.body)["error"].is_string());

    add({{"name", "alias.test"}, {"type", "CNAME"}, {"target", "host.test"}});
    auto conflict = api("POST", "/records", R"({"name":"alias.test","type":"A","address":"192.0.2.1"})");
    EXPECT_EQ(conflict.status, 409);

    // An array is all-or-nothing.
    auto mixed = api("POST", "/records",
                     R"([{"name":"ok.test","type":"A","address":"192.0.2.1"},
                         {"name":"alias.test","type":"CNAME","target":"other.test"}])");
    EXPECT_EQ(mixed.status, 409);
    EXPECT_EQ(json::parse(api("GET", "/records?name=ok.test").body), json::array());
}

TEST_F(EndToEndTest, ApiKeyGuardsEverythingButHealthz) {
    start("s3cret");

    auto missing = http_request(http_port(), "GET", "/records");
    ASSERT_TRUE(missing);
    EXPECT_EQ(missing->status, 401);
    EXPECT_EQ(missing->header("www-authenticate"), "Bearer");
    EXPECT_TRUE(json::parse(missing->body)["error"].is_string());

    auto wrong = http_request(http_port(), "POST", "/records",
                              R"({"name":"x.test","type":"A","address":"192.0.2.1"})",
                              {{"Authorization", "Bearer wrong"}});
    ASSERT_TRUE(wrong);
    EXPECT_EQ(wrong->status, 401);

    auto health = http_request(http_port(), "GET", "/healthz");
    ASSERT_TRUE(health);
    EXPECT_EQ(health->status, 200);
    EXPECT_EQ(json::parse(health->body)["status"], "ok");

    key_ = "s3cret";
    add({{"name", "x.test"}, {"type", "A"}, {"address", "192.0.2.1"}});
    EXPECT_EQ(json::parse(api("GET", "/records").body).size(), 1u);
}

TEST_F(EndToEndTest, HealthzIsOpenWithoutAKey) {
    start();
    auto health = http_request(http_port(), "GET", "/healthz");
    ASSERT_TRUE(health);
    EXPECT_EQ(health->status, 200);
    EXPECT_EQ(json::parse(health->body)["status"], "ok");
}

// ---------------------------------------------------------------------------
// Query log API end-to-end (spec §7)

namespace {

// GET /queries until it returns `count` entries: an entry is recorded just
// after its reply is sent, so the client can get ahead of it.
json await_queries(EndToEndTest& test, std::string_view target, std::size_t count);

} // namespace

TEST_F(EndToEndTest, QueryLogRecordsQueriesAnsweredOverDns) {
    key_ = "s3cret";
    start(key_);
    add({{"name", "api.test"}, {"type", "A"}, {"address", "192.0.2.1"}});

    ASSERT_TRUE(query(Transport::udp, "API.test", A));
    ASSERT_TRUE(query(Transport::tcp, "nope.test", TXT));

    json entries = await_queries(*this, "/queries", 2);
    ASSERT_EQ(entries.size(), 2u) << entries.dump();
    EXPECT_EQ(entries[0]["seq"], 1);
    EXPECT_EQ(entries[0]["proto"], "udp");
    EXPECT_EQ(entries[0]["name"], "api.test");
    EXPECT_EQ(entries[0]["type"], "A");
    EXPECT_EQ(entries[0]["rcode"], "NOERROR");
    EXPECT_EQ(entries[0]["answers"], 1);
    EXPECT_EQ(entries[0]["source"], "local");
    EXPECT_TRUE(entries[0]["client"].get<std::string>().starts_with("127.0.0.1:"));
    EXPECT_TRUE(entries[0]["time"].get<std::string>().ends_with("Z"));
    EXPECT_EQ(entries[1]["seq"], 2);
    EXPECT_EQ(entries[1]["proto"], "tcp");
    EXPECT_EQ(entries[1]["name"], "nope.test");
    EXPECT_EQ(entries[1]["type"], "TXT");
    EXPECT_EQ(entries[1]["rcode"], "NXDOMAIN");
    EXPECT_EQ(entries[1]["answers"], 0);

    auto filtered = json::parse(api("GET", "/queries?name=nope.test.&type=txt").body);
    ASSERT_EQ(filtered.size(), 1u);
    EXPECT_EQ(filtered[0]["seq"], 2);
    EXPECT_EQ(json::parse(api("GET", "/queries?after=1").body).size(), 1u);

    auto deleted = api("DELETE", "/queries");
    EXPECT_EQ(deleted.status, 200);
    EXPECT_EQ(json::parse(deleted.body), (json{{"deleted", 2}}));
    EXPECT_EQ(json::parse(api("GET", "/queries").body), json::array());

    ASSERT_TRUE(query(Transport::udp, "api.test", A));
    entries = await_queries(*this, "/queries", 1);
    ASSERT_EQ(entries.size(), 1u);
    EXPECT_EQ(entries[0]["seq"], 3);

    // The key guards the endpoints.
    auto anonymous = http_request(http_port(), "GET", "/queries");
    ASSERT_TRUE(anonymous);
    EXPECT_EQ(anonymous->status, 401);
}

TEST_F(EndToEndTest, QueryLogSizeZeroDisablesTheEndpoints) {
    start(std::nullopt, std::nullopt, 0);
    ASSERT_TRUE(query(Transport::udp, "api.test", A));
    EXPECT_EQ(api("GET", "/queries").status, 404);
    EXPECT_EQ(api("DELETE", "/queries").status, 404);
}

namespace {

json await_queries(EndToEndTest& test, std::string_view target, std::size_t count) {
    json entries = json::array();
    for (int attempt = 0; attempt < 100; ++attempt) {
        entries = json::parse(test.api("GET", target).body, nullptr, false);
        if (entries.is_array() && entries.size() >= count) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return entries;
}

} // namespace

// ---------------------------------------------------------------------------
// DNS end-to-end over both transports

class DnsEndToEndTest : public EndToEndTest, public ::testing::WithParamInterface<Transport> {
protected:
    void SetUp() override {
        start();
        add(json::array({
            {{"name", "host.test"}, {"type", "A"}, {"address", "192.0.2.10"}, {"ttl", 300}},
            {{"name", "host.test"}, {"type", "AAAA"}, {"address", "2001:db8::10"}, {"ttl", 300}},
            {{"name", "host.test"}, {"type", "TXT"}, {"text", "short"}, {"ttl", 300}},
            {{"name", "www.test"}, {"type", "CNAME"}, {"target", "alias.test"}, {"ttl", 60}},
            {{"name", "alias.test"}, {"type", "CNAME"}, {"target", "host.test"}, {"ttl", 60}},
            {{"name", "long.test"}, {"type", "TXT"}, {"text", std::string(300, 'x')}},
            {{"name", "mail.test"}, {"type", "MX"}, {"preference", 10},
             {"exchange", "host.test"}},
            {{"name", "*.wild.test"}, {"type", "A"}, {"address", "192.0.2.99"}},
            {{"name", "_http._tcp.host.test"}, {"type", "SRV"}, {"priority", 1}, {"weight", 2},
             {"port", 8080}, {"target", "host.test"}},
            {{"name", "_none._tcp.test"}, {"type", "SRV"}, {"priority", 0}, {"weight", 0},
             {"port", 0}, {"target", "."}},
            {{"name", "10.2.0.192.in-addr.arpa"}, {"type", "PTR"}, {"target", "host.test"}},
            {{"name", "a.b.deep.test"}, {"type", "A"}, {"address", "192.0.2.20"}},
            {{"name", "_25._tcp.mail.test"}, {"type", "TLSA"}, {"usage", 3}, {"selector", 1},
             {"matching_type", 1}, {"data", "DEADBEEF00"}, {"ttl", 120}},
        }));
    }

    DnsResult must_query(const std::string& name, std::uint16_t type) {
        auto result = query(GetParam(), name, type);
        EXPECT_TRUE(result) << name;
        if (!result) {
            return {};
        }
        EXPECT_TRUE(result->header.qr);
        EXPECT_TRUE(result->header.aa);
        EXPECT_FALSE(result->header.tc);
        return *result;
    }
};

TEST_P(DnsEndToEndTest, A) {
    auto r = must_query("HOST.test", A);
    EXPECT_EQ(r.header.rcode, NOERROR);
    ASSERT_EQ(r.answers.size(), 1u);
    EXPECT_EQ(r.answers[0].type, A);
    EXPECT_EQ(r.answers[0].ttl, 300u);
    EXPECT_EQ(r.answers[0].rdata, (Bytes{192, 0, 2, 10}));
}

TEST_P(DnsEndToEndTest, Aaaa) {
    auto r = must_query("host.test", AAAA);
    ASSERT_EQ(r.answers.size(), 1u);
    EXPECT_EQ(r.answers[0].type, AAAA);
    EXPECT_EQ(r.answers[0].rdata,
              (Bytes{0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10}));
}

TEST_P(DnsEndToEndTest, CnameChainIsFollowed) {
    auto r = must_query("www.test", A);
    EXPECT_EQ(r.header.rcode, NOERROR);
    ASSERT_EQ(r.answers.size(), 3u);
    EXPECT_EQ(r.answers[0].type, CNAME);
    EXPECT_EQ(r.answers[0].name, "www.test");
    EXPECT_EQ(r.answers[1].type, CNAME);
    EXPECT_EQ(r.answers[1].name, "alias.test");
    EXPECT_EQ(r.answers[2].type, A);
    EXPECT_EQ(r.answers[2].name, "host.test");
    EXPECT_EQ(r.answers[2].rdata, (Bytes{192, 0, 2, 10}));

    // Asking for the CNAME itself does not chase it.
    auto direct = must_query("www.test", CNAME);
    ASSERT_EQ(direct.answers.size(), 1u);
    EXPECT_EQ(direct.answers[0].type, CNAME);
}

TEST_P(DnsEndToEndTest, LongTxtIsSplitIntoCharacterStrings) {
    auto r = must_query("long.test", TXT);
    ASSERT_EQ(r.answers.size(), 1u);
    const Bytes& rdata = r.answers[0].rdata;
    ASSERT_EQ(rdata.size(), 302u);
    EXPECT_EQ(rdata[0], 255);
    EXPECT_EQ(rdata[256], 45);
    EXPECT_EQ(rdata[1], 'x');
    EXPECT_EQ(rdata[301], 'x');
}

TEST_P(DnsEndToEndTest, Mx) {
    auto r = must_query("mail.test", MX);
    ASSERT_EQ(r.answers.size(), 1u);
    EXPECT_EQ(r.answers[0].type, MX);
    const Bytes& rdata = r.answers[0].rdata;
    ASSERT_GE(rdata.size(), 3u);
    EXPECT_EQ(rdata[0], 0);
    EXPECT_EQ(rdata[1], 10);
}

TEST_P(DnsEndToEndTest, SrvTargetIsNotCompressed) {
    // The owner name ends in "host.test", so a compressed target would be a pointer.
    auto r = must_query("_http._tcp.host.test", SRV);
    EXPECT_EQ(r.header.rcode, NOERROR);
    ASSERT_EQ(r.answers.size(), 1u);
    EXPECT_EQ(r.answers[0].type, SRV);
    EXPECT_EQ(r.answers[0].rdata, (Bytes{0, 1, 0, 2, 0x1f, 0x90, 4, 'h', 'o', 's', 't', 4, 't', 'e', 's', 't', 0}));

    auto none = must_query("_none._tcp.test", SRV);
    ASSERT_EQ(none.answers.size(), 1u);
    EXPECT_EQ(none.answers[0].rdata, (Bytes{0, 0, 0, 0, 0, 0, 0}));
}

TEST_P(DnsEndToEndTest, Tlsa) {
    auto r = must_query("_25._TCP.mail.test", TLSA);
    EXPECT_EQ(r.header.rcode, NOERROR);
    ASSERT_EQ(r.answers.size(), 1u);
    EXPECT_EQ(r.answers[0].type, TLSA);
    EXPECT_EQ(r.answers[0].ttl, 120u);
    EXPECT_EQ(r.answers[0].rdata, (Bytes{3, 1, 1, 0xde, 0xad, 0xbe, 0xef, 0x00}));

    // Other types at the name are NODATA; the record is listed with lowercase hex.
    auto other = must_query("_25._tcp.mail.test", A);
    EXPECT_EQ(other.header.rcode, NOERROR);
    EXPECT_TRUE(other.answers.empty());
    auto listed = json::parse(api("GET", "/records?type=tlsa").body);
    ASSERT_EQ(listed.size(), 1u);
    EXPECT_EQ(listed[0]["data"], "deadbeef00");
    EXPECT_EQ(listed[0]["usage"], 3);

    // Replacing the record set changes the answer.
    auto replaced = api("PUT", "/records?name=_25._tcp.mail.test&type=TLSA",
                        json::array({{{"name", "_25._tcp.mail.test"}, {"type", "TLSA"}, {"usage", 2},
                                      {"selector", 0}, {"matching_type", 2}, {"data", "01"}}})
                            .dump());
    EXPECT_EQ(replaced.status, 200) << replaced.body;
    auto after = must_query("_25._tcp.mail.test", TLSA);
    ASSERT_EQ(after.answers.size(), 1u);
    EXPECT_EQ(after.answers[0].rdata, (Bytes{2, 0, 2, 0x01}));
}

TEST_P(DnsEndToEndTest, Ptr) {
    auto r = must_query("10.2.0.192.IN-ADDR.arpa", PTR);
    EXPECT_EQ(r.header.rcode, NOERROR);
    ASSERT_EQ(r.answers.size(), 1u);
    EXPECT_EQ(r.answers[0].type, PTR);
    EXPECT_EQ(r.answers[0].name, "10.2.0.192.IN-ADDR.arpa");
    EXPECT_EQ(r.answers[0].rdata, (Bytes{4, 'h', 'o', 's', 't', 4, 't', 'e', 's', 't', 0}));
}

TEST_P(DnsEndToEndTest, WildcardAnswersAreNamedAfterTheQuery) {
    auto r = must_query("anything.wild.test", A);
    EXPECT_EQ(r.header.rcode, NOERROR);
    ASSERT_EQ(r.answers.size(), 1u);
    EXPECT_EQ(r.answers[0].rdata, (Bytes{192, 0, 2, 99}));
    EXPECT_EQ(r.answers[0].name, "anything.wild.test");
}

TEST_P(DnsEndToEndTest, Nxdomain) {
    auto r = must_query("missing.test", A);
    EXPECT_EQ(r.header.rcode, NXDOMAIN);
    EXPECT_TRUE(r.answers.empty());
}

TEST_P(DnsEndToEndTest, Nodata) {
    auto missing_type = must_query("mail.test", A);
    EXPECT_EQ(missing_type.header.rcode, NOERROR);
    EXPECT_TRUE(missing_type.answers.empty());

    // An empty non-terminal exists but has no records.
    auto empty_non_terminal = must_query("b.deep.test", A);
    EXPECT_EQ(empty_non_terminal.header.rcode, NOERROR);
    EXPECT_TRUE(empty_non_terminal.answers.empty());
}

TEST_P(DnsEndToEndTest, AnyReturnsEveryRecordAtTheName) {
    auto r = must_query("host.test", ANY);
    EXPECT_EQ(r.header.rcode, NOERROR);
    ASSERT_EQ(r.answers.size(), 3u);
    std::vector<std::uint16_t> types;
    for (const auto& answer : r.answers) {
        types.push_back(answer.type);
    }
    std::ranges::sort(types);
    EXPECT_EQ(types, (std::vector<std::uint16_t>{A, TXT, AAAA}));
}

INSTANTIATE_TEST_SUITE_P(Transports, DnsEndToEndTest,
                         ::testing::Values(Transport::udp, Transport::tcp),
                         [](const auto& info) {
                             return info.param == Transport::udp ? "Udp" : "Tcp";
                         });

// ---------------------------------------------------------------------------
// Changes through the API are visible immediately

TEST_F(EndToEndTest, AddThenQueryAndDeleteThenQuery) {
    start();
    auto before = query(Transport::udp, "fresh.test", A);
    ASSERT_TRUE(before);
    EXPECT_EQ(before->header.rcode, NXDOMAIN);

    const json record = add({{"name", "fresh.test"}, {"type", "A"}, {"address", "192.0.2.5"}});
    for (auto transport : {Transport::udp, Transport::tcp}) {
        auto added = query(transport, "fresh.test", A);
        ASSERT_TRUE(added);
        EXPECT_EQ(added->header.rcode, NOERROR);
        ASSERT_EQ(added->answers.size(), 1u);
        EXPECT_EQ(added->answers[0].rdata, (Bytes{192, 0, 2, 5}));
    }

    const std::string id = record["id"];
    EXPECT_EQ(api("DELETE", "/records/" + id).status, 204);
    for (auto transport : {Transport::udp, Transport::tcp}) {
        auto removed = query(transport, "fresh.test", A);
        ASSERT_TRUE(removed);
        EXPECT_EQ(removed->header.rcode, NXDOMAIN);
        EXPECT_TRUE(removed->answers.empty());
    }

    // Bulk deletes take effect immediately too.
    add({{"name", "bulk.test"}, {"type", "A"}, {"address", "192.0.2.6"}, {"owner", "o"}});
    ASSERT_EQ(query(Transport::udp, "bulk.test", A)->answers.size(), 1u);
    EXPECT_EQ(api("DELETE", "/records?owner=o").status, 200);
    EXPECT_EQ(query(Transport::udp, "bulk.test", A)->header.rcode, NXDOMAIN);
}

TEST_F(EndToEndTest, QueriesDuringAReplaceAlwaysSeeARecordSet) {
    start();
    add({{"name", "swap.test"}, {"type", "A"}, {"address", "192.0.2.0"}});

    std::atomic<bool> done{false};
    std::atomic<int> answered{0};
    std::atomic<int> failures{0};
    std::thread querier([&] {
        while (!done) {
            auto result = query(Transport::udp, "swap.test", A);
            if (!result || result->header.rcode != NOERROR || result->answers.empty()) {
                ++failures;
            } else {
                ++answered;
            }
        }
    });

    for (int i = 1; i <= 200; ++i) {
        const json records = json::array({
            {{"name", "swap.test"}, {"type", "A"}, {"address", std::format("192.0.2.{}", i)}},
            {{"name", "swap.test"}, {"type", "A"}, {"address", std::format("198.51.100.{}", i)}},
        });
        auto response = api("PUT", "/records?name=swap.test&type=A", records.dump());
        ASSERT_EQ(response.status, 200) << response.body;
    }
    done = true;
    querier.join();

    EXPECT_EQ(failures, 0);
    EXPECT_GT(answered, 0);
    auto last = query(Transport::udp, "swap.test", A);
    ASSERT_TRUE(last);
    ASSERT_EQ(last->answers.size(), 2u);
    EXPECT_EQ(json::parse(api("GET", "/records?name=swap.test").body).size(), 2u);
}

TEST_F(EndToEndTest, QueriesDuringAnUpdateNeverMissTheRecord) {
    start();
    add({{"name", "update.test"}, {"type", "A"}, {"address", "198.51.100.1"}});
    add({{"name", "update.test"}, {"type", "A"}, {"address", "192.0.2.0"}});
    const std::string id = json::parse(api("GET", "/records?name=update.test").body)[1]["id"];

    std::atomic<bool> done{false};
    std::atomic<int> answered{0};
    std::atomic<int> failures{0};
    std::thread querier([&] {
        while (!done) {
            auto result = query(Transport::udp, "update.test", A);
            if (!result || result->header.rcode != NOERROR || result->answers.size() != 2) {
                ++failures;
            } else {
                ++answered;
            }
        }
    });

    for (int i = 1; i <= 200; ++i) {
        const json record = {{"name", "update.test"}, {"type", "A"}, {"address", std::format("192.0.2.{}", i)}};
        auto response = api("PUT", "/records/" + id, record.dump());
        ASSERT_EQ(response.status, 200) << response.body;
        EXPECT_EQ(json::parse(response.body)["id"], id);
    }
    done = true;
    querier.join();

    EXPECT_EQ(failures, 0);
    EXPECT_GT(answered, 0);
    auto listed = json::parse(api("GET", "/records?name=update.test").body);
    ASSERT_EQ(listed.size(), 2u);
    EXPECT_EQ(listed[1]["address"], "192.0.2.200");
}

// ---------------------------------------------------------------------------
// Truncation

TEST_F(EndToEndTest, LargeRecordSetTruncatesOverUdpButNotTcp) {
    start();
    json records = json::array();
    for (int i = 0; i < 60; ++i) {
        records.push_back({{"name", "big.test"}, {"type", "A"},
                           {"address", "198.51.100." + std::to_string(i)}});
    }
    add(records);

    auto udp = query(Transport::udp, "big.test", A);
    ASSERT_TRUE(udp);
    EXPECT_TRUE(udp->header.tc);
    EXPECT_EQ(udp->header.qdcount, 1);
    EXPECT_TRUE(udp->answers.empty());
    EXPECT_LE(udp->size, 512u);

    auto tcp = query(Transport::tcp, "big.test", A);
    ASSERT_TRUE(tcp);
    EXPECT_FALSE(tcp->header.tc);
    EXPECT_EQ(tcp->answers.size(), 60u);
    EXPECT_GT(tcp->size, 512u);
}

// ---------------------------------------------------------------------------
// Persistence

TEST_F(EndToEndTest, RecordsSurviveARestart) {
    const auto dir = std::filesystem::temp_directory_path() /
                     ("microdns-e2e-" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto db = (dir / "microdns.db").string();

    start(std::nullopt, db);
    const json stored = add({{"name", "persist.test"}, {"type", "A"}, {"address", "192.0.2.7"}});
    stop();

    start(std::nullopt, db);
    for (auto transport : {Transport::udp, Transport::tcp}) {
        auto r = query(transport, "persist.test", A);
        ASSERT_TRUE(r);
        EXPECT_EQ(r->header.rcode, NOERROR);
        ASSERT_EQ(r->answers.size(), 1u);
        EXPECT_EQ(r->answers[0].rdata, (Bytes{192, 0, 2, 7}));
    }
    const std::string id = stored["id"];
    auto got = api("GET", "/records/" + id);
    EXPECT_EQ(got.status, 200);
    EXPECT_EQ(json::parse(got.body), stored);
    stop();

    std::filesystem::remove_all(dir);
}

TEST_F(EndToEndTest, ZonesThroughTheApiSurviveARestart) {
    const auto dir = std::filesystem::temp_directory_path() /
                     ("microdns-e2e-zones-" + std::to_string(::getpid()));
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const auto db = (dir / "microdns.db").string();

    start(std::nullopt, db, Config::default_query_log_size, {*DomainName::parse("internal")});
    auto created = api("PUT", "/zones/Example.TEST");
    EXPECT_EQ(created.status, 201) << created.body;
    EXPECT_EQ(json::parse(created.body), (json{{"name", "example.test"}, {"source", "api"}}));
    EXPECT_EQ(api("PUT", "/zones/example.test").status, 200);
    EXPECT_EQ(api("PUT", "/zones/*.test").status, 400);
    EXPECT_EQ(api("DELETE", "/zones/internal").status, 409);
    EXPECT_EQ(api("DELETE", "/zones/missing.test").status, 404);
    stop();

    start(std::nullopt, db, Config::default_query_log_size, {*DomainName::parse("internal")});
    auto listed = api("GET", "/zones");
    EXPECT_EQ(listed.status, 200);
    EXPECT_EQ(json::parse(listed.body), (json{{{"name", "example.test"}, {"source", "api"}},
                                              {{"name", "internal"}, {"source", "config"}}}));
    EXPECT_EQ(api("DELETE", "/zones/example.test").status, 204);
    stop();

    start(std::nullopt, db);
    EXPECT_EQ(json::parse(api("GET", "/zones").body), json::array());
    stop();

    std::filesystem::remove_all(dir);
}

TEST_F(EndToEndTest, ZonesAnswerWithASynthesizedSoa) {
    start(std::nullopt, std::nullopt, Config::default_query_log_size, {*DomainName::parse("internal")});
    EXPECT_EQ(api("PUT", "/zones/dev.test").status, 201);
    add({{"name", "api.dev.test"}, {"type", "A"}, {"address", "192.0.2.5"}});
    constexpr std::uint16_t SOA = 6;
    const Bytes soa_rdata{2,   'n', 's', 0xc0, 12, // ns.<zone>, pointing at the question name
                          10,  'h', 'o', 's',  't', 'm', 'a', 's', 't', 'e', 'r', 0xc0, 12,
                          0,   0,   0,   1,         // SERIAL
                          0,   0,   0x0e, 0x10,     // REFRESH 3600
                          0,   0,   0x02, 0x58,     // RETRY 600
                          0,   1,   0x51, 0x80,     // EXPIRE 86400
                          0,   0,   0,   0};        // MINIMUM

    for (auto transport : {Transport::udp, Transport::tcp}) {
        // SOA at the zone's own name.
        auto apex = query(transport, "dev.test", SOA);
        ASSERT_TRUE(apex);
        EXPECT_EQ(apex->header.rcode, NOERROR);
        EXPECT_TRUE(apex->header.aa);
        ASSERT_EQ(apex->answers.size(), 1u);
        EXPECT_EQ(apex->answers[0].type, SOA);
        EXPECT_EQ(apex->answers[0].ttl, 0u);
        EXPECT_EQ(apex->answers[0].rdata, soa_rdata);
        EXPECT_TRUE(apex->authority.empty());

        // NXDOMAIN inside the zone carries the SOA in the authority section.
        auto missing = query(transport, "missing.dev.test", A);
        ASSERT_TRUE(missing);
        EXPECT_EQ(missing->header.rcode, NXDOMAIN);
        EXPECT_TRUE(missing->answers.empty());
        ASSERT_EQ(missing->authority.size(), 1u);
        EXPECT_EQ(missing->authority[0].name, "dev.test");
        EXPECT_EQ(missing->authority[0].type, SOA);

        // NODATA too.
        auto nodata = query(transport, "api.dev.test", AAAA);
        ASSERT_TRUE(nodata);
        EXPECT_EQ(nodata->header.rcode, NOERROR);
        ASSERT_EQ(nodata->authority.size(), 1u);
        EXPECT_EQ(nodata->authority[0].name, "dev.test");

        // A config zone works the same.
        auto internal = query(transport, "x.internal", A);
        ASSERT_TRUE(internal);
        EXPECT_EQ(internal->header.rcode, NXDOMAIN);
        ASSERT_EQ(internal->authority.size(), 1u);
        EXPECT_EQ(internal->authority[0].name, "internal");

        // Outside every zone: no authority, as in v1.
        auto outside = query(transport, "missing.example", A);
        ASSERT_TRUE(outside);
        EXPECT_EQ(outside->header.rcode, NXDOMAIN);
        EXPECT_TRUE(outside->authority.empty());
    }

    // Deleting the zone takes effect at once.
    EXPECT_EQ(api("DELETE", "/zones/dev.test").status, 204);
    auto after = query(Transport::udp, "dev.test", SOA);
    ASSERT_TRUE(after);
    EXPECT_EQ(after->header.rcode, NOERROR); // an empty non-terminal now
    EXPECT_TRUE(after->answers.empty());
    EXPECT_TRUE(after->authority.empty());
}

// ---------------------------------------------------------------------------
// Error responses

TEST_F(EndToEndTest, MalformedPacketGetsFormerr) {
    start();
    Bytes truncated = make_query("host.test", A, {.id = 0xbeef});
    truncated.resize(16);
    for (auto transport : {Transport::udp, Transport::tcp}) {
        std::optional<Bytes> response;
        if (transport == Transport::udp) {
            response = udp_exchange(dns_port(), truncated);
        } else {
            TcpDnsClient client(dns_port());
            ASSERT_TRUE(client.connected());
            response = client.exchange(truncated);
        }
        ASSERT_TRUE(response);
        auto r = decode_result(*response);
        ASSERT_TRUE(r);
        EXPECT_EQ(r->header.id, 0xbeef);
        EXPECT_TRUE(r->header.qr);
        EXPECT_EQ(r->header.rcode, FORMERR);
    }
}

TEST_F(EndToEndTest, NonQueryOpcodeIsRefused) {
    start();
    add({{"name", "host.test"}, {"type", "A"}, {"address", "192.0.2.10"}});
    for (auto transport : {Transport::udp, Transport::tcp}) {
        auto r = query(transport, "host.test", A, {.opcode = Opcode::status});
        ASSERT_TRUE(r);
        EXPECT_EQ(r->header.rcode, REFUSED);
        EXPECT_EQ(r->header.opcode, Opcode::status);
        EXPECT_TRUE(r->answers.empty());
    }
}

} // namespace
