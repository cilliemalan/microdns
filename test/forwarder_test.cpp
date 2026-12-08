#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <optional>
#include <variant>
#include <vector>

#include "microdns/dns_header.hpp"
#include "microdns/dns_opt.hpp"
#include "microdns/dns_question.hpp"
#include "microdns/forwarder.hpp"
#include "microdns/record_type.hpp"

using namespace microdns;

namespace {

using Bytes = std::vector<std::uint8_t>;
using namespace std::chrono_literals;

constexpr std::uint16_t A = type_code(RecordType::A);
const WireName example{{"www", "Example", "com"}};
const Upstream first{"192.0.2.1", 53};
const Upstream second{"2001:db8::2", 5353};

Bytes make_query(const WireName& name, std::uint16_t type, std::uint16_t id, bool edns = false) {
    ByteWriter writer;
    NameCompressor compressor;
    Header header;
    header.id = id;
    header.rd = true;
    header.qdcount = 1;
    header.arcount = edns ? 1 : 0;
    encode_header(writer, header);
    encode_question(writer, compressor, Question{name, type, class_in});
    if (edns) {
        writer.u8(0);
        writer.u16(type_opt);
        writer.u16(1232);
        writer.u32(0);
        writer.u16(0);
    }
    return writer.take();
}

std::uint16_t id_of(const Bytes& message) {
    return static_cast<std::uint16_t>((message[0] << 8) | message[1]);
}

// What a fake upstream sends back for `query`: the same question, QR set, one
// marker byte after the question so relaying "as received" is visible.
struct ReplyOptions {
    std::optional<std::uint16_t> id; // default: the query's
    bool qr = true;
    bool tc = false;
    std::optional<WireName> name; // default: the query's
    std::optional<std::uint16_t> type;
    Rcode rcode = Rcode::noerror;
};

ReplyOptions with_id(std::uint16_t id) { ReplyOptions o; o.id = id; return o; }
ReplyOptions not_response() { ReplyOptions o; o.qr = false; return o; }
ReplyOptions truncated() { ReplyOptions o; o.tc = true; return o; }
ReplyOptions named(WireName name) { ReplyOptions o; o.name = std::move(name); return o; }
ReplyOptions typed(std::uint16_t type) { ReplyOptions o; o.type = type; return o; }
ReplyOptions rcode(Rcode rcode) { ReplyOptions o; o.rcode = rcode; return o; }

Bytes make_reply(const Bytes& query, const ReplyOptions& options = {}) {
    ByteReader reader(query);
    const Header received = *decode_header(reader);
    const Question question = *decode_question(reader);
    ByteWriter writer;
    NameCompressor compressor;
    Header header;
    header.id = options.id.value_or(received.id);
    header.qr = options.qr;
    header.tc = options.tc;
    header.rd = received.rd;
    header.ra = true;
    header.rcode = static_cast<std::uint8_t>(options.rcode);
    header.qdcount = 1;
    encode_header(writer, header);
    encode_question(writer, compressor,
                    Question{options.name.value_or(question.name), options.type.value_or(question.type),
                             question.qclass});
    writer.u8(0xab);
    return writer.take();
}

// IDs handed out in order, so each attempt's ID is known.
struct Ids {
    std::uint16_t next = 1000;
    Forwarder::RandomId fn() {
        return [this] { return next++; };
    }
};

const Forwarder::Send& as_send(const Forwarder::Action& action) {
    EXPECT_TRUE(std::holds_alternative<Forwarder::Send>(action));
    return std::get<Forwarder::Send>(action);
}

const Forwarder::Finish& as_finish(const Forwarder::Action& action) {
    EXPECT_TRUE(std::holds_alternative<Forwarder::Finish>(action));
    return std::get<Forwarder::Finish>(action);
}

const Forwarder::Clock::time_point t0{};

class ForwarderTest : public ::testing::Test {
protected:
    Ids ids;
    Forwarder forwarder{{first, second}, ids.fn()};
    Bytes query = make_query(example, A, 0x1234, true);
};

} // namespace

