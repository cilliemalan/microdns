#include <gtest/gtest.h>

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "dns_client.hpp"
#include "microdns/cache.hpp"
#include "microdns/dns_server.hpp"
#include "microdns/query_log_buffer.hpp"
#include "microdns/record.hpp"
#include "microdns/record_index.hpp"
#include "microdns/zone_set.hpp"

using namespace microdns;
using namespace std::chrono_literals;
using microdns::test::Bytes;
using microdns::test::decode_result;
using microdns::test::DnsResult;
using microdns::test::make_query;
using microdns::test::TcpDnsClient;
using microdns::test::udp_exchange;

namespace {

constexpr std::uint16_t A = 1;
constexpr std::uint16_t CNAME = 5;
constexpr std::uint16_t SOA = 6;
constexpr std::uint8_t servfail = 2;
constexpr std::uint8_t nxdomain = 3;

void add(RecordIndex& index, int& next_id, const std::string& name, const std::string& address) {
    Record r{.id = std::to_string(++next_id),
             .name = *DomainName::parse(name),
             .ttl = 60,
             .owner = {},
             .data = *Ipv4Address::parse(address)};
    ASSERT_TRUE(index.insert(std::move(r)));
}

void add_cname(RecordIndex& index, int& next_id, const std::string& name, const std::string& target) {
    Record r{.id = std::to_string(++next_id),
             .name = *DomainName::parse(name),
             .ttl = 60,
             .owner = {},
             .data = CnameData{*DomainName::parse(target)}};
    ASSERT_TRUE(index.insert(std::move(r)));
}

// A UDP port on 127.0.0.1 that nothing listens on: datagrams to it are
// refused with ICMP port unreachable.
std::uint16_t closed_udp_port() {
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    ::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof address);
    socklen_t length = sizeof address;
    ::getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length);
    ::close(fd);
    return ntohs(address.sin_port);
}

// A bound UDP socket that never answers.
class Blackhole {
public:
    Blackhole() {
        fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::bind(fd_, reinterpret_cast<sockaddr*>(&address), sizeof address);
        socklen_t length = sizeof address;
        ::getsockname(fd_, reinterpret_cast<sockaddr*>(&address), &length);
        port_ = ntohs(address.sin_port);
    }
    ~Blackhole() { ::close(fd_); }
    Blackhole(const Blackhole&) = delete;
    Blackhole& operator=(const Blackhole&) = delete;

    std::uint16_t port() const { return port_; }

private:
    int fd_ = -1;
    std::uint16_t port_ = 0;
};

// A microdns DNS server forwarding to a second in-process one.
class ForwardingTest : public ::testing::Test {
protected:
    ForwardingTest() {
        add(upstream_index_, next_id_, "www.example", "203.0.113.1");
        add(upstream_index_, next_id_, "api.test", "203.0.113.99");
        for (int i = 0; i < 40; ++i) {
            add(upstream_index_, next_id_, "big.example", "198.51.100." + std::to_string(i));
        }
        add(index_, next_id_, "api.test", "192.0.2.1");
        auto upstream = DnsServer::start(upstream_index_, {.bind_address = "127.0.0.1",
                                                           .port = 0,
                                                           .query_log = &upstream_log_});
        EXPECT_TRUE(upstream.has_value()) << upstream.error();
        upstream_ = std::move(*upstream);
    }

    Upstream upstream() const { return Upstream{"127.0.0.1", upstream_->port()}; }

    void start(std::vector<Upstream> upstreams, DnsServer::Options options = {}) {
        options.bind_address = "127.0.0.1";
        options.port = 0;
        options.zones = &zones_;
        options.upstreams = std::move(upstreams);
        auto server = DnsServer::start(index_, std::move(options));
        ASSERT_TRUE(server.has_value()) << server.error();
        server_ = std::move(*server);
    }

    void start() { start({upstream()}); }

    std::uint16_t port() const { return server_->port(); }

