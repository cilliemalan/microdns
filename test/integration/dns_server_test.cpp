#include <gtest/gtest.h>

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "dns_client.hpp"
#include "microdns/dns_server.hpp"
#include "microdns/record.hpp"
#include "microdns/record_index.hpp"

using namespace microdns;
using namespace std::chrono_literals;
using microdns::test::Bytes;
using microdns::test::decode_result;
using microdns::test::make_query;
using microdns::test::TcpDnsClient;
using microdns::test::udp_exchange;

namespace {

constexpr std::uint16_t A = 1;

class DnsServerTest : public ::testing::Test {
protected:
    DnsServerTest() {
        add("api.test", "192.0.2.1");
        for (int i = 0; i < 40; ++i) {
            add("big.test", "198.51.100." + std::to_string(i));
        }
    }

    void add(const std::string& name, const std::string& address) {
        Record r{.id = std::to_string(++next_id_),
                 .name = *DomainName::parse(name),
                 .ttl = 60,
                 .owner = {},
                 .data = *Ipv4Address::parse(address)};
        ASSERT_TRUE(index_.insert(std::move(r)));
    }

    void start(DnsServer::Options options = {}) {
        if (options.bind_address == "0.0.0.0") {
            options.bind_address = "127.0.0.1";
        }
        options.port = 0;
        auto server = DnsServer::start(index_, std::move(options));
        ASSERT_TRUE(server.has_value()) << server.error();
        server_ = std::move(*server);
    }

    std::uint16_t port() const { return server_->port(); }

    RecordIndex index_;
    int next_id_ = 0;
    std::unique_ptr<DnsServer> server_;
};

struct LogCapture {
    std::mutex mutex;
    std::vector<std::string> lines;

    DnsServer::LogSink sink() {
        return [this](std::string_view line) {
            std::lock_guard lock(mutex);
            lines.emplace_back(line);
        };
    }
    std::vector<std::string> snapshot() {
        std::lock_guard lock(mutex);
        return lines;
    }
};

bool ipv6_loopback_available() {
    const int fd = ::socket(AF_INET6, SOCK_DGRAM, 0);
    if (fd < 0) {
        return false;
    }
    sockaddr_in6 address{};
    address.sin6_family = AF_INET6;
    address.sin6_addr = in6addr_loopback;
    const bool ok = ::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0;
    ::close(fd);
    return ok;
}

} // namespace

TEST_F(DnsServerTest, AnswersUdpOnAnEphemeralPort) {
    start();
    EXPECT_NE(port(), 0);
    const auto response = udp_exchange(port(), make_query("api.test", A));
    ASSERT_TRUE(response);
    const auto result = decode_result(*response);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->header.id, 0x1234);
    EXPECT_TRUE(result->header.qr);
    ASSERT_EQ(result->answers.size(), 1u);
    EXPECT_EQ(result->answers[0].rdata, (Bytes{192, 0, 2, 1}));
}

TEST_F(DnsServerTest, UdpTruncatesAndTcpSendsEverythingOnTheSamePort) {
    start();
    const auto udp = udp_exchange(port(), make_query("big.test", A));
    ASSERT_TRUE(udp);
    EXPECT_TRUE(decode_result(*udp)->header.tc);

    TcpDnsClient client(port());
    ASSERT_TRUE(client.connected());
    const auto tcp = client.exchange(make_query("big.test", A));
    ASSERT_TRUE(tcp);
    const auto result = decode_result(*tcp);
    ASSERT_TRUE(result);
    EXPECT_FALSE(result->header.tc);
    EXPECT_EQ(result->answers.size(), 40u);
}

TEST_F(DnsServerTest, UdpUsesTheClientsEdnsLimit) {
    start();
    const auto response = udp_exchange(port(), make_query("big.test", A, {.edns_payload = 1232}));
    ASSERT_TRUE(response);
    const auto result = decode_result(*response);
    EXPECT_FALSE(result->header.tc);
    EXPECT_EQ(result->answers.size(), 40u);
}

TEST_F(DnsServerTest, TcpCarriesSeveralQueriesPerConnection) {
    start();
    TcpDnsClient client(port());
    ASSERT_TRUE(client.connected());
    for (std::uint16_t id = 1; id <= 3; ++id) {
        const auto response = client.exchange(make_query("api.test", A, {.id = id}));
        ASSERT_TRUE(response);
        EXPECT_EQ(decode_result(*response)->header.id, id);
    }
}