TEST_F(ForwarderTest, FirstSendGoesToTheFirstUpstreamOverUdpWithARandomId) {
    const auto send = as_send(forwarder.start(query, t0));
    EXPECT_EQ(send.upstream, 0u);
    EXPECT_EQ(send.transport, Transport::udp);
    EXPECT_EQ(id_of(send.message), 1000);
    // Everything but the ID is forwarded as received, EDNS included.
    Bytes expected = query;
    expected[0] = send.message[0];
    expected[1] = send.message[1];
    EXPECT_EQ(send.message, expected);
    EXPECT_EQ(forwarder.in_flight(), 1u);
    EXPECT_EQ(forwarder.next_deadline(), t0 + Forwarder::attempt_timeout);
}

TEST_F(ForwarderTest, AMatchingReplyIsRelayedWithTheClientId) {
    const auto send = as_send(forwarder.start(query, t0));
    const Bytes reply = make_reply(send.message, rcode(Rcode::nxdomain));
    const auto action = forwarder.on_reply(send.id, first, Transport::udp, reply, t0 + 10ms);
    ASSERT_TRUE(action);
    const auto& finish = as_finish(*action);
    EXPECT_EQ(finish.id, send.id);
    ASSERT_TRUE(finish.reply);
    Bytes expected = reply;
    expected[0] = 0x12;
    expected[1] = 0x34;
    EXPECT_EQ(*finish.reply, expected);
    EXPECT_EQ(forwarder.in_flight(), 0u);
    EXPECT_EQ(forwarder.next_deadline(), std::nullopt);
}

TEST_F(ForwarderTest, TheQuestionMatchesWhateverTheLetterCase) {
    const auto send = as_send(forwarder.start(query, t0));
    const Bytes reply = make_reply(send.message, named(WireName{{"WWW", "example", "COM"}}));
    const auto action = forwarder.on_reply(send.id, first, Transport::udp, reply, t0);
    ASSERT_TRUE(action);
    EXPECT_TRUE(as_finish(*action).reply);
}

TEST_F(ForwarderTest, RepliesThatDoNotMatchAreIgnored) {
    const auto send = as_send(forwarder.start(query, t0));
    const std::vector<Bytes> wrong = {
        make_reply(send.message, with_id(static_cast<std::uint16_t>(id_of(send.message) + 1))),
        make_reply(send.message, with_id(0x1234)), // the client's ID, not ours
        make_reply(send.message, not_response()),
        make_reply(send.message, named(WireName{{"other", "com"}})),
        make_reply(send.message, typed(28)),
        Bytes{0x03, 0xe8, 0x80},
        Bytes{},
    };
    for (const Bytes& reply : wrong) {
        EXPECT_EQ(forwarder.on_reply(send.id, first, Transport::udp, reply, t0), std::nullopt);
    }
    const Bytes good = make_reply(send.message);
    // From another address, another port, or over the wrong transport.
    EXPECT_EQ(forwarder.on_reply(send.id, Upstream{"192.0.2.9", 53}, Transport::udp, good, t0), std::nullopt);
    EXPECT_EQ(forwarder.on_reply(send.id, Upstream{"192.0.2.1", 54}, Transport::udp, good, t0), std::nullopt);
    EXPECT_EQ(forwarder.on_reply(send.id, first, Transport::tcp, good, t0), std::nullopt);
    // For a query that does not exist.
    EXPECT_EQ(forwarder.on_reply(send.id + 100, first, Transport::udp, good, t0), std::nullopt);
    // Still waiting; the genuine reply is accepted.
    EXPECT_EQ(forwarder.in_flight(), 1u);
    const auto action = forwarder.on_reply(send.id, first, Transport::udp, good, t0);
    ASSERT_TRUE(action);
    EXPECT_TRUE(as_finish(*action).reply);
}

TEST_F(ForwarderTest, TheSenderAddressIsComparedByValue) {
    Forwarder v6({Upstream{"2001:db8::2", 53}}, ids.fn());
    const auto send = as_send(v6.start(query, t0));
    const auto action = v6.on_reply(send.id, Upstream{"2001:0db8:0:0::0002", 53}, Transport::udp,
                                    make_reply(send.message), t0);
    ASSERT_TRUE(action);
    EXPECT_TRUE(as_finish(*action).reply);
}

