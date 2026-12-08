#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

#include "microdns/answer.hpp"
#include "microdns/dns_question.hpp"

using namespace microdns;

namespace {

template <typename T>
T ok(std::expected<T, std::string> result) {
    EXPECT_TRUE(result.has_value()) << result.error();
    return std::move(*result);
}

RecordData a(std::string_view address) { return ok(Ipv4Address::parse(address)); }
RecordData aaaa(std::string_view address) { return ok(Ipv6Address::parse(address)); }
RecordData txt(std::string_view text) { return ok(TxtData::parse(text)); }
RecordData cname(std::string_view target) {
    return CnameData{ok(DomainName::parse(target, DomainName::Wildcard::forbidden))};
}
RecordData mx(std::uint16_t preference, std::string_view exchange) {
    return MxData{preference, ok(MxExchange::parse(exchange))};
}

RecordData srv(std::uint16_t priority, std::uint16_t weight, std::uint16_t port, std::string_view target) {
    return SrvData{priority, weight, port, ok(SrvTarget::parse(target))};
}
RecordData ptr(std::string_view target) {
    return PtrData{ok(DomainName::parse(target, DomainName::Wildcard::forbidden))};
}

WireName wire(std::string_view text) {
    WireName name;
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('.', start);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        name.labels.emplace_back(text.substr(start, end - start));
        start = end + 1;
    }
    return name;
}

constexpr std::uint16_t A = type_code(RecordType::A);
constexpr std::uint16_t AAAA = type_code(RecordType::AAAA);
constexpr std::uint16_t CNAME = type_code(RecordType::CNAME);
constexpr std::uint16_t MX = type_code(RecordType::MX);
constexpr std::uint16_t TXT = type_code(RecordType::TXT);
constexpr std::uint16_t SRV = type_code(RecordType::SRV);
constexpr std::uint16_t PTR = type_code(RecordType::PTR);
constexpr std::uint16_t SOA = 6;

class AnswerTest : public ::testing::Test {
protected:
    void add(std::string_view name, RecordData data, std::uint32_t ttl = 300,
             std::optional<std::string> owner = {}) {
        Record r{.id = std::to_string(++next_id_),
                 .name = ok(DomainName::parse(name)),
                 .ttl = ttl,
                 .owner = {},
                 .data = std::move(data)};
        if (owner) {
            r.owner = ok(Owner::parse(*owner));
        }
        ASSERT_TRUE(index_.insert(std::move(r)));
    }

    Answer ask(std::string_view name, std::uint16_t type) {
        return answer_question(index_.read(), wire(name), type);
    }

    static ResourceRecord rr(std::string_view name, std::uint32_t ttl, RecordData data) {
        return ResourceRecord{wire(name), ttl, std::move(data)};
    }

    RecordIndex index_;
    int next_id_ = 0;
};

} // namespace

TEST_F(AnswerTest, ExactMatchReturnsTheRecordSet) {
    add("api.test", a("192.0.2.1"));
    add("api.test", a("192.0.2.2"));
    add("api.test", txt("hello"));
    const Answer answer = ask("api.test", A);
    EXPECT_EQ(answer.rcode, Rcode::noerror);
    EXPECT_EQ(answer.records, (std::vector{rr("api.test", 300, a("192.0.2.1")), rr("api.test", 300, a("192.0.2.2"))}));
}

TEST_F(AnswerTest, AnswerNamesKeepTheQuerySpelling) {
    add("api.test", a("192.0.2.1"));
    const Answer answer = ask("API.Test", A);
    EXPECT_EQ(answer.records, std::vector{rr("API.Test", 300, a("192.0.2.1"))});
}