    std::optional<DnsResult> udp(const std::string& name, std::uint16_t type = A,
                                 const test::QueryOptions& options = {},
                                 std::chrono::milliseconds timeout = 2s) {
        const auto response = udp_exchange(port(), make_query(name, type, options), "127.0.0.1", timeout);
        if (!response) {
            return std::nullopt;
        }
        return decode_result(*response);
    }

    RecordIndex upstream_index_;
    RecordIndex index_;
    ZoneSet zones_;
    int next_id_ = 0;
    QueryLogBuffer upstream_log_{256}; // every query the upstream answered
    std::unique_ptr<DnsServer> upstream_;
    std::unique_ptr<DnsServer> server_;
};

} // namespace

TEST_F(ForwardingTest, ForwardsAnUnknownNameOverUdpWithTheClientsId) {
    start();
    const auto result = udp("www.example", A, {.id = 0x4242});
    ASSERT_TRUE(result);
    EXPECT_EQ(result->header.id, 0x4242);
    EXPECT_EQ(result->header.rcode, 0);
    EXPECT_TRUE(result->header.ra); // set although the upstream, having no upstream of its own, clears it
    ASSERT_EQ(result->answers.size(), 1u);
    EXPECT_EQ(result->answers[0].rdata, (Bytes{203, 0, 113, 1}));
}

TEST_F(ForwardingTest, ForwardsAnUpstreamNxdomain) {
    start();
    const auto result = udp("nowhere.example");
    ASSERT_TRUE(result);
    EXPECT_EQ(result->header.rcode, nxdomain);
}

TEST_F(ForwardingTest, ForwardsForATcpClient) {
    start();
    TcpDnsClient client(port());
    ASSERT_TRUE(client.connected());
    for (std::uint16_t id = 1; id <= 3; ++id) {
        const auto response = client.exchange(make_query("www.example", A, {.id = id}));
        ASSERT_TRUE(response);
        const auto result = decode_result(*response);
        ASSERT_TRUE(result);
        EXPECT_EQ(result->header.id, id);
        ASSERT_EQ(result->answers.size(), 1u);
    }
    // A local answer on the same connection still works.
    const auto local = client.exchange(make_query("api.test", A));
    ASSERT_TRUE(local);
    EXPECT_EQ(decode_result(*local)->answers.at(0).rdata, (Bytes{192, 0, 2, 1}));
}

TEST_F(ForwardingTest, LocalRecordsWinAndCarryRa) {
    start();
    const auto result = udp("api.test");
    ASSERT_TRUE(result);
    EXPECT_TRUE(result->header.aa);
    EXPECT_TRUE(result->header.ra);
    ASSERT_EQ(result->answers.size(), 1u);
    EXPECT_EQ(result->answers[0].rdata, (Bytes{192, 0, 2, 1}));
}

TEST_F(ForwardingTest, NamesInsideAZoneAreNotForwarded) {
    zones_.add(*DomainName::parse("example"), ZoneSource::config);
    start();
    const auto result = udp("www.example");
    ASSERT_TRUE(result);
    EXPECT_EQ(result->header.rcode, nxdomain);
    EXPECT_TRUE(result->header.aa);
    EXPECT_TRUE(result->header.ra);
    EXPECT_TRUE(result->answers.empty());
    ASSERT_EQ(result->authority.size(), 1u);
    EXPECT_EQ(result->authority[0].type, SOA);
}