TEST_F(ForwarderTest, ATimeoutMovesOnToTheNextUpstreamWithANewId) {
    const auto send = as_send(forwarder.start(query, t0));
    EXPECT_TRUE(forwarder.expire(t0 + 1999ms).empty());
    const auto actions = forwarder.expire(t0 + 2000ms);
    ASSERT_EQ(actions.size(), 1u);
    const auto& next = as_send(actions[0]);
    EXPECT_EQ(next.id, send.id);
    EXPECT_EQ(next.upstream, 1u);
    EXPECT_EQ(next.transport, Transport::udp);
    EXPECT_EQ(id_of(next.message), 1001);
    EXPECT_EQ(forwarder.next_deadline(), t0 + 4000ms);
    // A late reply from the first upstream no longer counts.
    EXPECT_EQ(forwarder.on_reply(send.id, first, Transport::udp, make_reply(send.message), t0 + 2100ms),
              std::nullopt);
    const auto action =
        forwarder.on_reply(send.id, second, Transport::udp, make_reply(next.message), t0 + 2100ms);
    ASSERT_TRUE(action);
    EXPECT_EQ(id_of(*as_finish(*action).reply), 0x1234);
}

TEST_F(ForwarderTest, WhenEveryUpstreamTimesOutTheQueryFailsWithServfail) {
    const auto send = as_send(forwarder.start(query, t0));
    ASSERT_EQ(forwarder.expire(t0 + 2s).size(), 1u);
    const auto actions = forwarder.expire(t0 + 4s);
    ASSERT_EQ(actions.size(), 1u);
    EXPECT_EQ(as_finish(actions[0]), (Forwarder::Finish{send.id, std::nullopt}));
    EXPECT_EQ(forwarder.in_flight(), 0u);
    EXPECT_TRUE(forwarder.expire(t0 + 10s).empty());
}

TEST_F(ForwarderTest, ASocketErrorMovesOnAtOnce) {
    const auto send = as_send(forwarder.start(query, t0));
    const auto next = forwarder.on_error(send.id, t0 + 5ms);
    ASSERT_TRUE(next);
    EXPECT_EQ(as_send(*next).upstream, 1u);
    EXPECT_EQ(forwarder.next_deadline(), t0 + 5ms + Forwarder::attempt_timeout);
    const auto last = forwarder.on_error(send.id, t0 + 6ms);
    ASSERT_TRUE(last);
    EXPECT_EQ(as_finish(*last), (Forwarder::Finish{send.id, std::nullopt}));
    EXPECT_EQ(forwarder.on_error(send.id, t0 + 7ms), std::nullopt);
}

TEST_F(ForwarderTest, ATruncatedUdpReplyIsRetriedOverTcpToTheSameUpstream) {
    const auto send = as_send(forwarder.start(query, t0));
    const auto retry = forwarder.on_reply(send.id, first, Transport::udp,
                                          make_reply(send.message, truncated()), t0 + 1500ms);
    ASSERT_TRUE(retry);
    const auto& tcp = as_send(*retry);
    EXPECT_EQ(tcp.upstream, 0u);
    EXPECT_EQ(tcp.transport, Transport::tcp);
    EXPECT_EQ(id_of(tcp.message), 1001);
    // A further 2 seconds, counted from the truncated reply.
    EXPECT_EQ(forwarder.next_deadline(), t0 + 3500ms);
    // A UDP reply no longer counts.
    EXPECT_EQ(forwarder.on_reply(send.id, first, Transport::udp, make_reply(tcp.message), t0 + 1600ms),
              std::nullopt);
    const Bytes full = make_reply(tcp.message);
    const auto action = forwarder.on_reply(send.id, first, Transport::tcp, full, t0 + 1700ms);
    ASSERT_TRUE(action);
    EXPECT_EQ(as_finish(*action).reply->size(), full.size());
}

