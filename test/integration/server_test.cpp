#include <gtest/gtest.h>

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <filesystem>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "dns_client.hpp"
#include "http_client.hpp"
#include "microdns/server.hpp"
#include "server_fixture.hpp"

using namespace microdns;
using microdns::test::decode_result;
using microdns::test::http_request;
using microdns::test::make_query;
using microdns::test::ServerFixture;
using microdns::test::TcpDnsClient;
using microdns::test::udp_exchange;
using nlohmann::json;

namespace {

constexpr std::uint16_t A = 1;

class ServerTest : public ServerFixture {};

} // namespace

TEST_F(ServerTest, ReportsEphemeralPortsAndServesBoth) {
    start();
    EXPECT_NE(dns_port(), 0);
    EXPECT_NE(http_port(), 0);

    auto health = http_request(http_port(), "GET", "/healthz");
    ASSERT_TRUE(health);
    EXPECT_EQ(health->status, 200);

    auto created = http_request(http_port(), "POST", "/records",
                                R"({"name":"api.test","type":"A","address":"192.0.2.1"})");
    ASSERT_TRUE(created);
    EXPECT_EQ(created->status, 201);

    auto udp = udp_exchange(dns_port(), make_query("api.test", A));
    ASSERT_TRUE(udp);
    auto udp_result = decode_result(*udp);
    ASSERT_TRUE(udp_result);
    EXPECT_EQ(udp_result->header.rcode, 0);
    ASSERT_EQ(udp_result->answers.size(), 1u);
    EXPECT_EQ(udp_result->answers[0].rdata, (test::Bytes{192, 0, 2, 1}));

    TcpDnsClient tcp(dns_port());
    ASSERT_TRUE(tcp.connected());
    auto tcp_response = tcp.exchange(make_query("api.test", A));
    ASSERT_TRUE(tcp_response);
    auto tcp_result = decode_result(*tcp_response);
    ASSERT_TRUE(tcp_result);
    EXPECT_EQ(tcp_result->answers.size(), 1u);
}

TEST_F(ServerTest, StartupLogUsesBoundPorts) {
    start("key");
    auto lines = server_->startup_log();
    ASSERT_GE(lines.size(), 4u);
    EXPECT_EQ(lines[1], "dns listening on 127.0.0.1:" + std::to_string(dns_port()) + " (udp, tcp)");
    EXPECT_EQ(lines[2], "http listening on 127.0.0.1:" + std::to_string(http_port()));
    EXPECT_EQ(lines[3], "api auth enabled");
}

TEST_F(ServerTest, ApiKeyIsEnforced) {
    start("key");
    auto denied = http_request(http_port(), "GET", "/records");
    ASSERT_TRUE(denied);
    EXPECT_EQ(denied->status, 401);
    auto allowed = http_request(http_port(), "GET", "/records", {},
                                {{"Authorization", "Bearer key"}});
    ASSERT_TRUE(allowed);
    EXPECT_EQ(allowed->status, 200);
}

TEST_F(ServerTest, StopIsIdempotentAndClosesPorts) {
    start();
    auto port = http_port();
    server_->stop();
    server_->stop();
    EXPECT_FALSE(http_request(port, "GET", "/healthz"));
}

TEST(ServerStartup, DatabaseFailureIsReported) {
    Config config;
    config.bind_address = "127.0.0.1";
    config.dns_port = 0;
    config.http_port = 0;
    config.db_path = "/nonexistent-dir/microdns.db";
    auto server = Server::start(config);
    ASSERT_FALSE(server.has_value());
    EXPECT_NE(server.error().find("database"), std::string::npos) << server.error();
}

TEST(ServerStartup, BindFailureIsReported) {
    // Hold a UDP port so the DNS server cannot bind it.
    int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    ASSERT_GE(fd, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ASSERT_EQ(::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr), 0);
    socklen_t len = sizeof addr;
    ASSERT_EQ(::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len), 0);

    Config config;
    config.bind_address = "127.0.0.1";
    config.dns_port = ntohs(addr.sin_port);
    config.http_port = 0;
    auto server = Server::start(config);
    ::close(fd);
    ASSERT_FALSE(server.has_value());
    EXPECT_NE(server.error().find("DNS"), std::string::npos) << server.error();
}

TEST(ServerStartup, HttpBindFailureStopsDnsServer) {
    int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_GE(fd, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ASSERT_EQ(::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr), 0);
    ASSERT_EQ(::listen(fd, 1), 0);
    socklen_t len = sizeof addr;
    ASSERT_EQ(::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len), 0);

    Config config;
    config.bind_address = "127.0.0.1";
    config.dns_port = 0;
    config.http_port = ntohs(addr.sin_port);
    auto server = Server::start(config);
    ::close(fd);
    ASSERT_FALSE(server.has_value());
    EXPECT_NE(server.error().find("HTTP"), std::string::npos) << server.error();
}

