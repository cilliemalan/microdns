#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "microdns/cache.hpp"
#include "microdns/dns_opt.hpp"
#include "microdns/wire_bytes.hpp"

using namespace microdns;
using namespace std::chrono_literals;

namespace {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint16_t A = 1;
constexpr std::uint16_t CNAME = 5;
constexpr std::uint16_t MX = 15;
constexpr std::uint16_t AAAA = 28;

const WireName www{{"www", "example", "com"}};
const WireName cdn{{"cdn", "example", "net"}};
const WireName edge{{"edge", "example", "net"}};
const WireName example{{"example", "com"}};

ResourceRecord a_record(const WireName& owner, std::uint32_t ttl, std::uint8_t last = 1) {
    return ResourceRecord{owner, ttl, OpaqueData{A, class_in, {192, 0, 2, last}}};
}

ResourceRecord cname_record(const WireName& owner, std::uint32_t ttl, const WireName& target) {
    ByteWriter writer;
    encode_uncompressed(writer, target);
    return ResourceRecord{owner, ttl, OpaqueData{CNAME, class_in, writer.take()}};
}

ResourceRecord soa_record(const WireName& zone, std::uint32_t ttl, std::uint32_t minimum) {
    ByteWriter writer;
    WireName mname = zone;
    mname.labels.insert(mname.labels.begin(), "ns");
    WireName rname = zone;
    rname.labels.insert(rname.labels.begin(), "hostmaster");
    encode_uncompressed(writer, mname);
    encode_uncompressed(writer, rname);
    for (std::uint32_t field : {1u, 3600u, 600u, 86400u, minimum}) {
        writer.u32(field);
    }
    return ResourceRecord{zone, ttl, OpaqueData{type_soa, class_in, writer.take()}};
}

UpstreamReply reply(Rcode rcode, std::vector<ResourceRecord> answers, std::vector<ResourceRecord> authority = {}) {
    UpstreamReply result;
    result.header.qr = true;
    result.header.rcode = static_cast<std::uint8_t>(static_cast<std::uint16_t>(rcode) & 0x0f);
    result.rcode = rcode;
    result.answers = std::move(answers);
    result.authority = std::move(authority);
    return result;
}

// Encodes a reply as an upstream would send it.
Bytes wire(const Question& question, const UpstreamReply& upstream) {
    Response response;
    response.id = 7;
    response.aa = false;
    response.ra = true;
    response.rcode = upstream.rcode;
    response.question = question;
    response.answers = upstream.answers;
    response.authority = upstream.authority;
    return encode_response(response);
}

struct FakeClock {
    Cache::Time time{std::chrono::steady_clock::time_point{} + 1000h,
                     std::chrono::system_clock::time_point{} + 480'000h};

    Cache::Clock clock() {
        return [this] { return time; };
    }
    void advance(std::chrono::steady_clock::duration by) {
        time.steady += by;
        time.wall += std::chrono::duration_cast<std::chrono::system_clock::duration>(by);
    }
};

std::vector<std::uint32_t> ttls(const std::vector<ResourceRecord>& records) {
    std::vector<std::uint32_t> result;
    for (const ResourceRecord& record : records) {
        result.push_back(record.ttl);
    }
    return result;
}

} // namespace

// --- Keys ---

TEST(CacheKey, NormalisesTheNameAsTheQueryLogDoes) {
    const Question question{WireName{{"WwW", "Example", "COM"}}, A};
    EXPECT_EQ(CacheKey::of(question), (CacheKey{"www.example.com", A}));
    EXPECT_EQ(CacheKey::of(Question{WireName{{std::string("a\x01" "B")}}, AAAA}),
              (CacheKey{"a\\001b", AAAA}));
}

// --- Classification ---

TEST(ClassifyReply, NoerrorWithAnAnswerOfTheTypeIsPositive) {
    EXPECT_EQ(classify_reply(Question{www, A}, reply(Rcode::noerror, {a_record(www, 60)})), ReplyKind::positive);
}

TEST(ClassifyReply, NxdomainIsNegative) {
    EXPECT_EQ(classify_reply(Question{www, A}, reply(Rcode::nxdomain, {})), ReplyKind::negative);
}

TEST(ClassifyReply, NoerrorWithoutAnswersIsNegative) {
    EXPECT_EQ(classify_reply(Question{www, A}, reply(Rcode::noerror, {})), ReplyKind::negative);
}

TEST(ClassifyReply, FollowsCnamesCaseInsensitively) {
    const auto chain = reply(Rcode::noerror, {cname_record(www, 60, WireName{{"CDN", "example", "net"}}),
                                              cname_record(cdn, 60, edge), a_record(edge, 60)});
    EXPECT_EQ(classify_reply(Question{WireName{{"WWW", "EXAMPLE", "com"}}, A}, chain), ReplyKind::positive);
}

TEST(ClassifyReply, CnameChainWithoutTheTypeIsNegative) {
    const auto chain = reply(Rcode::noerror, {cname_record(www, 60, cdn)});
    EXPECT_EQ(classify_reply(Question{www, A}, chain), ReplyKind::negative);
    // An answer of the type at a name off the chain does not count.
    const auto unrelated = reply(Rcode::noerror, {cname_record(www, 60, cdn), a_record(edge, 60)});
    EXPECT_EQ(classify_reply(Question{www, A}, unrelated), ReplyKind::negative);
}

TEST(ClassifyReply, CnameQueryMatchesTheCnameItself) {
    EXPECT_EQ(classify_reply(Question{www, CNAME}, reply(Rcode::noerror, {cname_record(www, 60, cdn)})),
              ReplyKind::positive);
}

TEST(ClassifyReply, CnameLoopIsNegative) {
    const auto loop = reply(Rcode::noerror, {cname_record(www, 60, cdn), cname_record(cdn, 60, www)});
    EXPECT_EQ(classify_reply(Question{www, A}, loop), ReplyKind::negative);
}

TEST(ClassifyReply, OtherRcodesAreNeither) {
    for (Rcode rcode : {Rcode::servfail, Rcode::refused, Rcode::formerr, Rcode::notimp, Rcode::badvers}) {
        EXPECT_EQ(classify_reply(Question{www, A}, reply(rcode, {a_record(www, 60)})), std::nullopt);
    }
}

// --- Lifetime ---

TEST(CacheLifetime, PositiveUsesTheLowestAnswerTtl) {
    const auto chain = reply(Rcode::noerror, {cname_record(www, 120, edge), a_record(edge, 90), a_record(edge, 200, 2)});
    EXPECT_EQ(cache_lifetime(Question{www, A}, chain, 300), 90u);
}

TEST(CacheLifetime, PositiveIgnoresTheAuthoritySoa) {
    const auto answer = reply(Rcode::noerror, {a_record(www, 100)}, {soa_record(example, 5, 5)});
    EXPECT_EQ(cache_lifetime(Question{www, A}, answer, 300), 100u);
}

TEST(CacheLifetime, NegativeUsesTheLowestOfAnswersSoaTtlAndMinimum) {
    const Question question{www, A};
    EXPECT_EQ(cache_lifetime(question, reply(Rcode::nxdomain, {}, {soa_record(example, 900, 60)}), 300), 60u);
    EXPECT_EQ(cache_lifetime(question, reply(Rcode::nxdomain, {}, {soa_record(example, 45, 60)}), 300), 45u);
    EXPECT_EQ(cache_lifetime(question,
                             reply(Rcode::noerror, {cname_record(www, 30, cdn)}, {soa_record(example, 900, 60)}),
                             300),
              30u);
}

TEST(CacheLifetime, NegativeWithoutSoaIsNotCached) {
    EXPECT_EQ(cache_lifetime(Question{www, A}, reply(Rcode::nxdomain, {}), 300), 0u);
    EXPECT_EQ(cache_lifetime(Question{www, A}, reply(Rcode::noerror, {cname_record(www, 60, cdn)}), 300), 0u);
}

TEST(CacheLifetime, IsCapped) {
    EXPECT_EQ(cache_lifetime(Question{www, A}, reply(Rcode::noerror, {a_record(www, 86400)}), 300), 300u);
    EXPECT_EQ(cache_lifetime(Question{www, A}, reply(Rcode::nxdomain, {}, {soa_record(example, 3600, 3600)}), 10),
              10u);
}

TEST(CacheLifetime, ZeroTtlIsNotCached) {
    EXPECT_EQ(cache_lifetime(Question{www, A}, reply(Rcode::noerror, {a_record(www, 0)}), 300), 0u);
    EXPECT_EQ(cache_lifetime(Question{www, A}, reply(Rcode::nxdomain, {}, {soa_record(example, 3600, 0)}), 300), 0u);
}

TEST(CacheLifetime, ServfailAndTruncatedAreNotCached) {
    EXPECT_EQ(cache_lifetime(Question{www, A}, reply(Rcode::servfail, {a_record(www, 60)}), 300), 0u);
    auto truncated = reply(Rcode::noerror, {a_record(www, 60)});
    truncated.header.tc = true;
    EXPECT_EQ(cache_lifetime(Question{www, A}, truncated, 300), 0u);
}

TEST(CacheLifetime, SectionsOver8192BytesAreNotCached) {
    const Question question{www, 16};
    auto txt = [&](std::size_t length) {
        return ResourceRecord{www, 60, OpaqueData{16, class_in, Bytes(length, 'x')}};
    };
    // Each record: a 2-byte name pointer, 10 bytes of fixed fields, the RDATA.
    auto fits = decode_reply(wire(question, reply(Rcode::noerror, {txt(4000), txt(8192 - 4000 - 24)})));
    ASSERT_TRUE(fits.has_value()) << fits.error();
    EXPECT_EQ(fits->sections_size, 8192u);
    EXPECT_EQ(cache_lifetime(question, *fits, 300), 60u);

    auto over = decode_reply(wire(question, reply(Rcode::noerror, {txt(4000), txt(8192 - 4000 - 23)})));
    ASSERT_TRUE(over.has_value()) << over.error();
    EXPECT_EQ(over->sections_size, 8193u);
    EXPECT_EQ(cache_lifetime(question, *over, 300), 0u);
}

// --- Store, look up, expire ---

TEST(Cache, StoresAndServesAnAnswer) {
    FakeClock clock;
    Cache cache(10, 300, clock.clock());
    EXPECT_EQ(cache.lookup(Question{www, A}), std::nullopt);
    ASSERT_TRUE(cache.store(Question{www, A}, reply(Rcode::noerror, {a_record(www, 60)})));

    auto hit = cache.lookup(Question{WireName{{"WWW", "example", "com"}}, A});
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->rcode, Rcode::noerror);
    EXPECT_EQ(hit->answers, std::vector{a_record(www, 60)});
    EXPECT_TRUE(hit->authority.empty());