TEST_F(ForwardingTest, EmptyNonTerminalsAboveLocalRecordsAreForwarded) {
    // api.test is local, which makes test and the root empty non-terminals
    // here; a validating client still needs their real answers (v4 spec §4).
    add(upstream_index_, next_id_, "test", "203.0.113.7");
    QueryLogBuffer log(16);
    start({upstream()}, {.query_log = &log});
    const test::QueryOptions dnssec{.edns_payload = 1232, .dnssec_ok = true};

    const auto parent = udp("test", A, dnssec);
    ASSERT_TRUE(parent);
    EXPECT_EQ(parent->header.rcode, 0);
    ASSERT_EQ(parent->answers.size(), 1u);
    EXPECT_EQ(parent->answers[0].rdata, (Bytes{203, 0, 113, 7}));

    TcpDnsClient client(port());
    ASSERT_TRUE(client.connected());
    const auto root = client.exchange(make_query("", 2 /* NS, at the root */, dnssec));
    ASSERT_TRUE(root);
    ASSERT_TRUE(decode_result(*root));

    const auto entries = log.list();
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[0].source, QuerySource::forwarded);
    EXPECT_EQ(entries[1].name, ".");
    EXPECT_EQ(entries[1].source, QuerySource::forwarded);
    const auto upstream_entries = upstream_log_.list();
    ASSERT_EQ(upstream_entries.size(), 2u);
    EXPECT_EQ(upstream_entries[1].name, ".");

    // The local record itself is still answered here.
    const auto local = udp("api.test", A, dnssec);
    ASSERT_TRUE(local);
    EXPECT_TRUE(local->header.aa);
    EXPECT_EQ(local->answers.at(0).rdata, (Bytes{192, 0, 2, 1}));
}

TEST_F(ForwardingTest, AReplyOverTheClientsLimitIsTruncated) {
    start();
    const auto small = udp("big.example");
    ASSERT_TRUE(small);
    EXPECT_TRUE(small->header.tc);
    EXPECT_TRUE(small->answers.empty());

    const auto large = udp("big.example", A, {.edns_payload = 4096});
    ASSERT_TRUE(large);
    EXPECT_FALSE(large->header.tc);
    EXPECT_EQ(large->answers.size(), 40u);
}

TEST_F(ForwardingTest, RetriesATruncatedUpstreamReplyOverTcp) {
    start();
    // Without EDNS the upstream's UDP reply is truncated at 512 bytes; the
    // TCP client still gets every record, so the retry went over TCP.
    TcpDnsClient client(port());
    ASSERT_TRUE(client.connected());
    const auto response = client.exchange(make_query("big.example", A));
    ASSERT_TRUE(response);
    const auto result = decode_result(*response);
    ASSERT_TRUE(result);
    EXPECT_FALSE(result->header.tc);
    EXPECT_EQ(result->answers.size(), 40u);
}

TEST_F(ForwardingTest, MovesPastARefusingUpstream) {
    start({Upstream{"127.0.0.1", closed_udp_port()}, upstream()});
    const auto began = std::chrono::steady_clock::now();
    const auto result = udp("www.example");
    ASSERT_TRUE(result);
    EXPECT_LT(std::chrono::steady_clock::now() - began, 1s); // no timeout waited
    ASSERT_EQ(result->answers.size(), 1u);
}

TEST_F(ForwardingTest, ServfailWhenTheOnlyUpstreamIsDown) {
    start({Upstream{"127.0.0.1", closed_udp_port()}});
    const auto result = udp("www.example");
    ASSERT_TRUE(result);
    EXPECT_EQ(result->header.rcode, servfail);
    EXPECT_TRUE(result->header.ra);
    EXPECT_FALSE(result->header.aa);
}

TEST_F(ForwardingTest, ServfailAfterAnUpstreamTimesOut) {
    Blackhole blackhole;
    start({Upstream{"127.0.0.1", blackhole.port()}});
    const auto began = std::chrono::steady_clock::now();
    const auto result = udp("www.example", A, {}, 4s);
    ASSERT_TRUE(result);
    EXPECT_EQ(result->header.rcode, servfail);
    EXPECT_GE(std::chrono::steady_clock::now() - began, 1900ms);
}

TEST_F(ForwardingTest, ServfailBeyondTheInFlightLimit) {
    Blackhole blackhole;
    start({Upstream{"127.0.0.1", blackhole.port()}}, {.max_forwarded_queries = 1});
    auto pending = std::async(std::launch::async, [&] { return udp("www.example", A, {.id = 1}, 4s); });
    std::this_thread::sleep_for(200ms); // let the first query go out

    const auto began = std::chrono::steady_clock::now();
    const auto refused = udp("other.example", A, {.id = 2});
    ASSERT_TRUE(refused);
    EXPECT_EQ(refused->header.id, 2);
    EXPECT_EQ(refused->header.rcode, servfail);
    EXPECT_LT(std::chrono::steady_clock::now() - began, 1s);

    const auto first = pending.get();
    ASSERT_TRUE(first);
    EXPECT_EQ(first->header.id, 1);
    EXPECT_EQ(first->header.rcode, servfail);
}