TEST_F(DnsServerTest, TcpHandlesQueriesSplitAndBatchedAcrossWrites) {
    start();
    TcpDnsClient client(port());
    ASSERT_TRUE(client.connected());

    // One query sent a byte at a time.
    const Bytes query = make_query("api.test", A, {.id = 7});
    Bytes framed{0, static_cast<std::uint8_t>(query.size())};
    framed.insert(framed.end(), query.begin(), query.end());
    for (const auto byte : framed) {
        ASSERT_TRUE(client.send_raw({byte}));
        std::this_thread::sleep_for(1ms);
    }
    auto response = client.receive();
    ASSERT_TRUE(response);
    EXPECT_EQ(decode_result(*response)->header.id, 7);

    // Two queries in one write.
    Bytes both;
    for (std::uint16_t id : {8, 9}) {
        const Bytes q = make_query("api.test", A, {.id = id});
        both.push_back(0);
        both.push_back(static_cast<std::uint8_t>(q.size()));
        both.insert(both.end(), q.begin(), q.end());
    }
    ASSERT_TRUE(client.send_raw(both));
    for (std::uint16_t id : {8, 9}) {
        response = client.receive();
        ASSERT_TRUE(response);
        EXPECT_EQ(decode_result(*response)->header.id, id);
    }
}

TEST_F(DnsServerTest, ReportsWhetherItsThreadIsRunning) {
    start();
    EXPECT_TRUE(server_->running());
    server_->stop();
    EXPECT_FALSE(server_->running());
    server_->stop();
    EXPECT_FALSE(server_->running());
}

TEST_F(DnsServerTest, MalformedQueriesGetFormerrAndShortOnesAreDropped) {
    start();
    Bytes truncated = make_query("api.test", A);
    truncated.resize(14);
    const auto formerr = udp_exchange(port(), truncated);
    ASSERT_TRUE(formerr);
    EXPECT_EQ(decode_result(*formerr)->header.rcode, 1);
    EXPECT_FALSE(decode_result(*formerr)->header.aa);

    EXPECT_FALSE(udp_exchange(port(), Bytes{1, 2, 3}, "127.0.0.1", 200ms));
    // The server keeps going.
    EXPECT_TRUE(udp_exchange(port(), make_query("api.test", A)));
}

TEST_F(DnsServerTest, ClosesIdleTcpConnections) {
    start({.tcp_idle_timeout = 200ms});
    TcpDnsClient client(port(), "127.0.0.1", 2s);
    ASSERT_TRUE(client.connected());
    ASSERT_TRUE(client.exchange(make_query("api.test", A)));
    const auto before = std::chrono::steady_clock::now();
    EXPECT_TRUE(client.closed_by_peer());
    EXPECT_LT(std::chrono::steady_clock::now() - before, 1500ms);
}

TEST_F(DnsServerTest, AcceptsAndClosesConnectionsBeyondTheCap) {
    start({.max_tcp_connections = 2});
    std::optional<TcpDnsClient> first(std::in_place, port());
    TcpDnsClient second(port());
    ASSERT_TRUE(first->exchange(make_query("api.test", A)));
    ASSERT_TRUE(second.exchange(make_query("api.test", A)));

    TcpDnsClient third(port());
    ASSERT_TRUE(third.connected());
    EXPECT_TRUE(third.closed_by_peer());

    // Closing one frees a slot.
    first.reset();
    for (int attempt = 0; attempt < 50; ++attempt) {
        TcpDnsClient fourth(port());
        if (fourth.exchange(make_query("api.test", A))) {
            SUCCEED();
            return;
        }
        std::this_thread::sleep_for(20ms);
    }
    ADD_FAILURE() << "no slot freed after closing a connection";
}