    EXPECT_EQ(cache.lookup(Question{www, AAAA}), std::nullopt);
}

TEST(Cache, StoresFromWireBytes) {
    FakeClock clock;
    Cache cache(10, 300, clock.clock());
    const Question question{www, A};
    const auto negative = reply(Rcode::nxdomain, {}, {soa_record(example, 900, 60)});
    ASSERT_TRUE(cache.store(question, wire(question, negative)));
    auto hit = cache.lookup(question);
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->rcode, Rcode::nxdomain);
    EXPECT_TRUE(hit->answers.empty());
    // The SOA's TTL of 900 is served as the answer's lifetime, MINIMUM 60.
    EXPECT_EQ(hit->authority, std::vector{soa_record(example, 60, 60)});

    EXPECT_FALSE(cache.store(question, Bytes{1, 2, 3}));
}

TEST(Cache, StoresOnlyWhileTheGenerationIsUnchanged) {
    FakeClock clock;
    Cache cache(10, 300, clock.clock());
    const Question question{www, A};
    const Bytes bytes = wire(question, reply(Rcode::noerror, {a_record(www, 60)}));

    const std::uint64_t before = cache.generation();
    cache.advance_generation();
    EXPECT_EQ(cache.generation(), before + 1);
    // A reply to a query that started before the change stays out.
    EXPECT_FALSE(cache.store(question, bytes, before));
    EXPECT_EQ(cache.lookup(question), std::nullopt);

    EXPECT_TRUE(cache.store(question, bytes, cache.generation()));
    EXPECT_TRUE(cache.lookup(question).has_value());
    // Not cacheable is still not cached with a matching generation.
    EXPECT_FALSE(cache.store(question, wire(question, reply(Rcode::servfail, {})), cache.generation()));
}

