// Faults through a whole server (v4 spec §2): SERVFAIL and no reply over UDP
// and TCP, for a name inside a zone, a forwarded name and a local record, and
// removing a fault restores the earlier answer.

#include <gtest/gtest.h>

#include <chrono>
#include <memory>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "dns_client.hpp"
#include "http_client.hpp"
#include "microdns/config.hpp"
#include "microdns/dns_server.hpp"
#include "microdns/query_log_buffer.hpp"
#include "microdns/record_index.hpp"
#include "microdns/server.hpp"

using namespace microdns;
using namespace std::chrono_literals;
using microdns::test::Bytes;
using microdns::test::decode_result;
using microdns::test::DnsResult;
using microdns::test::http_request;
using microdns::test::make_query;
using microdns::test::TcpDnsClient;
using microdns::test::udp_exchange;
using nlohmann::json;

namespace {

constexpr std::uint16_t A = 1;
constexpr std::uint16_t AAAA = 28;
constexpr std::uint16_t MX = 15;
constexpr std::uint8_t noerror = 0;
constexpr std::uint8_t servfail = 2;
constexpr std::uint8_t nxdomain = 3;

// A whole microdns with zone `example.test`, forwarding to an in-process
// upstream that knows `www.example`.
class FaultTest : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(upstream_index_.insert(Record{.id = "1",
                                                  .name = *DomainName::parse("www.example"),
                                                  .ttl = 60,
                                                  .owner = {},
                                                  .data = *Ipv4Address::parse("203.0.113.1")}));
        auto upstream = DnsServer::start(upstream_index_,
                                         {.bind_address = "127.0.0.1", .port = 0, .query_log = &upstream_log_});
        ASSERT_TRUE(upstream.has_value()) << upstream.error();
        upstream_ = std::move(*upstream);

        Config config;
        config.bind_address = "127.0.0.1";
        config.dns_port = 0;
        config.http_port = 0;
        config.log_queries = false;
        config.zones = {*DomainName::parse("example.test")};
        config.upstreams = {Upstream{"127.0.0.1", upstream_->port()}};
        auto server = Server::start(config);
        ASSERT_TRUE(server.has_value()) << server.error();
        server_ = std::move(*server);
    }

    void TearDown() override {
        server_.reset();
        upstream_.reset();
    }

    std::uint16_t port() const { return server_->dns_port(); }

    test::HttpResult http(std::string_view method, std::string_view target, const json& body = nullptr) {
        auto result = http_request(server_->http_port(), method, target, body.is_null() ? "" : body.dump(),
                                   {{"Content-Type", "application/json"}});
        EXPECT_TRUE(result);
        return result.value_or(test::HttpResult{});
    }

    std::string add_fault(const json& fault) {
        auto result = http("POST", "/faults", fault);
        EXPECT_EQ(result.status, 201) << result.body;
        return json::parse(result.body).value("id", std::string());
    }

    std::optional<DnsResult> udp(const std::string& name, std::uint16_t type = A,
                                 std::chrono::milliseconds timeout = 2s) {
        const auto response = udp_exchange(port(), make_query(name, type), "127.0.0.1", timeout);
        if (!response) {
            return std::nullopt;
        }
        return decode_result(*response);
    }

    std::optional<DnsResult> tcp(const std::string& name, std::uint16_t type = A) {
        TcpDnsClient client(port());
        EXPECT_TRUE(client.connected());
        const auto response = client.exchange(make_query(name, type));
        if (!response) {
            return std::nullopt;
        }
        return decode_result(*response);
    }

    json queries(std::string_view name) {
        auto result = http("GET", std::string("/queries?name=") + std::string(name));
        EXPECT_EQ(result.status, 200) << result.body;
        return json::parse(result.body);
    }

    RecordIndex upstream_index_;
    QueryLogBuffer upstream_log_{256};
    std::unique_ptr<DnsServer> upstream_;
    std::unique_ptr<Server> server_;
};

} // namespace

TEST_F(FaultTest, ServfailInsideAZoneOverUdpAndTcpUntilRemoved) {
    ASSERT_EQ(udp("missing.example.test")->header.rcode, nxdomain);

    const std::string id = add_fault({{"name", "missing.example.test"}, {"action", "servfail"}});
    for (const auto& result : {udp("missing.example.test"), tcp("missing.example.test", MX)}) {
        ASSERT_TRUE(result);
        EXPECT_EQ(result->header.rcode, servfail);
        EXPECT_FALSE(result->header.aa);
        EXPECT_TRUE(result->answers.empty());
        EXPECT_TRUE(result->authority.empty());
    }
    const json logged = queries("missing.example.test");
    ASSERT_FALSE(logged.empty());
    EXPECT_EQ(logged.back()["source"], "fault");
    EXPECT_EQ(logged.back()["rcode"], "SERVFAIL");
    EXPECT_EQ(logged.back()["proto"], "tcp");

    EXPECT_EQ(http("DELETE", "/faults/" + id).status, 204);
    const auto restored = udp("missing.example.test");
    ASSERT_TRUE(restored);
    EXPECT_EQ(restored->header.rcode, nxdomain);
    EXPECT_EQ(restored->authority.size(), 1u); // the zone's SOA again
}

