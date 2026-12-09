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
        return answer_question(index_.read(), zones_, wire(name), type);
    }

    static ResourceRecord rr(std::string_view name, std::uint32_t ttl, RecordData data) {
        return ResourceRecord{wire(name), ttl, std::move(data)};
    }

    Decision decide(std::string_view name, std::uint16_t type, bool forwarding = true) {
        return decide_question(index_.read(), zones_, wire(name), type, forwarding);
    }

    static Decision forward(std::string_view name) { return Decision{Decision::Kind::forward, {}, wire(name)}; }
    static Decision local(Answer answer) { return Decision{Decision::Kind::local, std::move(answer), {}}; }

    void zone(std::string_view name) { ASSERT_TRUE(zones_.add(ok(DomainName::parse(name)), ZoneSource::api)); }

    // The SOA of `zone`, as a record named `name`.
    static ResourceRecord soa(std::string_view zone, std::string_view name) {
        return ResourceRecord{wire(name), 0, zone_soa(ok(DomainName::parse(zone)))};
    }
    static ResourceRecord soa(std::string_view zone) { return soa(zone, zone); }

    RecordIndex index_;
    ZoneSet zones_;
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
    EXPECT_EQ(ask("other.test", A), (Answer{Rcode::nxdomain, {}, {}}));
    EXPECT_EQ(ask("x.api.test", A), (Answer{Rcode::nxdomain, {}, {}}));
}

TEST_F(AnswerTest, EmptyIndexIsNxdomainEverywhere) {
    EXPECT_EQ(ask("api.test", A).rcode, Rcode::nxdomain);
    EXPECT_EQ(ask("", A).rcode, Rcode::nxdomain);
}

TEST_F(AnswerTest, EmptyNonTerminalIsNodata) {
    add("a.b.test", a("192.0.2.1"));
    EXPECT_EQ(ask("b.test", A), (Answer{Rcode::noerror, {}, {}}));
    EXPECT_EQ(ask("test", A), (Answer{Rcode::noerror, {}, {}}));
    EXPECT_EQ(ask("", A), (Answer{Rcode::noerror, {}, {}}));
}

TEST_F(AnswerTest, UnstoredTypesAreNodataOrNxdomain) {
    add("api.test", a("192.0.2.1"));
    EXPECT_EQ(ask("api.test", SOA), (Answer{Rcode::noerror, {}, {}}));
    EXPECT_EQ(ask("other.test", SOA), (Answer{Rcode::nxdomain, {}, {}}));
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
    EXPECT_EQ(ask("preview.test", A), (Answer{Rcode::noerror, {}, {}}));
    // Wildcard without the queried type is NODATA.
    EXPECT_EQ(ask("pr-1.preview.test", AAAA), (Answer{Rcode::noerror, {}, {}}));
}

TEST_F(AnswerTest, ExistingNamesBlockTheWildcard) {
    add("*.preview.test", a("192.0.2.9"));
    add("pr-1.preview.test", txt("hi"));
    add("x.pr-2.preview.test", txt("hi"));
    EXPECT_EQ(ask("pr-1.preview.test", A), (Answer{Rcode::noerror, {}, {}}));
    // pr-2 is an empty non-terminal, so it is NODATA rather than a wildcard.
    EXPECT_EQ(ask("pr-2.preview.test", A), (Answer{Rcode::noerror, {}, {}}));
    // Below pr-2 the closest encloser is pr-2.preview.test, which has no wildcard.
    EXPECT_EQ(ask("y.pr-2.preview.test", A), (Answer{Rcode::nxdomain, {}, {}}));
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
    EXPECT_EQ(ask("www.test", A), (Answer{Rcode::nxdomain, {rr("www.test", 300, cname("gone.test"))}, {}}));
}

TEST_F(AnswerTest, CnameToATargetWithoutTheTypeIsNodataWithTheChain) {
    add("www.test", cname("api.test"));
    add("api.test", txt("hi"));
    EXPECT_EQ(ask("www.test", A), (Answer{Rcode::noerror, {rr("www.test", 300, cname("api.test"))}, {}}));
}