TEST(Cache, KeepsTheExtendedRcodeOutOfTheCache) {
    FakeClock clock;
    Cache cache(10, 300, clock.clock());
    const Question question{www, A};
    // NOERROR in the header, but BADVERS through the OPT's extended RCODE.
    Response response;
    response.rcode = Rcode::badvers;
    response.question = question;
    response.answers = {a_record(www, 60)};
    EXPECT_FALSE(cache.store(question, encode_response(response)));
}

TEST(Cache, DoesNotStoreWhatItMayNotCache) {
    FakeClock clock;
    Cache cache(10, 300, clock.clock());
    EXPECT_FALSE(cache.store(Question{www, A}, reply(Rcode::servfail, {})));
    EXPECT_FALSE(cache.store(Question{www, A}, reply(Rcode::nxdomain, {})));
    EXPECT_FALSE(cache.store(Question{www, A}, reply(Rcode::noerror, {a_record(www, 0)})));
    EXPECT_EQ(cache.size(), 0u);
}

TEST(Cache, DisabledCacheStoresNothing) {
    FakeClock clock;
    Cache cache(0, 300, clock.clock());
    EXPECT_FALSE(cache.store(Question{www, A}, reply(Rcode::noerror, {a_record(www, 60)})));
    EXPECT_EQ(cache.lookup(Question{www, A}), std::nullopt);
    EXPECT_TRUE(cache.list().empty());
}