TEST_F(FaultTest, DropAForwardedNameOverUdpAndTcpUntilRemoved) {
    ASSERT_EQ(udp("www.example")->answers.size(), 1u); // now cached
    const std::size_t asked = upstream_log_.list().size();

    const std::string id = add_fault({{"name", "www.example"}, {"type", "A"}, {"action", "drop"}});
    EXPECT_FALSE(udp("www.example", A, 300ms));

    TcpDnsClient client(port(), "127.0.0.1", 300ms);
    ASSERT_TRUE(client.connected());
    EXPECT_FALSE(client.exchange(make_query("www.example", A, {.id = 1})));
    // The connection stays open and answers the next query.
    const auto other = client.exchange(make_query("www.example", AAAA, {.id = 2}));
    ASSERT_TRUE(other);
    EXPECT_EQ(decode_result(*other)->header.id, 2);

    const json logged = queries("www.example");
    ASSERT_GE(logged.size(), 3u);
    const json& dropped = logged[logged.size() - 2];
    EXPECT_EQ(dropped["source"], "fault");
    EXPECT_TRUE(dropped["rcode"].is_null());
    EXPECT_EQ(dropped["answers"], 0);

    EXPECT_EQ(http("DELETE", "/faults/" + id).status, 204);
    const auto restored = udp("www.example");
    ASSERT_TRUE(restored);
    EXPECT_EQ(restored->header.rcode, noerror);
    ASSERT_EQ(restored->answers.size(), 1u);
    EXPECT_EQ(restored->answers[0].rdata, (Bytes{203, 0, 113, 1}));
    EXPECT_EQ(queries("www.example").back()["source"], "cached");
    // Only the AAAA query reached the upstream; the faulted ones did not.
    EXPECT_EQ(upstream_log_.list().size(), asked + 1);
}

TEST_F(FaultTest, ATypedFaultOverALocalRecordLeavesOtherTypesAlone) {
    auto added = http("POST", "/records", {{"name", "mx.example.test"}, {"type", "A"}, {"address", "192.0.2.5"}});
    ASSERT_EQ(added.status, 201) << added.body;
    add_fault({{"name", "mx.example.test"}, {"type", "A"}, {"action", "servfail"}, {"owner", "remailer"}});

    EXPECT_EQ(udp("mx.example.test", A)->header.rcode, servfail);
    EXPECT_EQ(tcp("mx.example.test", A)->header.rcode, servfail);
    const auto other = udp("mx.example.test", MX);
    ASSERT_TRUE(other);
    EXPECT_EQ(other->header.rcode, noerror);
    EXPECT_TRUE(other->header.aa);

    // Cleaning up the owner's faults leaves the record, which answers again.
    auto deleted = http("DELETE", "/faults?owner=remailer");
    EXPECT_EQ(json::parse(deleted.body), (json{{"deleted", 1}}));
    const auto restored = udp("mx.example.test", A);
    ASSERT_TRUE(restored);
    EXPECT_EQ(restored->header.rcode, noerror);
    ASSERT_EQ(restored->answers.size(), 1u);
    EXPECT_EQ(restored->answers[0].rdata, (Bytes{192, 0, 2, 5}));
}

TEST_F(FaultTest, PutMovesAFaultToAnotherNameAndAction) {
    const auto id = add_fault({{"name", "a.example.test"}, {"action", "servfail"}});
    EXPECT_EQ(udp("a.example.test")->header.rcode, servfail);

    auto put = http("PUT", "/faults/" + id, {{"name", "b.example.test"}, {"type", "A"}, {"action", "drop"}});
    ASSERT_EQ(put.status, 200) << put.body;
    EXPECT_EQ(json::parse(put.body)["id"], id);
    EXPECT_EQ(udp("a.example.test")->header.rcode, nxdomain);
    EXPECT_FALSE(udp("b.example.test", A, 300ms));
    EXPECT_EQ(udp("b.example.test", MX)->header.rcode, nxdomain);

    add_fault({{"name", "c.example.test"}, {"action", "servfail"}});
    auto conflict = http("PUT", "/faults/" + id, {{"name", "c.example.test"}, {"action", "drop"}});
    EXPECT_EQ(conflict.status, 409) << conflict.body;
    EXPECT_FALSE(udp("b.example.test", A, 300ms));
}

TEST_F(FaultTest, DropInsideAZoneOverTcp) {
    add_fault({{"name", "gone.example.test"}, {"action", "drop"}});
    TcpDnsClient client(port(), "127.0.0.1", 300ms);
    ASSERT_TRUE(client.connected());
    EXPECT_FALSE(client.exchange(make_query("gone.example.test", A)));
    EXPECT_FALSE(udp("gone.example.test", MX, 300ms));
    EXPECT_EQ(http("DELETE", "/faults?all=true").status, 200);
    EXPECT_EQ(udp("gone.example.test")->header.rcode, nxdomain);
}

TEST_F(FaultTest, FaultsAreNotRecords) {
    add_fault({{"name", "mx.example.test"}, {"action", "servfail"}, {"owner", "remailer"}});
    EXPECT_EQ(json::parse(http("GET", "/records").body), json::array());
    EXPECT_EQ(json::parse(http("DELETE", "/records?owner=remailer").body), (json{{"deleted", 0}}));
    EXPECT_EQ(json::parse(http("GET", "/faults").body).size(), 1u);
}