TEST_F(AnswerTest, EachStoredType) {
    add("api.test", aaaa("2001:db8::1"));
    add("api.test", mx(10, "mail.test"));
    add("api.test", txt("v=spf1"));
    EXPECT_EQ(ask("api.test", AAAA).records, std::vector{rr("api.test", 300, aaaa("2001:db8::1"))});
    EXPECT_EQ(ask("api.test", MX).records, std::vector{rr("api.test", 300, mx(10, "mail.test"))});
    EXPECT_EQ(ask("api.test", TXT).records, std::vector{rr("api.test", 300, txt("v=spf1"))});

    add("_http._tcp.api.test", srv(10, 60, 8080, "api.test"));
    add("1.2.0.192.in-addr.arpa", ptr("api.test"));
    EXPECT_EQ(ask("_http._tcp.api.test", SRV).records,
              std::vector{rr("_http._tcp.api.test", 300, srv(10, 60, 8080, "api.test"))});
    EXPECT_EQ(ask("1.2.0.192.in-addr.arpa", PTR).records,
              std::vector{rr("1.2.0.192.in-addr.arpa", 300, ptr("api.test"))});
}

TEST_F(AnswerTest, MissingTypeAtAnExistingNameIsNodata) {
    add("api.test", a("192.0.2.1"));
    const Answer answer = ask("api.test", AAAA);
    EXPECT_EQ(answer.rcode, Rcode::noerror);
    EXPECT_TRUE(answer.records.empty());
}

TEST_F(AnswerTest, UnknownNameIsNxdomain) {
    add("api.test", a("192.0.2.1"));
    EXPECT_EQ(ask("other.test", A), (Answer{Rcode::nxdomain, {}}));
    EXPECT_EQ(ask("x.api.test", A), (Answer{Rcode::nxdomain, {}}));
}

TEST_F(AnswerTest, EmptyIndexIsNxdomainEverywhere) {
    EXPECT_EQ(ask("api.test", A).rcode, Rcode::nxdomain);
    EXPECT_EQ(ask("", A).rcode, Rcode::nxdomain);
}

TEST_F(AnswerTest, EmptyNonTerminalIsNodata) {
    add("a.b.test", a("192.0.2.1"));
    EXPECT_EQ(ask("b.test", A), (Answer{Rcode::noerror, {}}));
    EXPECT_EQ(ask("test", A), (Answer{Rcode::noerror, {}}));
    EXPECT_EQ(ask("", A), (Answer{Rcode::noerror, {}}));
}

TEST_F(AnswerTest, UnstoredTypesAreNodataOrNxdomain) {
    add("api.test", a("192.0.2.1"));
    EXPECT_EQ(ask("api.test", SOA), (Answer{Rcode::noerror, {}}));
    EXPECT_EQ(ask("other.test", SOA), (Answer{Rcode::nxdomain, {}}));
}

TEST_F(AnswerTest, AnyReturnsEveryRecordAtTheName) {
    add("api.test", txt("hello"));
    add("api.test", a("192.0.2.1"));
    add("api.test", aaaa("2001:db8::1"));
    const Answer answer = ask("api.test", qtype_any);
    EXPECT_EQ(answer.rcode, Rcode::noerror);
    EXPECT_EQ(answer.records, (std::vector{rr("api.test", 300, a("192.0.2.1")), rr("api.test", 300, txt("hello")),
                                           rr("api.test", 300, aaaa("2001:db8::1"))}));
}

TEST_F(AnswerTest, WildcardMatchesNamesBelowTheClosestEncloser) {
    add("*.preview.test", a("192.0.2.9"));
    EXPECT_EQ(ask("pr-1.preview.test", A).records, std::vector{rr("pr-1.preview.test", 300, a("192.0.2.9"))});
    EXPECT_EQ(ask("x.pr-1.preview.test", A).records, std::vector{rr("x.pr-1.preview.test", 300, a("192.0.2.9"))});
    // The wildcard owner itself matches exactly.
    EXPECT_EQ(ask("*.preview.test", A).records, std::vector{rr("*.preview.test", 300, a("192.0.2.9"))});
    // The parent is an empty non-terminal, not covered by the wildcard.
    EXPECT_EQ(ask("preview.test", A), (Answer{Rcode::noerror, {}}));
    // Wildcard without the queried type is NODATA.
    EXPECT_EQ(ask("pr-1.preview.test", AAAA), (Answer{Rcode::noerror, {}}));
}