TEST(Cache, ExpiresAfterItsLifetime) {
    FakeClock clock;
    Cache cache(10, 300, clock.clock());
    cache.store(Question{www, A}, reply(Rcode::noerror, {a_record(www, 60)}));
    clock.advance(59s + 999ms);
    EXPECT_TRUE(cache.lookup(Question{www, A}).has_value());
    clock.advance(1ms);
    EXPECT_EQ(cache.lookup(Question{www, A}), std::nullopt);
    EXPECT_EQ(cache.size(), 0u); // dropped by the lookup
}

TEST(Cache, CapLimitsTheLifetime) {
    FakeClock clock;
    Cache cache(10, 30, clock.clock());
    cache.store(Question{www, A}, reply(Rcode::noerror, {a_record(www, 3600)}));
    clock.advance(30s);
    EXPECT_EQ(cache.lookup(Question{www, A}), std::nullopt);
}

TEST(Cache, ServedTtlsCountDownAndNeverExceedRemaining) {
    FakeClock clock;
    Cache cache(10, 100, clock.clock());
    const Question question{www, A};
    // Lifetime 100 (capped); records 3600 and 150 as sent, and a negative SOA.
    cache.store(question, reply(Rcode::noerror, {cname_record(www, 3600, edge), a_record(edge, 150)},
                                {soa_record(example, 120, 120)}));
    EXPECT_EQ(ttls(cache.lookup(question)->answers), (std::vector<std::uint32_t>{100, 100}));

    clock.advance(10s + 500ms);
    auto hit = cache.lookup(question);
    ASSERT_TRUE(hit.has_value());
    // 89.5 s left, so at most 89.
    EXPECT_EQ(ttls(hit->answers), (std::vector<std::uint32_t>{89, 89}));
    EXPECT_EQ(ttls(hit->authority), (std::vector<std::uint32_t>{89}));
}

TEST(Cache, ServedTtlsAreReducedByElapsedSeconds) {
    FakeClock clock;
    Cache cache(10, 300, clock.clock());
    const Question question{www, A};
    cache.store(question, reply(Rcode::noerror, {a_record(www, 60), a_record(www, 200, 2)}));
    clock.advance(25s);
    // Lifetime 60: 35 s left; the 200 record becomes 175, clamped to 35.
    EXPECT_EQ(ttls(cache.lookup(question)->answers), (std::vector<std::uint32_t>{35, 35}));

    Cache negative(10, 300, clock.clock());
    negative.store(question, reply(Rcode::nxdomain, {}, {soa_record(example, 900, 60)}));
    clock.advance(20s);
    EXPECT_EQ(ttls(negative.lookup(question)->authority), (std::vector<std::uint32_t>{40}));
}