TEST(ServerStartup, HttpBindAddressIsSeparateFromDnsBindAddress) {
    Config config;
    config.bind_address = "127.0.0.2";
    config.http_bind_address = "127.0.0.1";
    config.dns_port = 0;
    config.http_port = 0;
    config.log_queries = false;
    auto server = Server::start(config);
    ASSERT_TRUE(server.has_value()) << server.error();
    const auto dns_port = (*server)->dns_port();
    const auto http_port = (*server)->http_port();

    auto lines = (*server)->startup_log();
    ASSERT_GE(lines.size(), 3u);
    EXPECT_EQ(lines[1], "dns listening on 127.0.0.2:" + std::to_string(dns_port) + " (udp, tcp)");
    EXPECT_EQ(lines[2], "http listening on 127.0.0.1:" + std::to_string(http_port));

    // The API answers on its own address.
    auto health = http_request(http_port, "GET", "/healthz");
    ASSERT_TRUE(health);
    EXPECT_EQ(health->status, 200);

    // DNS answers on 127.0.0.2 only.
    auto query = make_query("missing.test", A);
    EXPECT_TRUE(udp_exchange(dns_port, query, "127.0.0.2"));
    EXPECT_FALSE(udp_exchange(dns_port, query, "127.0.0.1", std::chrono::milliseconds(200)));
}

TEST(ServerStartup, StartupLogListsConfigZonesAndUpstreams) {
    Config config;
    config.bind_address = "127.0.0.1";
    config.dns_port = 0;
    config.http_port = 0;
    config.log_queries = false;
    config.zones = {*DomainName::parse("test"), *DomainName::parse("internal")};
    config.upstreams = {{"127.0.0.1", 5353}};
    auto server = Server::start(config);
    ASSERT_TRUE(server.has_value()) << server.error();
    auto lines = (*server)->startup_log();
    ASSERT_GE(lines.size(), 2u);
    EXPECT_EQ(lines[lines.size() - 2], "zones: internal (config), test (config)");
    EXPECT_EQ(lines.back(), "upstreams: 127.0.0.1:5353");
}

// Two whole servers: the second forwards to the first through
// MICRODNS_UPSTREAM, as a container would be configured.
TEST(ServerForwarding, ForwardsThroughMicrodnsUpstream) {
    Config upstream_config;
    upstream_config.bind_address = "127.0.0.1";
    upstream_config.dns_port = 0;
    upstream_config.http_port = 0;
    upstream_config.log_queries = false;
    auto upstream = Server::start(upstream_config);
    ASSERT_TRUE(upstream.has_value()) << upstream.error();
    auto created = http_request((*upstream)->http_port(), "POST", "/records",
                                R"({"name":"www.example","type":"A","address":"203.0.113.1"})");
    ASSERT_TRUE(created);
    ASSERT_EQ(created->status, 201);

    const std::string upstream_address = "127.0.0.1:" + std::to_string((*upstream)->dns_port());
    auto config = Config::from_env([&](std::string_view name) -> std::optional<std::string> {
        if (name == "MICRODNS_BIND") return "127.0.0.1";
        if (name == "MICRODNS_DNS_PORT" || name == "MICRODNS_HTTP_PORT") return "0";
        if (name == "MICRODNS_LOG_QUERIES") return "0";
        if (name == "MICRODNS_ZONES") return "internal";
        if (name == "MICRODNS_UPSTREAM") return upstream_address;
        return std::nullopt;
    });
    ASSERT_TRUE(config.has_value()) << config.error();
    auto server = Server::start(*config);
    ASSERT_TRUE(server.has_value()) << server.error();
    const std::uint16_t dns = (*server)->dns_port();
    const std::uint16_t http = (*server)->http_port();
    auto alias = http_request(http, "POST", "/records",
                              R"({"name":"alias.internal","type":"CNAME","target":"www.example"})");
    ASSERT_TRUE(alias);
    ASSERT_EQ(alias->status, 201);

    const auto ask = [&](const std::string& name) {
        auto reply = udp_exchange(dns, make_query(name, A));
        return reply ? decode_result(*reply) : std::nullopt;
    };
    const auto forwarded = ask("www.example");
    ASSERT_TRUE(forwarded);
    EXPECT_EQ(forwarded->header.rcode, 0);
    EXPECT_TRUE(forwarded->header.ra);
    ASSERT_EQ(forwarded->answers.size(), 1u);
    EXPECT_EQ(forwarded->answers[0].rdata, (test::Bytes{203, 0, 113, 1}));

    const auto chained = ask("alias.internal");
    ASSERT_TRUE(chained);
    EXPECT_EQ(chained->header.rcode, 0);
    EXPECT_FALSE(chained->header.aa);
    ASSERT_EQ(chained->answers.size(), 2u);
    EXPECT_EQ(chained->answers[1].rdata, (test::Bytes{203, 0, 113, 1}));

    // Inside a zone an unknown name is answered locally.
    const auto in_zone = ask("nope.internal");
    ASSERT_TRUE(in_zone);
    EXPECT_EQ(in_zone->header.rcode, 3);
    EXPECT_TRUE(in_zone->header.aa);

    auto queries = http_request(http, "GET", "/queries");
    ASSERT_TRUE(queries);
    ASSERT_EQ(queries->status, 200);
    const auto body = json::parse(queries->body);
    const auto& entries = body.is_array() ? body : body.at("queries");
    ASSERT_EQ(entries.size(), 3u);
    EXPECT_EQ(entries[0]["source"], "forwarded");
    EXPECT_EQ(entries[1]["source"], "forwarded");
    EXPECT_EQ(entries[2]["source"], "local");
}

