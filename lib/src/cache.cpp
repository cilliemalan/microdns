#include "microdns/cache.hpp"

#include <algorithm>
#include <limits>
#include <utility>

#include "microdns/query_log_buffer.hpp"
#include "microdns/wire_bytes.hpp"

namespace microdns {

namespace {

constexpr std::uint16_t type_cname = 5;

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool same_name(const WireName& a, const WireName& b) {
    return std::ranges::equal(a.labels, b.labels, [](const std::string& x, const std::string& y) {
        return std::ranges::equal(x, y, [](char p, char q) { return lower(p) == lower(q); });
    });
}

const OpaqueData* opaque(const ResourceRecord& record) { return std::get_if<OpaqueData>(&record.data); }

std::optional<WireName> cname_target(const OpaqueData& data) {
    ByteReader reader(data.rdata);
    auto name = decode_name(reader);
    if (!name || reader.remaining() != 0) {
        return std::nullopt;
    }
    return std::move(*name);
}

// MINIMUM, the last field of expanded SOA RDATA.
std::optional<std::uint32_t> soa_minimum(const OpaqueData& data) {
    if (data.rdata.size() < 22) { // two root names and five counters
        return std::nullopt;
    }
    ByteReader reader(std::span(data.rdata).last(4));
    return reader.u32();
}

bool matches(const CacheKey& key, const CacheFilter& filter) {
    return (!filter.name || key.name == *filter.name) && (!filter.type || key.type == *filter.type);
}

std::chrono::steady_clock::time_point expiry(std::chrono::steady_clock::time_point stored, std::uint32_t ttl) {
    return stored + std::chrono::seconds(ttl);
}

std::uint32_t whole_seconds(std::chrono::steady_clock::duration duration) {
    return static_cast<std::uint32_t>(std::chrono::duration_cast<std::chrono::seconds>(duration).count());
}

} // namespace

CacheKey CacheKey::of(const Question& question) { return CacheKey{query_log_name(question.name), question.type}; }

std::optional<ReplyKind> classify_reply(const Question& question, const UpstreamReply& reply) {
    if (reply.rcode == Rcode::nxdomain) {
        return ReplyKind::negative;
    }
    if (reply.rcode != Rcode::noerror) {
        return std::nullopt;
    }
    WireName current = question.name;
    // Each step follows one CNAME, so more steps than records means a loop.
    for (std::size_t step = 0; step <= reply.answers.size(); ++step) {
        std::optional<WireName> next;
        for (const ResourceRecord& record : reply.answers) {
            const OpaqueData* data = opaque(record);
            if (data == nullptr || !same_name(record.name, current)) {
                continue;
            }
            if (data->type == question.type || question.type == qtype_any) {
                return ReplyKind::positive;
            }
            if (data->type == type_cname && !next) {
                next = cname_target(*data);
            }
        }
        if (!next) {
            break;
        }
        current = std::move(*next);
    }
    return ReplyKind::negative;
}

std::uint32_t cache_lifetime(const Question& question, const UpstreamReply& reply, std::uint32_t max_ttl) {
    if (reply.header.tc || reply.sections_size > max_cached_sections_size) {
        return 0;
    }
    const auto kind = classify_reply(question, reply);
    if (!kind) {
        return 0;
    }
    std::uint32_t lifetime = max_ttl;
    for (const ResourceRecord& record : reply.answers) {
        lifetime = std::min(lifetime, record.ttl);
    }
    if (*kind == ReplyKind::negative) {
        const auto soa = std::ranges::find_if(reply.authority, [](const ResourceRecord& record) {
            const OpaqueData* data = opaque(record);
            return data != nullptr && data->type == type_soa;
        });
        if (soa == reply.authority.end()) {
            return 0;
        }
        const auto minimum = soa_minimum(*opaque(*soa));
        if (!minimum) {
            return 0;
        }
        lifetime = std::min({lifetime, soa->ttl, *minimum});
    }
    return lifetime;
}

Cache::Cache(std::size_t capacity, std::uint32_t max_ttl, Clock clock)
    : capacity_(capacity), max_ttl_(max_ttl), clock_(std::move(clock)) {}

Cache::Time Cache::now() const {
    if (clock_) {
        return clock_();
    }
    return Time{std::chrono::steady_clock::now(), std::chrono::system_clock::now()};
}

bool Cache::store(const Question& question, std::span<const std::uint8_t> reply) {
    const auto decoded = decode_reply(reply);
    return decoded && store(question, *decoded);
}

bool Cache::store(const Question& question, const UpstreamReply& reply) {
    return store_if(question, reply, std::nullopt);
}

bool Cache::store(const Question& question, std::span<const std::uint8_t> reply, std::uint64_t generation) {
    const auto decoded = decode_reply(reply);
    return decoded && store_if(question, *decoded, generation);
}

std::uint64_t Cache::generation() const {
    std::lock_guard lock(mutex_);
    return generation_;
}

void Cache::advance_generation() {
    std::lock_guard lock(mutex_);
    ++generation_;
}

bool Cache::store_if(const Question& question, const UpstreamReply& reply,
                     std::optional<std::uint64_t> generation) {
    if (capacity_ == 0) {
        return false;
    }
    const std::uint32_t lifetime = cache_lifetime(question, reply, max_ttl_);
    if (lifetime == 0) {
        return false;
    }
    Entry entry{CacheKey::of(question), reply.rcode, reply.answers, reply.authority, lifetime, now()};

    std::lock_guard lock(mutex_);
    if (generation && *generation != generation_) {
        return false;
    }
    if (auto found = index_.find(entry.key); found != index_.end()) {
        lru_.erase(found->second);
        index_.erase(found);
    }
    lru_.push_front(std::move(entry));
    index_.emplace(lru_.front().key, lru_.begin());
    while (lru_.size() > capacity_) {
        index_.erase(lru_.back().key);
        lru_.pop_back();
    }
    return true;
}

std::optional<CacheHit> Cache::lookup(const Question& question) {
    if (capacity_ == 0) {
        return std::nullopt;
    }
    const CacheKey key = CacheKey::of(question);
    const Time time = now();

    std::lock_guard lock(mutex_);
    const auto found = index_.find(key);
    if (found == index_.end()) {
        return std::nullopt;
    }
    const Lru::iterator it = found->second;
    const auto expires = expiry(it->stored.steady, it->ttl);
    if (time.steady >= expires) {
        lru_.erase(it);
        index_.erase(found);
        return std::nullopt;
    }
    lru_.splice(lru_.begin(), lru_, it);

    const std::uint32_t elapsed = whole_seconds(time.steady - it->stored.steady);
    const std::uint32_t remaining = whole_seconds(expires - time.steady);
    auto served = [&](std::vector<ResourceRecord> records) {
        for (ResourceRecord& record : records) {
            record.ttl = std::min(record.ttl > elapsed ? record.ttl - elapsed : 0, remaining);
        }
        return records;
    };
    return CacheHit{it->rcode, served(it->answers), served(it->authority)};
}

std::vector<CachedAnswer> Cache::list(const CacheFilter& filter) {
    const Time time = now();
    std::vector<CachedAnswer> answers;

    std::lock_guard lock(mutex_);
    for (auto it = index_.begin(); it != index_.end();) {
        const Entry& entry = *it->second;
        const auto expires = expiry(entry.stored.steady, entry.ttl);
        if (time.steady >= expires) {
            lru_.erase(it->second);
            it = index_.erase(it);
            continue;
        }
        if (matches(entry.key, filter)) {
            answers.push_back(CachedAnswer{entry.key, entry.rcode, entry.answers, entry.authority, entry.ttl,
                                           whole_seconds(expires - time.steady), entry.stored.wall});
        }
        ++it;
    }
    return answers;
}

std::size_t Cache::erase(const CacheFilter& filter) {
    const Time time = now();
    std::size_t erased = 0;

    std::lock_guard lock(mutex_);
    for (auto it = index_.begin(); it != index_.end();) {
        const Entry& entry = *it->second;
        const bool expired = time.steady >= expiry(entry.stored.steady, entry.ttl);
        if (!expired && !matches(entry.key, filter)) {
            ++it;
            continue;
        }
        erased += expired ? 0 : 1;
        lru_.erase(it->second);
        it = index_.erase(it);
    }
    return erased;
}

std::size_t Cache::size() const {
    std::lock_guard lock(mutex_);
    return lru_.size();
}

Response cached_response(const Query& query, const CacheHit& hit) {
    Response response;
    response.id = query.header.id;
    response.opcode = query.header.opcode;
    response.aa = false;
    response.rd = query.header.rd;
    response.ra = true;
    response.rcode = hit.rcode;
    response.question = query.question;
    response.answers = hit.answers;
    response.authority = hit.authority;
    response.edns = query.edns.has_value();
    return response;
}

} // namespace microdns