TEST(Cache, StoreReplacesAnExistingKey) {
    FakeClock clock;
    Cache cache(10, 300, clock.clock());
    const Question question{www, A};
    cache.store(question, reply(Rcode::noerror, {a_record(www, 60, 1)}));
    clock.advance(50s);
    cache.store(Question{WireName{{"WWW", "example", "com"}}, A}, reply(Rcode::noerror, {a_record(www, 60, 2)}));
    EXPECT_EQ(cache.size(), 1u);
    clock.advance(20s); // past the first answer's lifetime, inside the second's
    auto hit = cache.lookup(question);
    ASSERT_TRUE(hit.has_value());
    EXPECT_EQ(hit->answers, std::vector{a_record(www, 40, 2)});
    auto listed = cache.list();
    ASSERT_EQ(listed.size(), 1u);
    EXPECT_EQ(listed[0].cached, clock.time.wall - 20s);
}

// --- Size limit ---

TEST(Cache, EvictsTheLeastRecentlyUsed) {
    FakeClock clock;
    Cache cache(2, 300, clock.clock());
    const Question one{WireName{{"one"}}, A};
    const Question two{WireName{{"two"}}, A};
    const Question three{WireName{{"three"}}, A};
    cache.store(one, reply(Rcode::noerror, {a_record(one.name, 60)}));
    cache.store(two, reply(Rcode::noerror, {a_record(two.name, 60)}));
    ASSERT_TRUE(cache.lookup(one).has_value()); // two is now the least recently used
    cache.store(three, reply(Rcode::noerror, {a_record(three.name, 60)}));
    EXPECT_EQ(cache.size(), 2u);
    EXPECT_TRUE(cache.lookup(one).has_value());
    EXPECT_FALSE(cache.lookup(two).has_value());
    EXPECT_TRUE(cache.lookup(three).has_value());
}

TEST(Cache, ReplacingCountsAsAUse) {
    FakeClock clock;
    Cache cache(2, 300, clock.clock());
    const Question one{WireName{{"one"}}, A};
    const Question two{WireName{{"two"}}, A};
    const Question three{WireName{{"three"}}, A};
    cache.store(one, reply(Rcode::noerror, {a_record(one.name, 60)}));
    cache.store(two, reply(Rcode::noerror, {a_record(two.name, 60)}));
    cache.store(one, reply(Rcode::noerror, {a_record(one.name, 60)}));
    cache.store(three, reply(Rcode::noerror, {a_record(three.name, 60)}));
    EXPECT_TRUE(cache.lookup(one).has_value());
    EXPECT_FALSE(cache.lookup(two).has_value());
}

TEST(Cache, ListingIsNotAUse) {
    FakeClock clock;
    Cache cache(2, 300, clock.clock());
    const Question one{WireName{{"one"}}, A};
    const Question two{WireName{{"two"}}, A};
    const Question three{WireName{{"three"}}, A};
    cache.store(one, reply(Rcode::noerror, {a_record(one.name, 60)}));
    cache.store(two, reply(Rcode::noerror, {a_record(two.name, 60)}));
    EXPECT_EQ(cache.list(CacheFilter{"one", std::nullopt}).size(), 1u);
    cache.store(three, reply(Rcode::noerror, {a_record(three.name, 60)}));
    EXPECT_FALSE(cache.lookup(one).has_value());
    EXPECT_TRUE(cache.lookup(two).has_value());
}

// --- Listing and erasing ---

TEST(Cache, ListsUnexpiredAnswersSortedByNameAndType) {
    FakeClock clock;
    Cache cache(10, 300, clock.clock());
    cache.store(Question{www, MX}, reply(Rcode::nxdomain, {}, {soa_record(example, 900, 100)}));
    cache.store(Question{www, A}, reply(Rcode::noerror, {a_record(www, 200)}));
    cache.store(Question{example, A}, reply(Rcode::noerror, {a_record(example, 10)}));
    const auto stored_at = clock.time.wall;
    clock.advance(10s + 300ms);

    auto listed = cache.list();
    ASSERT_EQ(listed.size(), 2u); // example.com expired
    EXPECT_EQ(cache.size(), 2u);  // and was dropped
    EXPECT_EQ(listed[0].key, (CacheKey{"www.example.com", A}));
    EXPECT_EQ(listed[0].ttl, 200u);
    EXPECT_EQ(listed[0].remaining, 189u);
    EXPECT_EQ(listed[0].cached, stored_at);
    EXPECT_EQ(listed[0].answers, std::vector{a_record(www, 200)}); // TTLs as sent
    EXPECT_EQ(listed[1].key, (CacheKey{"www.example.com", MX}));
    EXPECT_EQ(listed[1].rcode, Rcode::nxdomain);
    EXPECT_EQ(listed[1].ttl, 100u);

    EXPECT_EQ(cache.list(CacheFilter{std::nullopt, MX}).size(), 1u);
    EXPECT_EQ(cache.list(CacheFilter{"www.example.com", A}).size(), 1u);
    EXPECT_TRUE(cache.list(CacheFilter{"example.com", std::nullopt}).empty());
}