TEST_F(ForwarderTest, ATcpRetryThatTimesOutMovesOnToTheNextUpstreamOverUdp) {
    const auto send = as_send(forwarder.start(query, t0));
    forwarder.on_reply(send.id, first, Transport::udp, make_reply(send.message, truncated()), t0);
    const auto actions = forwarder.expire(t0 + 2s);
    ASSERT_EQ(actions.size(), 1u);
    EXPECT_EQ(as_send(actions[0]).upstream, 1u);
    EXPECT_EQ(as_send(actions[0]).transport, Transport::udp);
}

TEST_F(ForwarderTest, ATruncatedTcpReplyIsRelayedAsIs) {
    const auto send = as_send(forwarder.start(query, t0));
    const auto tcp = as_send(*forwarder.on_reply(send.id, first, Transport::udp,
                                                 make_reply(send.message, truncated()), t0));
    const auto action =
        forwarder.on_reply(send.id, first, Transport::tcp, make_reply(tcp.message, truncated()), t0);
    ASSERT_TRUE(action);
    EXPECT_TRUE(as_finish(*action).reply);
}

TEST_F(ForwarderTest, QueriesAreIndependent) {
    const auto a = as_send(forwarder.start(query, t0));
    const auto b = as_send(forwarder.start(make_query(example, 28, 0x5678), t0 + 1s));
    EXPECT_NE(a.id, b.id);
    EXPECT_EQ(forwarder.in_flight(), 2u);
    EXPECT_EQ(forwarder.next_deadline(), t0 + 2s);
    // The reply for b does not satisfy a.
    EXPECT_EQ(forwarder.on_reply(a.id, first, Transport::udp, make_reply(b.message), t0), std::nullopt);
    const auto actions = forwarder.expire(t0 + 2s);
    ASSERT_EQ(actions.size(), 1u);
    EXPECT_EQ(as_send(actions[0]).id, a.id);
    const auto done = forwarder.on_reply(b.id, first, Transport::udp, make_reply(b.message), t0 + 2s);
    ASSERT_TRUE(done);
    EXPECT_EQ(id_of(*as_finish(*done).reply), 0x5678);
    EXPECT_EQ(forwarder.in_flight(), 1u);
}

TEST_F(ForwarderTest, CancelDropsAQuery) {
    const auto send = as_send(forwarder.start(query, t0));
    forwarder.cancel(send.id);
    EXPECT_EQ(forwarder.in_flight(), 0u);
    EXPECT_TRUE(forwarder.expire(t0 + 10s).empty());
    EXPECT_EQ(forwarder.on_reply(send.id, first, Transport::udp, make_reply(send.message), t0), std::nullopt);
}

TEST_F(ForwarderTest, AMalformedQueryOrNoUpstreamFailsAtOnce) {
    const auto malformed = forwarder.start(Bytes{1, 2, 3}, t0);
    EXPECT_FALSE(as_finish(malformed).reply);
    Forwarder none({}, ids.fn());
    EXPECT_FALSE(as_finish(none.start(query, t0)).reply);
    EXPECT_EQ(forwarder.in_flight(), 0u);
    EXPECT_EQ(none.in_flight(), 0u);
}

TEST(ForwarderDefaultRandom, IdsVary) {
    Forwarder forwarder({first});
    const Bytes query = make_query(example, A, 7);
    std::vector<std::uint16_t> seen;
    for (int i = 0; i < 16; ++i) {
        seen.push_back(id_of(std::get<Forwarder::Send>(forwarder.start(query, t0)).message));
    }
    std::ranges::sort(seen);
    EXPECT_GT(std::ranges::unique(seen).begin() - seen.begin(), 1);
}

TEST(SameEndpoint, ComparesAddressesByValueAndPorts) {
    EXPECT_TRUE(same_endpoint({"::1", 53}, {"0:0::1", 53}));
    EXPECT_FALSE(same_endpoint({"::1", 53}, {"::1", 54}));
    EXPECT_TRUE(same_endpoint({"10.0.0.1", 53}, {"10.0.0.1", 53}));
    EXPECT_FALSE(same_endpoint({"10.0.0.1", 53}, {"10.0.0.2", 53}));
    EXPECT_FALSE(same_endpoint({"10.0.0.1", 53}, {"::ffff:10.0.0.1", 53}));
    EXPECT_FALSE(same_endpoint({"bogus", 53}, {"bogus", 53}));
}
