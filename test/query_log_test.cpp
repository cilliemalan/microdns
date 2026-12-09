#include <gtest/gtest.h>

#include <cstring>

#include <arpa/inet.h>
#include <netinet/in.h>

#include "microdns/query_log.hpp"

using namespace microdns;

namespace {

sockaddr_storage v4(const char* address, std::uint16_t port) {
    sockaddr_storage storage{};
    auto& in = reinterpret_cast<sockaddr_in&>(storage);
    in.sin_family = AF_INET;
    in.sin_port = htons(port);
    inet_pton(AF_INET, address, &in.sin_addr);
    return storage;
}

sockaddr_storage v6(const char* address, std::uint16_t port) {
    sockaddr_storage storage{};
    auto& in = reinterpret_cast<sockaddr_in6&>(storage);
    in.sin6_family = AF_INET6;
    in.sin6_port = htons(port);
    inet_pton(AF_INET6, address, &in.sin6_addr);
    return storage;
}

} // namespace

TEST(QueryLog, RcodeNames) {
    EXPECT_EQ(rcode_name(Rcode::noerror), "NOERROR");
    EXPECT_EQ(rcode_name(Rcode::formerr), "FORMERR");
    EXPECT_EQ(rcode_name(Rcode::servfail), "SERVFAIL");
    EXPECT_EQ(rcode_name(Rcode::nxdomain), "NXDOMAIN");
    EXPECT_EQ(rcode_name(Rcode::refused), "REFUSED");
    EXPECT_EQ(rcode_name(Rcode::badvers), "BADVERS");
    EXPECT_EQ(rcode_name(static_cast<Rcode>(9)), "RCODE9");
}

TEST(QueryLog, QtypeNames) {
    EXPECT_EQ(qtype_name(1), "A");
    EXPECT_EQ(qtype_name(28), "AAAA");
    EXPECT_EQ(qtype_name(5), "CNAME");
    EXPECT_EQ(qtype_name(15), "MX");
    EXPECT_EQ(qtype_name(16), "TXT");
    EXPECT_EQ(qtype_name(255), "ANY");
    EXPECT_EQ(qtype_name(6), "SOA");
    EXPECT_EQ(qtype_name(4242), "TYPE4242");
}

TEST(QueryLog, FormatsEndpoints) {
    EXPECT_EQ(format_endpoint(v4("172.17.0.3", 41234)), "172.17.0.3:41234");
    EXPECT_EQ(format_endpoint(v6("2001:db8::1", 53)), "[2001:db8::1]:53");
    EXPECT_EQ(format_endpoint(v6("::ffff:192.0.2.7", 1000)), "192.0.2.7:1000");
}

TEST(QueryLog, FormatsTheSpecExample) {
    HandledPacket handled;
    handled.question = Question{WireName{{"api", "test"}}, 1, class_in};
    handled.rcode = Rcode::noerror;
    handled.answers = 1;
    EXPECT_EQ(format_query_log("172.17.0.3:41234", Transport::udp, handled),
              "query client=172.17.0.3:41234 proto=udp name=api.test type=A rcode=NOERROR "
              "answers=1 source=local");
}

TEST(QueryLog, FormatsTcpAndMissingQuestion) {
    HandledPacket handled;
    handled.rcode = Rcode::formerr;
    EXPECT_EQ(format_query_log("[::1]:5000", Transport::tcp, handled),
              "query client=[::1]:5000 proto=tcp name=- type=- rcode=FORMERR answers=0 source=local");
}

TEST(QueryLog, FormatsUnknownTypes) {
    HandledPacket handled;
    handled.question = Question{WireName{{"x", "test"}}, 99, class_in};
    handled.rcode = Rcode::nxdomain;
    EXPECT_EQ(format_query_log("1.2.3.4:5", Transport::udp, handled),
              "query client=1.2.3.4:5 proto=udp name=x.test type=TYPE99 rcode=NXDOMAIN answers=0 source=local");
}

TEST(QueryLog, FormatsForwardedSource) {
    HandledPacket handled;
    handled.question = Question{WireName{{"example", "com"}}, 28, class_in};
    handled.answers = 2;
    handled.source = QuerySource::forwarded;
    EXPECT_EQ(format_query_log("1.2.3.4:5", Transport::udp, handled),
              "query client=1.2.3.4:5 proto=udp name=example.com type=AAAA rcode=NOERROR "
              "answers=2 source=forwarded");
}

TEST(QueryLog, FormatsCachedSource) {
    HandledPacket handled;
    handled.question = Question{WireName{{"example", "com"}}, 1, class_in};
    handled.answers = 1;
    handled.source = QuerySource::cached;
    EXPECT_EQ(source_name(QuerySource::cached), "cached");
    EXPECT_EQ(format_query_log("1.2.3.4:5", Transport::tcp, handled),
              "query client=1.2.3.4:5 proto=tcp name=example.com type=A rcode=NOERROR "
              "answers=1 source=cached");
}

TEST(QueryLog, ParsesTypeNames) {
    EXPECT_EQ(qtype_from_name("A"), 1);
    EXPECT_EQ(qtype_from_name("aaaa"), 28);
    EXPECT_EQ(qtype_from_name("Srv"), 33);
    EXPECT_EQ(qtype_from_name("NS"), 2);
    EXPECT_EQ(qtype_from_name("SOA"), 6);
    EXPECT_EQ(qtype_from_name("HTTPS"), 65);
    EXPECT_EQ(qtype_from_name("any"), 255);
    EXPECT_EQ(qtype_from_name("TYPE99"), 99);
    EXPECT_EQ(qtype_from_name("type65"), 65);
    EXPECT_EQ(qtype_from_name("TYPE0"), 0);
    EXPECT_EQ(qtype_from_name("TYPE65535"), 65535);
    EXPECT_EQ(qtype_from_name("TYPE65536"), std::nullopt);
    EXPECT_EQ(qtype_from_name("TYPE"), std::nullopt);
    EXPECT_EQ(qtype_from_name("TYPEx"), std::nullopt);
    EXPECT_EQ(qtype_from_name("BOGUS"), std::nullopt);
    EXPECT_EQ(qtype_from_name(""), std::nullopt);
}

TEST(QueryLog, FormatsFaults) {
    HandledPacket handled;
    handled.question = Question{WireName{{"mail", "test"}}, 15, class_in};
    handled.rcode = Rcode::servfail;
    handled.source = QuerySource::fault;
    EXPECT_EQ(format_query_log("1.2.3.4:5", Transport::udp, handled),
              "query client=1.2.3.4:5 proto=udp name=mail.test type=MX rcode=SERVFAIL answers=0 source=fault");
    handled.dropped = true;
    EXPECT_EQ(format_query_log("1.2.3.4:5", Transport::tcp, handled),
              "query client=1.2.3.4:5 proto=tcp name=mail.test type=MX rcode=- answers=0 source=fault");
}