TEST(Cache, EraseDropsMatchingAnswers) {
    FakeClock clock;
    Cache cache(10, 300, clock.clock());
    cache.store(Question{www, A}, reply(Rcode::noerror, {a_record(www, 60)}));
    cache.store(Question{www, AAAA}, reply(Rcode::nxdomain, {}, {soa_record(example, 60, 60)}));
    cache.store(Question{example, A}, reply(Rcode::noerror, {a_record(example, 60)}));
    cache.store(Question{cdn, A}, reply(Rcode::noerror, {a_record(cdn, 5)}));
    clock.advance(5s);

    EXPECT_EQ(cache.erase(CacheFilter{"www.example.com", AAAA}), 1u);
    EXPECT_EQ(cache.erase(CacheFilter{"www.example.com", std::nullopt}), 1u);
    EXPECT_EQ(cache.erase(CacheFilter{"nothing", std::nullopt}), 0u);
    EXPECT_EQ(cache.erase(), 1u); // cdn.example.net had expired
    EXPECT_EQ(cache.size(), 0u);
}

// --- Serving ---

TEST(CachedResponse, UsesTheClientsHeaderAndQuestion) {
    Query query;
    query.header.id = 0x1234;
    query.header.rd = true;
    query.header.cd = false;
    query.question = Question{WireName{{"WWW", "example", "com"}}, A};
    const CacheHit hit{Rcode::nxdomain, {cname_record(www, 10, cdn)}, {soa_record(example, 10, 10)}};

    const Response response = cached_response(query, hit);
    EXPECT_EQ(response.id, 0x1234);
    EXPECT_TRUE(response.rd);
    EXPECT_TRUE(response.ra);
    EXPECT_FALSE(response.aa);
    EXPECT_EQ(response.rcode, Rcode::nxdomain);
    EXPECT_EQ(response.question, query.question);
    EXPECT_EQ(response.answers, hit.answers);
    EXPECT_EQ(response.authority, hit.authority);
    EXPECT_FALSE(response.edns);

    const Bytes message = encode_response(response);
    ByteReader reader(message);
    const auto header = decode_header(reader);
    ASSERT_TRUE(header.has_value());
    EXPECT_FALSE(header->ad);
    EXPECT_FALSE(header->cd);
    EXPECT_FALSE(header->tc);
    EXPECT_EQ(header->arcount, 0);

    query.header.rd = false;
    EXPECT_FALSE(cached_response(query, hit).rd);
}

TEST(CachedResponse, RebuildsOptAndTruncatesToTheClientsLimit) {
    Query query;
    query.header.id = 9;
    query.question = Question{www, 16};
    query.edns = Edns{};
    query.edns->udp_payload_size = 1232;
    const CacheHit hit{Rcode::noerror, {ResourceRecord{www, 60, OpaqueData{16, class_in, Bytes(800, 'x')}}}, {}};

    const Response response = cached_response(query, hit);
    EXPECT_TRUE(response.edns);
    const Bytes fits = encode_response(response, udp_size_limit(query.edns));
    auto decoded = decode_reply(fits);
    ASSERT_TRUE(decoded.has_value()) << decoded.error();
    EXPECT_FALSE(decoded->header.tc);
    EXPECT_EQ(decoded->header.arcount, 1);
    EXPECT_EQ(decoded->answers.size(), 1u);

    query.edns.reset();
    const Bytes truncated = encode_response(cached_response(query, hit), udp_size_limit(query.edns));
    decoded = decode_reply(truncated);
    ASSERT_TRUE(decoded.has_value()) << decoded.error();
    EXPECT_TRUE(decoded->header.tc);
    EXPECT_TRUE(decoded->answers.empty());
}