TEST_F(AnswerTest, ExistingNamesBlockTheWildcard) {
    add("*.preview.test", a("192.0.2.9"));
    add("pr-1.preview.test", txt("hi"));
    add("x.pr-2.preview.test", txt("hi"));
    EXPECT_EQ(ask("pr-1.preview.test", A), (Answer{Rcode::noerror, {}}));
    // pr-2 is an empty non-terminal, so it is NODATA rather than a wildcard.
    EXPECT_EQ(ask("pr-2.preview.test", A), (Answer{Rcode::noerror, {}}));
    // Below pr-2 the closest encloser is pr-2.preview.test, which has no wildcard.
    EXPECT_EQ(ask("y.pr-2.preview.test", A), (Answer{Rcode::nxdomain, {}}));
}

TEST_F(AnswerTest, WildcardAppliesToQueryNamesThatAreNotValidApiNames) {
    add("*.preview.test", a("192.0.2.9"));
    const Answer answer = ask("bad name.preview.test", A);
    EXPECT_EQ(answer.rcode, Rcode::noerror);
    EXPECT_EQ(answer.records, std::vector{rr("bad name.preview.test", 300, a("192.0.2.9"))});
}

TEST_F(AnswerTest, DuplicateDataAcrossOwnersAppearsOnce) {
    add("api.test", a("192.0.2.1"), 300, "alice");
    add("api.test", a("192.0.2.1"), 300, "bob");
    add("api.test", a("192.0.2.2"), 300, "bob");
    EXPECT_EQ(ask("api.test", A).records,
              (std::vector{rr("api.test", 300, a("192.0.2.1")), rr("api.test", 300, a("192.0.2.2"))}));
}

TEST_F(AnswerTest, LowestTtlAppliesToTheWholeSet) {
    add("api.test", a("192.0.2.1"), 600, "alice");
    add("api.test", a("192.0.2.2"), 60);
    add("api.test", a("192.0.2.1"), 30, "bob");
    add("api.test", txt("other set"), 5);
    EXPECT_EQ(ask("api.test", A).records,
              (std::vector{rr("api.test", 30, a("192.0.2.1")), rr("api.test", 30, a("192.0.2.2"))}));
}

TEST_F(AnswerTest, AnyShapesEachSetSeparately) {
    add("api.test", a("192.0.2.1"), 600);
    add("api.test", txt("x"), 60);
    EXPECT_EQ(ask("api.test", qtype_any).records,
              (std::vector{rr("api.test", 600, a("192.0.2.1")), rr("api.test", 60, txt("x"))}));
}

TEST_F(AnswerTest, CnameChainIsFollowedToLocalTargets) {
    add("www.test", cname("web.test"), 100);
    add("web.test", cname("api.test"), 200);
    add("api.test", a("192.0.2.1"), 300);
    const Answer answer = ask("WWW.test", A);
    EXPECT_EQ(answer.rcode, Rcode::noerror);
    EXPECT_EQ(answer.records, (std::vector{rr("WWW.test", 100, cname("web.test")), rr("web.test", 200, cname("api.test")),
                                           rr("api.test", 300, a("192.0.2.1"))}));
}

TEST_F(AnswerTest, CnameToAMissingTargetIsNxdomainWithTheChain) {
    add("www.test", cname("gone.test"));
    EXPECT_EQ(ask("www.test", A), (Answer{Rcode::nxdomain, {rr("www.test", 300, cname("gone.test"))}}));
}

TEST_F(AnswerTest, CnameToATargetWithoutTheTypeIsNodataWithTheChain) {
    add("www.test", cname("api.test"));
    add("api.test", txt("hi"));
    EXPECT_EQ(ask("www.test", A), (Answer{Rcode::noerror, {rr("www.test", 300, cname("api.test"))}}));
}

TEST_F(AnswerTest, CnameToAnEmptyNonTerminalIsNodata) {
    add("www.test", cname("b.test"));
    add("a.b.test", txt("hi"));
    EXPECT_EQ(ask("www.test", A), (Answer{Rcode::noerror, {rr("www.test", 300, cname("b.test"))}}));
}