TEST_F(ForwardingTest, QueryLogMarksForwardedAnswers) {
    QueryLogBuffer log(16);
    start({upstream()}, {.query_log = &log});
    ASSERT_TRUE(udp("www.example"));
    ASSERT_TRUE(udp("api.test"));
    const auto entries = log.list();
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[0].name, "www.example");
    EXPECT_EQ(entries[0].source, QuerySource::forwarded);
    EXPECT_EQ(entries[0].answers, 1u);
    EXPECT_EQ(entries[1].name, "api.test");
    EXPECT_EQ(entries[1].source, QuerySource::local);
}

TEST_F(ForwardingTest, ATcpClientLeavingMidForwardCancelsItsQuery) {
    Blackhole blackhole;
    start({Upstream{"127.0.0.1", blackhole.port()}, upstream()}, {.max_forwarded_queries = 1});
    {
        TcpDnsClient client(port());
        ASSERT_TRUE(client.connected());
        ASSERT_TRUE(client.send(make_query("www.example", A)));
        std::this_thread::sleep_for(200ms);
        client.reset(); // aborted with the query outstanding
    }
    std::this_thread::sleep_for(200ms);
    // The cancelled query no longer counts against the limit of one.
    const auto result = udp("www.example", A, {}, 4s);
    ASSERT_TRUE(result);
    ASSERT_EQ(result->answers.size(), 1u);
    EXPECT_TRUE(server_->running());
}

TEST_F(ForwardingTest, AnswersATcpClientThatHalfClosesAfterItsQuery) {
    start();
    TcpDnsClient client(port());
    ASSERT_TRUE(client.connected());
    ASSERT_TRUE(client.send(make_query("www.example", A)));
    client.shutdown_write();
    const auto response = client.receive();
    ASSERT_TRUE(response);
    EXPECT_EQ(decode_result(*response)->answers.size(), 1u);
    EXPECT_TRUE(client.closed_by_peer());
}

TEST_F(ForwardingTest, ACnameToAnUpstreamNameIsCompletedUpstream) {
    add_cname(index_, next_id_, "alias.test", "www.example");
    QueryLogBuffer log(16);
    start({upstream()}, {.query_log = &log});

    const auto check = [](const DnsResult& result) {
        EXPECT_EQ(result.header.id, 0x4242);
        EXPECT_EQ(result.header.rcode, 0);
        EXPECT_FALSE(result.header.aa);
        EXPECT_TRUE(result.header.ra);
        ASSERT_EQ(result.answers.size(), 2u);
        EXPECT_EQ(result.answers[0].name, "alias.test");
        EXPECT_EQ(result.answers[0].type, CNAME);
        EXPECT_EQ(result.answers[1].name, "www.example");
        EXPECT_EQ(result.answers[1].type, A);
        EXPECT_EQ(result.answers[1].rdata, (Bytes{203, 0, 113, 1}));
    };
    const auto over_udp = udp("alias.test", A, {.id = 0x4242});
    ASSERT_TRUE(over_udp);
    check(*over_udp);

    TcpDnsClient client(port());
    ASSERT_TRUE(client.connected());
    const auto response = client.exchange(make_query("alias.test", A, {.id = 0x4242}));
    ASSERT_TRUE(response);
    const auto over_tcp = decode_result(*response);
    ASSERT_TRUE(over_tcp);
    check(*over_tcp);

    const auto entries = log.list();
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[0].source, QuerySource::forwarded);
    EXPECT_EQ(entries[0].answers, 2u);
}

