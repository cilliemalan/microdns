#pragma once

#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "microdns/dns_header.hpp"
#include "microdns/dns_message.hpp"
#include "microdns/dns_question.hpp"
#include "microdns/domain_name.hpp"

namespace microdns {

// What a cached answer is stored under (v3 spec §3.1): the query name as the
// query log normalises it (query_log_name) and the query type.
struct CacheKey {
    std::string name;
    std::uint16_t type = 0;

    static CacheKey of(const Question& question);

    friend auto operator<=>(const CacheKey&, const CacheKey&) = default;
    friend bool operator==(const CacheKey&, const CacheKey&) = default;
};

// Replies whose answer and authority sections together are larger than this
// many wire bytes are never cached.
inline constexpr std::size_t max_cached_sections_size = 8192;

enum class ReplyKind {
    positive, // NOERROR with an answer of the query type
    negative, // NXDOMAIN, or NOERROR without one after following CNAMEs (NODATA)
};

// Classifies an upstream reply to `question` (v3 spec §3.1). CNAMEs in the
// answer section are followed from the query name, matching names
// case-insensitively; a record of the query type (any type for ANY) at the
// end of the chain makes the reply positive. nullopt for every RCODE other
// than NOERROR and NXDOMAIN.
std::optional<ReplyKind> classify_reply(const Question& question, const UpstreamReply& reply);

// How long a reply may be cached, in seconds, after the `max_ttl` cap; 0
// when it must not be cached (v3 spec §3.1): an RCODE other than NOERROR or
// NXDOMAIN, TC set, sections over max_cached_sections_size, or a negative
// answer without an SOA in its authority section. A positive answer lives
// for its lowest answer TTL; a negative one for the lowest of its answer
// TTLs, the first authority SOA's TTL and that SOA's MINIMUM (RFC 2308).
std::uint32_t cache_lifetime(const Question& question, const UpstreamReply& reply, std::uint32_t max_ttl);

// One cached answer as the cache API lists it (v3 spec §3.4). Record TTLs
// are as the upstream sent them.
struct CachedAnswer {
    CacheKey key;
    Rcode rcode = Rcode::noerror;
    std::vector<ResourceRecord> answers;
    std::vector<ResourceRecord> authority;
    std::uint32_t ttl = 0;       // the lifetime after the cap
    std::uint32_t remaining = 0; // whole seconds left
    std::chrono::system_clock::time_point cached{};
};

// A cached answer ready to serve: every TTL reduced by the whole seconds
// since it was cached, and at most its `remaining`.
struct CacheHit {
    Rcode rcode = Rcode::noerror;
    std::vector<ResourceRecord> answers;
    std::vector<ResourceRecord> authority;

    friend bool operator==(const CacheHit&, const CacheHit&) = default;
};

// Filters for Cache::list and Cache::erase; an absent filter matches all.
struct CacheFilter {
    std::optional<std::string> name; // compared with CacheKey::name
    std::optional<std::uint16_t> type;
};

// The cached answers a record or zone change shadows (v3 spec §3.3), by
// name and for every type. Cache keys match these names label by label.
struct CachePurge {
    std::vector<DomainName> names;    // exactly these names
    std::vector<DomainName> below;    // names strictly below these
    std::vector<DomainName> subtrees; // these names and every name below them
};

// The answer cache (v3 spec §3.1). It holds at most `capacity` answers and
// drops the least recently used one to make room; only lookup() and store()
// count as a use. Expired answers are never returned, and are dropped when
// looked up or listed. Time comes from a clock function so tests can drive
// it. Every member takes a mutex only to copy or change entries, so the DNS
// and HTTP threads can share one cache.
class Cache {
public:
    struct Time {
        std::chrono::steady_clock::time_point steady; // for lifetimes
        std::chrono::system_clock::time_point wall;   // for `cached`
    };
    using Clock = std::function<Time()>;

    // An empty `clock` reads the real clocks. A `capacity` of 0 caches nothing.
    Cache(std::size_t capacity, std::uint32_t max_ttl, Clock clock = {});

    Cache(const Cache&) = delete;
    Cache& operator=(const Cache&) = delete;

    std::size_t capacity() const { return capacity_; }
    std::uint32_t max_ttl() const { return max_ttl_; }

    // Caches an upstream reply to `question` when cache_lifetime allows,
    // replacing any answer under the same key. Returns whether it was stored.
    // A reply that does not decode is not stored.
    bool store(const Question& question, std::span<const std::uint8_t> reply);
    bool store(const Question& question, const UpstreamReply& reply);

    // Like store(), but only while generation() still equals `generation`,
    // checked under the lock as the reply is stored (v3 spec §3.6). The DNS
    // thread reads the generation before it runs the answer logic, so a
    // record or zone change during a forward keeps that reply out.
    bool store(const Question& question, std::span<const std::uint8_t> reply, std::uint64_t generation);

    // The generation counter (v3 spec §3.6).
    std::uint64_t generation() const;

    // Increments the generation; part of every purge of shadowed answers
    // (v3 spec §3.3), even one that drops nothing.
    void advance_generation();

    // Drops every answer `purge` names, whatever its type, and increments the
    // generation under the same lock, even when nothing matches (v3 spec
    // §3.3, §3.6). Returns how many answers were dropped. Call it after the
    // change is visible to the DNS thread, so a query that started before it
    // cannot store its reply afterwards.
    std::size_t purge(const CachePurge& purge);

    // The unexpired answer for `question`, ready to serve; counts as a use.
    std::optional<CacheHit> lookup(const Question& question);

    // The unexpired answers matching `filter`, sorted by name and then type.
    // Does not count as a use.
    std::vector<CachedAnswer> list(const CacheFilter& filter = {});

    // Drops the answers matching `filter` and returns how many unexpired ones
    // there were.
    std::size_t erase(const CacheFilter& filter = {});

    // Answers held, including expired ones not yet dropped.
    std::size_t size() const;

private:
    struct Entry {
        CacheKey key;
        Rcode rcode = Rcode::noerror;
        std::vector<ResourceRecord> answers;
        std::vector<ResourceRecord> authority;
        std::uint32_t ttl = 0;
        Time stored;
    };
    using Lru = std::list<Entry>; // most recently used first

    Time now() const;
    bool store_if(const Question& question, const UpstreamReply& reply,
                  std::optional<std::uint64_t> generation);

    const std::size_t capacity_;
    const std::uint32_t max_ttl_;
    Clock clock_;
    mutable std::mutex mutex_;
    Lru lru_;                                  // guarded by mutex_
    std::map<CacheKey, Lru::iterator> index_;  // guarded by mutex_
    std::uint64_t generation_ = 0;             // guarded by mutex_
};

// The response to `query` from a cached answer (v3 spec §3.2): the client's
// ID, opcode and question, RD copied, RA set, AA clear, the cached RCODE and
// records, and an OPT record when the query had one. Encode it with the
// client's size limit so it is truncated like any other response; AD and CD
// are always clear.
Response cached_response(const Query& query, const CacheHit& hit);

} // namespace microdns