TEST_F(AnswerTest, CnameToAnEmptyNonTerminalIsNodata) {
    add("www.test", cname("b.test"));
    add("a.b.test", txt("hi"));
    EXPECT_EQ(ask("www.test", A), (Answer{Rcode::noerror, {rr("www.test", 300, cname("b.test"))}, {}}));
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
    EXPECT_EQ(ask("www.test", SOA), (Answer{Rcode::noerror, {rr("www.test", 300, cname("api.test"))}, {}}));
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

TEST(ZoneSoa, HoldsTheFixedValues) {
    const SoaData data = zone_soa(ok(DomainName::parse("dev.test")));
    EXPECT_EQ(data.mname, wire("ns.dev.test"));
    EXPECT_EQ(data.rname, wire("hostmaster.dev.test"));
    EXPECT_EQ(data.serial, 1u);
    EXPECT_EQ(data.refresh, 3600u);
    EXPECT_EQ(data.retry, 600u);
    EXPECT_EQ(data.expire, 86400u);
    EXPECT_EQ(data.minimum, 0u);
}

TEST(ZoneSoa, FallsBackToTheZoneNameWhenPrefixingIsTooLong) {
    // 4 labels of 61 characters: 4 * 62 + 1 = 249 wire bytes.
    const std::string label(61, 'a');
    const std::string text = label + "." + label + "." + label + "." + label;
    const DomainName zone = ok(DomainName::parse(text));
    const SoaData data = zone_soa(zone);
    EXPECT_EQ(data.mname, wire("ns." + text)); // 252 bytes fits
    EXPECT_EQ(data.rname, wire(text));         // 260 bytes would not
}

TEST_F(AnswerTest, NamesOutsideEveryZoneBehaveAsInV1) {
    zone("dev.test");
    add("api.test", a("192.0.2.1"));
    EXPECT_EQ(ask("api.test", A), (Answer{Rcode::noerror, {rr("api.test", 300, a("192.0.2.1"))}, {}}));
    EXPECT_EQ(ask("api.test", AAAA), (Answer{Rcode::noerror, {}, {}}));
    EXPECT_EQ(ask("other.test", A), (Answer{Rcode::nxdomain, {}, {}}));
    EXPECT_EQ(ask("test", SOA), (Answer{Rcode::noerror, {}, {}})); // empty non-terminal above dev.test
    EXPECT_EQ(ask("other.example", A), (Answer{Rcode::nxdomain, {}, {}}));
}

TEST_F(AnswerTest, NxdomainInsideAZoneCarriesItsSoa) {
    zone("test");
    add("api.test", a("192.0.2.1"));
    EXPECT_EQ(ask("other.test", A), (Answer{Rcode::nxdomain, {}, {soa("test")}}));
    EXPECT_EQ(ask("x.api.test", A), (Answer{Rcode::nxdomain, {}, {soa("test")}}));
    // The authority SOA is named after the zone, whatever the query spelling.
    EXPECT_EQ(ask("Other.TEST", A), (Answer{Rcode::nxdomain, {}, {soa("test")}}));
}

TEST_F(AnswerTest, NodataInsideAZoneCarriesItsSoa) {
    zone("test");
    add("api.test", a("192.0.2.1"));
    add("a.b.test", a("192.0.2.2"));
    EXPECT_EQ(ask("api.test", AAAA), (Answer{Rcode::noerror, {}, {soa("test")}}));
    EXPECT_EQ(ask("b.test", A), (Answer{Rcode::noerror, {}, {soa("test")}}));
    EXPECT_EQ(ask("api.test", SOA), (Answer{Rcode::noerror, {}, {soa("test")}}));
    EXPECT_EQ(ask("api.test", 2), (Answer{Rcode::noerror, {}, {soa("test")}})); // NS
}

TEST_F(AnswerTest, AZonesOwnNameExistsWithoutRecords) {
    zone("dev.test");
    EXPECT_EQ(ask("dev.test", A), (Answer{Rcode::noerror, {}, {soa("dev.test")}}));
    EXPECT_EQ(ask("dev.test", 2), (Answer{Rcode::noerror, {}, {soa("dev.test")}})); // NS is NODATA
    EXPECT_EQ(ask("x.dev.test", A), (Answer{Rcode::nxdomain, {}, {soa("dev.test")}}));
}

TEST_F(AnswerTest, SoaQueryAtAZonesOwnNameAnswersTheSoa) {
    zone("dev.test");
    EXPECT_EQ(ask("Dev.Test", SOA), (Answer{Rcode::noerror, {soa("dev.test", "Dev.Test")}, {}}));
    add("dev.test", a("192.0.2.1"));
    EXPECT_EQ(ask("dev.test", SOA), (Answer{Rcode::noerror, {soa("dev.test")}, {}}));
}

TEST_F(AnswerTest, AnyQueryAtAZonesOwnNameIncludesTheSoa) {
    zone("dev.test");
    EXPECT_EQ(ask("dev.test", qtype_any), (Answer{Rcode::noerror, {soa("dev.test")}, {}}));
    add("dev.test", a("192.0.2.1"));
    EXPECT_EQ(ask("dev.test", qtype_any),
              (Answer{Rcode::noerror, {rr("dev.test", 300, a("192.0.2.1")), soa("dev.test")}, {}}));
    EXPECT_EQ(ask("dev.test", A), (Answer{Rcode::noerror, {rr("dev.test", 300, a("192.0.2.1"))}, {}}));
}

TEST_F(AnswerTest, NestedZonesUseTheClosestEnclosingZone) {
    zone("test");
    zone("dev.test");
    add("api.dev.test", a("192.0.2.1"));
    EXPECT_EQ(ask("other.dev.test", A), (Answer{Rcode::nxdomain, {}, {soa("dev.test")}}));
    EXPECT_EQ(ask("api.dev.test", TXT), (Answer{Rcode::noerror, {}, {soa("dev.test")}}));
    EXPECT_EQ(ask("other.test", A), (Answer{Rcode::nxdomain, {}, {soa("test")}}));
    EXPECT_EQ(ask("test", SOA), (Answer{Rcode::noerror, {soa("test")}, {}}));
    EXPECT_EQ(ask("dev.test", SOA), (Answer{Rcode::noerror, {soa("dev.test")}, {}}));
    // dev.test exists as a zone, so test is not an empty non-terminal only:
    // it is a zone too and answers NODATA with its own SOA.
    EXPECT_EQ(ask("test", A), (Answer{Rcode::noerror, {}, {soa("test")}}));
}

TEST_F(AnswerTest, WildcardClosestEncloserHonoursAZonesOwnName) {
    add("*.test", a("192.0.2.9"));
    // Without a zone, dev.test does not exist and *.test matches below it.
    EXPECT_EQ(ask("x.dev.test", A).records, std::vector{rr("x.dev.test", 300, a("192.0.2.9"))});
    zone("dev.test");
    // Now dev.test is the closest encloser, and *.dev.test does not exist.
    EXPECT_EQ(ask("x.dev.test", A), (Answer{Rcode::nxdomain, {}, {soa("dev.test")}}));
    // The zone's own name is not matched by the wildcard either.
    EXPECT_EQ(ask("dev.test", A), (Answer{Rcode::noerror, {}, {soa("dev.test")}}));
    add("*.dev.test", a("192.0.2.10"));
    EXPECT_EQ(ask("x.dev.test", A).records, std::vector{rr("x.dev.test", 300, a("192.0.2.10"))});
}

TEST_F(AnswerTest, NegativeAnswerAfterACnameUsesTheTargetsZone) {
    zone("one.test");
    zone("two.test");
    add("alias.one.test", cname("missing.two.test"));
    add("host.two.test", a("192.0.2.1"));
    add("other.one.test", cname("host.two.test"));
    EXPECT_EQ(ask("alias.one.test", A),
              (Answer{Rcode::nxdomain, {rr("alias.one.test", 300, cname("missing.two.test"))}, {soa("two.test")}}));
    EXPECT_EQ(ask("other.one.test", AAAA),
              (Answer{Rcode::noerror, {rr("other.one.test", 300, cname("host.two.test"))}, {soa("two.test")}}));
    EXPECT_EQ(ask("other.one.test", A),
              (Answer{Rcode::noerror,
                      {rr("other.one.test", 300, cname("host.two.test")), rr("host.two.test", 300, a("192.0.2.1"))},
                      {}}));
}

TEST_F(AnswerTest, CnameOutOfAZoneToAnUnzonedNameHasNoSoa) {
    zone("one.test");
    add("alias.one.test", cname("missing.example"));
    EXPECT_EQ(ask("alias.one.test", A),
              (Answer{Rcode::nxdomain, {rr("alias.one.test", 300, cname("missing.example"))}, {}}));
}

TEST_F(AnswerTest, SoaQueryAtAZoneApexWithACnameAnswersTheSoa) {
    zone("dev.test");
    add("dev.test", cname("api.test"));
    add("api.test", a("192.0.2.1"));
    EXPECT_EQ(ask("dev.test", SOA), (Answer{Rcode::noerror, {soa("dev.test")}, {}}));
    EXPECT_EQ(ask("dev.test", A).records,
              (std::vector{rr("dev.test", 300, cname("api.test")), rr("api.test", 300, a("192.0.2.1"))}));
}

TEST_F(AnswerTest, WithoutAnUpstreamTheDecisionIsAlwaysLocal) {
    zone("dev.test");
    add("alias.test", cname("missing.example"));
    for (const auto* name : {"alias.test", "other.example", "x.dev.test", ""}) {
        const Decision decision = decide_question(index_.read(), zones_, wire(name), A, false);
        EXPECT_EQ(decision.kind, Decision::Kind::local) << name;
        EXPECT_EQ(decision.answer, ask(name, A)) << name;
    }
}

TEST_F(AnswerTest, UnknownNamesOutsideEveryZoneAreForwarded) {
    add("api.test", a("192.0.2.1"));
    EXPECT_EQ(decide("example.com", A), forward("example.com"));
    EXPECT_EQ(decide("Other.Test", AAAA), forward("Other.Test"));
    EXPECT_EQ(decide("x.api.test", A), forward("x.api.test"));
    EXPECT_EQ(decide("example.com", qtype_any), forward("example.com"));
    EXPECT_EQ(decide("example.com", CNAME), forward("example.com"));
}

TEST_F(AnswerTest, TheRootIsForwardedWhenNothingIsStored) { EXPECT_EQ(decide("", 2), forward("")); }

TEST_F(AnswerTest, LocalNamesAreNotForwarded) {
    add("api.test", a("192.0.2.1"));
    add("a.b.test", a("192.0.2.2"));
    add("*.wild.test", a("192.0.2.3"));
    EXPECT_EQ(decide("api.test", A), local({Rcode::noerror, {rr("api.test", 300, a("192.0.2.1"))}, {}}));
    EXPECT_EQ(decide("api.test", AAAA), local({Rcode::noerror, {}, {}})); // NODATA
    EXPECT_EQ(decide("x.wild.test", A), local({Rcode::noerror, {rr("x.wild.test", 300, a("192.0.2.3"))}, {}}));
}

TEST_F(AnswerTest, EmptyNonTerminalsOutsideEveryZoneAreForwarded) {
    add("a.b.test", a("192.0.2.2"));
    add("www.example.com", a("192.0.2.4"));
    add("alias.test", cname("b.test"));
    EXPECT_EQ(decide("b.test", A), forward("b.test"));
    EXPECT_EQ(decide("test", 43), forward("test"));          // DS
    EXPECT_EQ(decide("com", 43), forward("com"));            // DS
    EXPECT_EQ(decide("example.com", A), forward("example.com"));
    EXPECT_EQ(decide("", 48), forward(""));                  // the root's DNSKEY
    EXPECT_EQ(decide("", 2), forward(""));                   // and NS
    const Decision chain = decide("alias.test", A);
    EXPECT_EQ(chain.kind, Decision::Kind::forward_target);
    EXPECT_EQ(chain.target, wire("b.test"));
    // Without an upstream they stay NODATA, as in v1.
    EXPECT_EQ(decide("b.test", A, false), local({Rcode::noerror, {}, {}}));
    EXPECT_EQ(decide("", 48, false), local({Rcode::noerror, {}, {}}));
}

TEST_F(AnswerTest, EmptyNonTerminalsInsideAZoneStayLocal) {
    zone("dev.test");
    add("a.b.dev.test", a("192.0.2.2"));
    EXPECT_EQ(decide("b.dev.test", A), local({Rcode::noerror, {}, {soa("dev.test")}}));
    EXPECT_EQ(decide("test", 43), forward("test")); // above the zone
}

TEST_F(AnswerTest, NamesInsideAZoneAreNotForwarded) {
    zone("dev.test");
    EXPECT_EQ(decide("dev.test", A), local({Rcode::noerror, {}, {soa("dev.test")}}));
    EXPECT_EQ(decide("x.dev.test", A), local({Rcode::nxdomain, {}, {soa("dev.test")}}));
    EXPECT_EQ(decide("dev.test", SOA), local({Rcode::noerror, {soa("dev.test")}, {}}));
    // A zone keeps only its own name and the names below it local, not its parent.
    EXPECT_EQ(decide("test", A), forward("test"));
    EXPECT_EQ(decide("other.test", A), forward("other.test"));
}

TEST_F(AnswerTest, CnameToAnUnknownNameForwardsTheTarget) {
    add("alias.test", cname("mid.test"));
    add("mid.test", cname("www.example.com"));
    const Decision decision = decide("Alias.test", AAAA);
    EXPECT_EQ(decision.kind, Decision::Kind::forward_target);
    EXPECT_EQ(decision.target, wire("www.example.com"));
    EXPECT_EQ(decision.answer,
              (Answer{Rcode::noerror,
                      {rr("Alias.test", 300, cname("mid.test")), rr("mid.test", 300, cname("www.example.com"))},
                      {}}));
}

TEST_F(AnswerTest, CnameIntoAZoneOrToALocalNameIsNotForwarded) {
    zone("dev.test");
    add("alias.test", cname("missing.dev.test"));
    add("other.test", cname("api.test"));
    add("api.test", a("192.0.2.1"));
    EXPECT_EQ(decide("alias.test", A),
              local({Rcode::nxdomain, {rr("alias.test", 300, cname("missing.dev.test"))}, {soa("dev.test")}}));
    EXPECT_EQ(decide("other.test", AAAA), local({Rcode::noerror, {rr("other.test", 300, cname("api.test"))}, {}}));
}

TEST_F(AnswerTest, FailedCnameChainsAreNotForwarded) {
    add("loop.test", cname("loop.test"));
    EXPECT_EQ(decide("loop.test", A).kind, Decision::Kind::local);
    EXPECT_EQ(decide("loop.test", A).answer.rcode, Rcode::servfail);
    for (int i = 0; i < 9; ++i) {
        add("c" + std::to_string(i) + ".test", cname("c" + std::to_string(i + 1) + ".test"));
    }
    // c0 -> ... -> c9 is nine CNAMEs: SERVFAIL before c9.test is looked up,
    // so its absence does not lead to a forward.
    const Decision nine = decide("c0.test", A);
    EXPECT_EQ(nine.kind, Decision::Kind::local);
    EXPECT_EQ(nine.answer.rcode, Rcode::servfail);
    // Eight CNAMEs (local ones only) end at c9.test, which is forwarded.
    const Decision eight = decide("c1.test", A);
    EXPECT_EQ(eight.kind, Decision::Kind::forward_target);
    EXPECT_EQ(eight.target, wire("c9.test"));
    EXPECT_EQ(eight.answer.records.size(), 8u);
}

TEST_F(AnswerTest, CnameAndAnyQueriesForAnAliasAreLocal) {
    add("alias.test", cname("www.example.com"));
    const Answer chain{Rcode::noerror, {rr("alias.test", 300, cname("www.example.com"))}, {}};
    EXPECT_EQ(decide("alias.test", CNAME), local(chain));
    EXPECT_EQ(decide("alias.test", qtype_any), local(chain));
}