TEST_F(ForwardingTest, ACnameChainTakesTheUpstreamsNxdomain) {
    add_cname(index_, next_id_, "alias.test", "nowhere.example");
    start();
    const auto result = udp("alias.test");
    ASSERT_TRUE(result);
    EXPECT_EQ(result->header.rcode, nxdomain);
    EXPECT_FALSE(result->header.aa);
    ASSERT_EQ(result->answers.size(), 1u);
    EXPECT_EQ(result->answers[0].type, CNAME);
}

TEST_F(ForwardingTest, ACnameChainIsServfailWhenTheUpstreamIsDown) {
    add_cname(index_, next_id_, "alias.test", "www.example");
    start({Upstream{"127.0.0.1", closed_udp_port()}});
    const auto result = udp("alias.test");
    ASSERT_TRUE(result);
    EXPECT_EQ(result->header.rcode, servfail);
    EXPECT_FALSE(result->header.aa);
    EXPECT_TRUE(result->header.ra);
    ASSERT_EQ(result->answers.size(), 1u);
    EXPECT_EQ(result->answers[0].name, "alias.test");
    EXPECT_EQ(result->answers[0].type, CNAME);
}

// --- The answer cache (v3 spec §3) ---

namespace {

constexpr std::uint16_t ANY = 255;

// A cache on the real clock shifted by a number of seconds the test moves
// forward; the DNS thread reads it while the test thread changes it.
class ShiftedClock {
public:
    Cache::Clock clock() {
        return [this] {
            const auto shift = std::chrono::seconds(seconds_.load());
            return Cache::Time{std::chrono::steady_clock::now() + shift, std::chrono::system_clock::now() + shift};
        };
    }
    void advance(std::chrono::seconds by) { seconds_ += by.count(); }

private:
    std::atomic<std::int64_t> seconds_{0};
};

class CachingTest : public ForwardingTest {
protected:
    void start_cached(DnsServer::Options options = {}) {
        options.cache = &cache_;
        start({upstream()}, std::move(options));
    }

    // Queries the upstream answered for `name`. Waits briefly for the count
    // to reach `expected`, since the upstream logs just after it replies.
    std::size_t upstream_queries(const std::string& name, std::size_t expected) const {
        const auto deadline = std::chrono::steady_clock::now() + 200ms;
        QueryLogFilter filter;
        filter.name = name;
        for (;;) {
            const std::size_t count = upstream_log_.list(filter).size();
            if (count >= expected || std::chrono::steady_clock::now() >= deadline) {
                return count;
            }
            std::this_thread::sleep_for(5ms);
        }
    }

    ShiftedClock clock_;
    Cache cache_{100, 300, clock_.clock()};
};

} // namespace

TEST_F(CachingTest, ARepeatQueryDoesNotReachTheUpstream) {
    QueryLogBuffer log(16);
    start_cached({.query_log = &log});

    const auto first = udp("www.example", A, {.id = 1});
    ASSERT_TRUE(first);
    clock_.advance(10s);
    const auto second = udp("WWW.example", A, {.id = 2, .rd = false, .edns_payload = 1232});
    ASSERT_TRUE(second);
    EXPECT_EQ(upstream_queries("www.example", 2), 1u);

    EXPECT_EQ(second->header.id, 2);
    EXPECT_FALSE(second->header.rd);
    EXPECT_TRUE(second->header.ra);
    EXPECT_FALSE(second->header.aa);
    EXPECT_EQ(second->header.rcode, 0);
    ASSERT_EQ(second->answers.size(), 1u);
    EXPECT_EQ(second->answers[0].rdata, (Bytes{203, 0, 113, 1}));
    // 60 from the upstream, 10 s later; 49 when the clamp to `remaining`
    // sees the few milliseconds past those 10 s.
    EXPECT_GE(second->answers[0].ttl, 49u);
    EXPECT_LE(second->answers[0].ttl, 50u);

    // Also over TCP.
    TcpDnsClient client(port());
    ASSERT_TRUE(client.connected());
    const auto over_tcp = client.exchange(make_query("www.example", A, {.id = 3}));
    ASSERT_TRUE(over_tcp);
    EXPECT_EQ(decode_result(*over_tcp)->answers.size(), 1u);
    EXPECT_EQ(upstream_queries("www.example", 2), 1u);

    const auto entries = log.list();
    ASSERT_EQ(entries.size(), 3u);
    EXPECT_EQ(entries[0].source, QuerySource::forwarded);
    EXPECT_EQ(entries[1].source, QuerySource::cached);
    EXPECT_EQ(entries[1].answers, 1u);
    EXPECT_EQ(entries[2].source, QuerySource::cached);
    EXPECT_EQ(entries[2].transport, Transport::tcp);
}