TEST_F(AnswerTest, CnameQueriesAndAnyDoNotFollowTheChain) {
    add("www.test", cname("api.test"));
    add("api.test", a("192.0.2.1"));
    EXPECT_EQ(ask("www.test", CNAME).records, std::vector{rr("www.test", 300, cname("api.test"))});
    EXPECT_EQ(ask("www.test", qtype_any).records, std::vector{rr("www.test", 300, cname("api.test"))});
}

TEST_F(AnswerTest, UnstoredTypesFollowTheChain) {
    add("www.test", cname("api.test"));
    add("api.test", a("192.0.2.1"));
    EXPECT_EQ(ask("www.test", SOA), (Answer{Rcode::noerror, {rr("www.test", 300, cname("api.test"))}}));
}

TEST_F(AnswerTest, CnamesUnderSeveralOwnersAppearOnce) {
    add("www.test", cname("api.test"), 300, "alice");
    add("www.test", cname("api.test"), 60, "bob");
    add("api.test", a("192.0.2.1"));
    EXPECT_EQ(ask("www.test", A).records,
              (std::vector{rr("www.test", 60, cname("api.test")), rr("api.test", 300, a("192.0.2.1"))}));
}

TEST_F(AnswerTest, WildcardCnameIsNamedAfterTheQuery) {
    add("*.preview.test", cname("app.test"));
    add("app.test", a("192.0.2.1"));
    EXPECT_EQ(ask("pr-7.preview.test", A).records,
              (std::vector{rr("pr-7.preview.test", 300, cname("app.test")), rr("app.test", 300, a("192.0.2.1"))}));
}

TEST_F(AnswerTest, CnameTargetMayMatchAWildcard) {
    add("www.test", cname("x.preview.test"));
    add("*.preview.test", a("192.0.2.9"));
    EXPECT_EQ(ask("www.test", A).records,
              (std::vector{rr("www.test", 300, cname("x.preview.test")), rr("x.preview.test", 300, a("192.0.2.9"))}));
}

TEST_F(AnswerTest, EightCnamesAreFollowed) {
    for (int i = 0; i < 8; ++i) {
        add("c" + std::to_string(i) + ".test", cname("c" + std::to_string(i + 1) + ".test"));
    }
    add("c8.test", a("192.0.2.1"));
    const Answer answer = ask("c0.test", A);
    EXPECT_EQ(answer.rcode, Rcode::noerror);
    ASSERT_EQ(answer.records.size(), 9u);
    EXPECT_EQ(answer.records.back(), rr("c8.test", 300, a("192.0.2.1")));
}

TEST_F(AnswerTest, NineCnamesAreServfailWithTheChainSoFar) {
    for (int i = 0; i < 9; ++i) {
        add("c" + std::to_string(i) + ".test", cname("c" + std::to_string(i + 1) + ".test"));
    }
    add("c9.test", a("192.0.2.1"));
    const Answer answer = ask("c0.test", A);
    EXPECT_EQ(answer.rcode, Rcode::servfail);
    ASSERT_EQ(answer.records.size(), 8u);
    EXPECT_EQ(answer.records.back(), rr("c7.test", 300, cname("c8.test")));
}

TEST_F(AnswerTest, CnameLoopIsServfail) {
    add("a.test", cname("b.test"));
    add("b.test", cname("a.test"));
    const Answer answer = ask("A.test", A);
    EXPECT_EQ(answer.rcode, Rcode::servfail);
    EXPECT_EQ(answer.records, (std::vector{rr("A.test", 300, cname("b.test")), rr("b.test", 300, cname("a.test"))}));
}

TEST_F(AnswerTest, SelfReferencingCnameIsServfail) {
    add("a.test", cname("a.test"));
    EXPECT_EQ(ask("a.test", A).rcode, Rcode::servfail);
}

TEST_F(AnswerTest, WildcardCnameLoopIsServfail) {
    add("*.loop.test", cname("next.loop.test"));
    EXPECT_EQ(ask("start.loop.test", A).rcode, Rcode::servfail);
}
