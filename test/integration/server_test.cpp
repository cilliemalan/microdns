#include <gtest/gtest.h>

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <filesystem>
#include <string>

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