TEST_F(CachingTest, ACachedAnswerExpires) {
    start_cached();
    ASSERT_TRUE(udp("www.example"));
    clock_.advance(59s);
    ASSERT_TRUE(udp("www.example"));
    EXPECT_EQ(upstream_queries("www.example", 2), 1u);
    clock_.advance(1s);
    ASSERT_TRUE(udp("www.example"));
    EXPECT_EQ(upstream_queries("www.example", 2), 2u);
}

TEST_F(CachingTest, DoCdAndAnyQueriesBypassTheCache) {
    QueryLogBuffer log(16);
    start_cached({.query_log = &log});
    const std::vector<std::pair<std::uint16_t, test::QueryOptions>> queries = {
        {A, {.edns_payload = 1232, .dnssec_ok = true}},
        {A, {.cd = true}},
        {ANY, {}},
    };
    std::size_t expected = 0;
    for (const auto& [type, options] : queries) {
        ASSERT_TRUE(udp("www.example", type, options));
        ASSERT_TRUE(udp("www.example", type, options));
        expected += 2;
        EXPECT_EQ(upstream_queries("www.example", expected), expected);
    }
    for (const auto& entry : log.list()) {
        EXPECT_EQ(entry.source, QuerySource::forwarded);
    }
    // Their replies were not cached either: a plain query is forwarded.
    ASSERT_TRUE(udp("www.example"));
    EXPECT_EQ(upstream_queries("www.example", expected + 1), expected + 1);
    EXPECT_EQ(cache_.size(), 1u);
}

TEST_F(CachingTest, ACnameChainIsCompletedFromTheCache) {
    add_cname(index_, next_id_, "alias.test", "www.example");
    QueryLogBuffer log(16);
    start_cached({.query_log = &log});
    ASSERT_TRUE(udp("www.example"));
    const auto result = udp("alias.test");
    ASSERT_TRUE(result);
    EXPECT_EQ(upstream_queries("www.example", 2), 1u);
    ASSERT_EQ(result->answers.size(), 2u);
    EXPECT_EQ(result->answers[0].type, CNAME);
    EXPECT_EQ(result->answers[1].rdata, (Bytes{203, 0, 113, 1}));
    EXPECT_FALSE(result->header.aa);
    const auto entries = log.list();
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[1].source, QuerySource::cached);
    EXPECT_EQ(entries[1].answers, 2u);
}

TEST_F(CachingTest, AReplyAfterAGenerationChangeIsNotCached) {
    Blackhole blackhole;
    // The first upstream never answers, so the forward is still in flight
    // when the generation changes.
    start({Upstream{"127.0.0.1", blackhole.port()}, upstream()}, {.cache = &cache_});
    auto pending = std::async(std::launch::async, [this] { return udp("www.example", A, {}, 5s); });
    std::this_thread::sleep_for(300ms);
    cache_.advance_generation();
    const auto result = pending.get();
    ASSERT_TRUE(result); // the client still gets its answer
    EXPECT_EQ(result->answers.size(), 1u);
    EXPECT_EQ(cache_.size(), 0u);
}

TEST_F(CachingTest, WithoutAnUpstreamTheCacheIsUnused) {
    start({}, {.cache = &cache_});
    const auto result = udp("api.test");
    ASSERT_TRUE(result);
    EXPECT_EQ(cache_.size(), 0u);
}