TEST_F(DnsServerTest, LogsEveryAnsweredQuery) {
    LogCapture log;
    start({.log = log.sink()});
    ASSERT_TRUE(udp_exchange(port(), make_query("api.test", A)));
    EXPECT_FALSE(udp_exchange(port(), Bytes{1, 2, 3}, "127.0.0.1", 200ms));
    TcpDnsClient client(port());
    ASSERT_TRUE(client.exchange(make_query("nope.test", 16)));

    const auto lines = log.snapshot();
    ASSERT_EQ(lines.size(), 2u);
    EXPECT_TRUE(lines[0].starts_with("query client=127.0.0.1:")) << lines[0];
    EXPECT_TRUE(lines[0].ends_with(" proto=udp name=api.test type=A rcode=NOERROR answers=1 source=local"))
        << lines[0];
    EXPECT_TRUE(lines[1].ends_with(" proto=tcp name=nope.test type=TXT rcode=NXDOMAIN answers=0 source=local"))
        << lines[1];
}

TEST_F(DnsServerTest, DualStackServesIpv4AndIpv6) {
    if (!ipv6_loopback_available()) {
        GTEST_SKIP() << "no IPv6 loopback";
    }
    LogCapture log;
    start({.bind_address = "::", .log = log.sink()});
    EXPECT_TRUE(udp_exchange(port(), make_query("api.test", A), "127.0.0.1"));
    EXPECT_TRUE(udp_exchange(port(), make_query("api.test", A), "::1"));
    TcpDnsClient v4(port(), "127.0.0.1");
    EXPECT_TRUE(v4.exchange(make_query("api.test", A)));
    TcpDnsClient v6(port(), "::1");
    EXPECT_TRUE(v6.exchange(make_query("api.test", A)));

    const auto lines = log.snapshot();
    ASSERT_EQ(lines.size(), 4u);
    EXPECT_TRUE(lines[0].starts_with("query client=127.0.0.1:")) << lines[0];
    EXPECT_TRUE(lines[1].starts_with("query client=[::1]:")) << lines[1];
}

// 127.0.0.2 is a host address other than the default 127.0.0.1: without
// packet info the kernel would answer a wildcard socket's query from 127.0.0.1.
TEST_F(DnsServerTest, UdpRepliesFromTheAddressTheQueryArrivedAt) {
    auto server = DnsServer::start(index_, {.bind_address = "0.0.0.0", .port = 0});
    ASSERT_TRUE(server.has_value()) << server.error();
    for (const std::string address : {"127.0.0.1", "127.0.0.2"}) {
        const auto reply =
            microdns::test::udp_exchange_from((*server)->port(), make_query("api.test", A), address);
        ASSERT_TRUE(reply) << address;
        EXPECT_EQ(reply->source, address);
        EXPECT_EQ(decode_result(reply->message)->answers.size(), 1u);
    }
}

TEST_F(DnsServerTest, DualStackUdpRepliesFromTheAddressTheQueryArrivedAt) {
    if (!ipv6_loopback_available()) {
        GTEST_SKIP() << "no IPv6 loopback";
    }
    auto server = DnsServer::start(index_, {.bind_address = "::", .port = 0});
    ASSERT_TRUE(server.has_value()) << server.error();
    for (const std::string address : {"127.0.0.1", "127.0.0.2", "::1"}) {
        const auto reply =
            microdns::test::udp_exchange_from((*server)->port(), make_query("api.test", A), address);
        ASSERT_TRUE(reply) << address;
        EXPECT_EQ(reply->source, address);
    }
}

TEST_F(DnsServerTest, ReportsBindFailures) {
    start();
    auto clash = DnsServer::start(index_, {.bind_address = "127.0.0.1", .port = port()});
    ASSERT_FALSE(clash.has_value());
    EXPECT_NE(clash.error().find("127.0.0.1"), std::string::npos) << clash.error();

    auto invalid = DnsServer::start(index_, {.bind_address = "not-an-address", .port = 0});
    ASSERT_FALSE(invalid.has_value());
    EXPECT_NE(invalid.error().find("not-an-address"), std::string::npos) << invalid.error();
}

TEST_F(DnsServerTest, StopsPromptlyWithOpenConnectionsAndIsIdempotent) {
    start();
    TcpDnsClient client(port());
    ASSERT_TRUE(client.exchange(make_query("api.test", A)));
    const auto before = std::chrono::steady_clock::now();
    server_->stop();
    EXPECT_LT(std::chrono::steady_clock::now() - before, 500ms);
    EXPECT_TRUE(client.closed_by_peer());
    server_->stop();
    EXPECT_FALSE(udp_exchange(port(), make_query("api.test", A), "127.0.0.1", 200ms));
}