// v3 spec §3.3: a record or zone added through the API shadows the cached
// answers it covers, so the next query is answered locally.
TEST(ServerForwarding, AddingARecordOrZoneShadowsCachedAnswers) {
    Config upstream_config;
    upstream_config.bind_address = "127.0.0.1";
    upstream_config.dns_port = 0;
    upstream_config.http_port = 0;
    upstream_config.log_queries = false;
    auto upstream = Server::start(upstream_config);
    ASSERT_TRUE(upstream.has_value()) << upstream.error();
    const std::uint16_t upstream_http = (*upstream)->http_port();
    for (const char* name : {"www.example", "other.example"}) {
        auto created = http_request(upstream_http, "POST", "/records",
                                    json{{"name", name}, {"type", "A"}, {"address", "203.0.113.1"}, {"ttl", 300}}
                                        .dump());
        ASSERT_TRUE(created);
        ASSERT_EQ(created->status, 201);
    }
    const auto upstream_queries = [&] {
        auto queries = http_request(upstream_http, "GET", "/queries");
        EXPECT_TRUE(queries);
        const auto body = json::parse(queries->body);
        return (body.is_array() ? body : body.at("queries")).size();
    };

    Config config;
    config.bind_address = "127.0.0.1";
    config.dns_port = 0;
    config.http_port = 0;
    config.log_queries = false;
    config.upstreams = {{"127.0.0.1", (*upstream)->dns_port()}};
    auto server = Server::start(config);
    ASSERT_TRUE(server.has_value()) << server.error();
    const std::uint16_t dns = (*server)->dns_port();
    const std::uint16_t http = (*server)->http_port();
    const auto ask = [&](const std::string& name) {
        auto reply = udp_exchange(dns, make_query(name, A));
        return reply ? decode_result(*reply) : std::nullopt;
    };

    for (const char* name : {"www.example", "other.example"}) {
        for (int i = 0; i < 2; ++i) {
            const auto answer = ask(name);
            ASSERT_TRUE(answer);
            ASSERT_EQ(answer->answers.size(), 1u);
        }
    }
    // The repeats came from the cache.
    EXPECT_EQ(upstream_queries(), 2u);
    Cache* cache = (*server)->cache();
    ASSERT_NE(cache, nullptr);
    const auto cached_names = [&] {
        std::vector<std::string> names;
        for (const CachedAnswer& answer : cache->list()) {
            names.push_back(answer.key.name);
        }
        return names;
    };
    EXPECT_EQ(cached_names(), (std::vector<std::string>{"other.example", "www.example"}));

    // A TXT record at the name shadows the cached A answer.
    auto txt = http_request(http, "POST", "/records",
                            R"({"name":"www.example","type":"TXT","text":"local"})");
    ASSERT_TRUE(txt);
    ASSERT_EQ(txt->status, 201);
    EXPECT_EQ(cached_names(), std::vector<std::string>{"other.example"});
    const auto nodata = ask("www.example");
    ASSERT_TRUE(nodata);
    EXPECT_TRUE(nodata->header.aa);
    EXPECT_EQ(nodata->header.rcode, 0);
    EXPECT_TRUE(nodata->answers.empty());

    // A zone shadows every cached answer at or below it.
    auto zone = http_request(http, "PUT", "/zones/example");
    ASSERT_TRUE(zone);
    ASSERT_EQ(zone->status / 100, 2);
    EXPECT_TRUE(cached_names().empty());
    const auto nxdomain = ask("other.example");
    ASSERT_TRUE(nxdomain);
    EXPECT_TRUE(nxdomain->header.aa);
    EXPECT_EQ(nxdomain->header.rcode, 3);

    EXPECT_EQ(upstream_queries(), 2u);
}