namespace {

DomainName domain(std::string_view text) { return *DomainName::parse(text); }

std::vector<std::string> cached_names(Cache& cache) {
    std::vector<std::string> names;
    for (const CachedAnswer& answer : cache.list()) {
        names.push_back(answer.key.name + "/" + std::to_string(answer.key.type));
    }
    return names;
}

// Caches a positive answer at each name, for A and AAAA.
void fill(Cache& cache, std::initializer_list<WireName> names) {
    for (const WireName& name : names) {
        for (std::uint16_t type : {A, AAAA}) {
            ASSERT_TRUE(cache.store(Question{name, type},
                                    reply(Rcode::noerror, {ResourceRecord{name, 60, OpaqueData{type, class_in, {1}}}})));
        }
    }
}

const WireName deep{{"a", "www", "example", "com"}};
const WireName other{{"wwwexample", "com"}};

} // namespace

TEST(Cache, PurgeDropsExactNamesForEveryType) {
    FakeClock clock;
    Cache cache(100, 300, clock.clock());
    fill(cache, {www, example, deep, cdn});
    // The name matches case-insensitively, as keys are normalised.
    ASSERT_TRUE(cache.store(Question{WireName{{"WWW", "Example", "COM"}}, MX},
                            reply(Rcode::noerror, {ResourceRecord{www, 60, OpaqueData{MX, class_in, {1}}}})));

    CachePurge purge;
    purge.names.push_back(domain("www.example.com"));
    EXPECT_EQ(cache.purge(purge), 3u);
    EXPECT_EQ(cached_names(cache), (std::vector<std::string>{"a.www.example.com/1", "a.www.example.com/28",
                                                             "cdn.example.net/1", "cdn.example.net/28",
                                                             "example.com/1", "example.com/28"}));
}

TEST(Cache, PurgeDropsNamesBelowAndSubtrees) {
    FakeClock clock;
    Cache cache(100, 300, clock.clock());
    fill(cache, {www, example, deep, cdn, other});

    CachePurge below;
    below.below.push_back(domain("example.com"));
    EXPECT_EQ(cache.purge(below), 4u);
    // The parent itself and a name that only shares a text suffix stay.
    EXPECT_EQ(cached_names(cache),
              (std::vector<std::string>{"cdn.example.net/1", "cdn.example.net/28", "example.com/1",
                                        "example.com/28", "wwwexample.com/1", "wwwexample.com/28"}));

    CachePurge subtree;
    subtree.subtrees.push_back(domain("example.net"));
    subtree.subtrees.push_back(domain("example.com"));
    EXPECT_EQ(cache.purge(subtree), 4u);
    EXPECT_EQ(cached_names(cache), (std::vector<std::string>{"wwwexample.com/1", "wwwexample.com/28"}));
}

TEST(Cache, PurgeSplitsKeysOnlyAtUnescapedDots) {
    FakeClock clock;
    Cache cache(100, 300, clock.clock());
    // One label "x.example", then "com": not below example.com.
    const WireName dotted{{"x.example", "com"}};
    const WireName escaped{{"\\", "example", "com"}};
    fill(cache, {dotted, escaped});

    CachePurge purge;
    purge.below.push_back(domain("example.com"));
    // Only the name whose first label is a backslash lies below example.com.
    EXPECT_EQ(cache.purge(purge), 2u);
    EXPECT_EQ(cached_names(cache), (std::vector<std::string>{"x\\.example.com/1", "x\\.example.com/28"}));
}

TEST(Cache, PurgeAdvancesTheGenerationEvenWhenNothingMatches) {
    FakeClock clock;
    Cache cache(10, 300, clock.clock());
    const Question question{www, A};
    const Bytes bytes = wire(question, reply(Rcode::noerror, {a_record(www, 60)}));

    // A query reads the generation, then a change purges during its forward.
    const std::uint64_t before = cache.generation();
    CachePurge purge;
    purge.names.push_back(domain("unrelated.test"));
    EXPECT_EQ(cache.purge(purge), 0u);
    EXPECT_EQ(cache.generation(), before + 1);
    EXPECT_FALSE(cache.store(question, bytes, before));
    EXPECT_EQ(cache.lookup(question), std::nullopt);

    EXPECT_EQ(cache.purge(CachePurge{}), 0u);
    EXPECT_EQ(cache.generation(), before + 2);
}
