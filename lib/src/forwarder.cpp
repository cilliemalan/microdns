#include "microdns/forwarder.hpp"

#include <arpa/inet.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <random>
#include <utility>

#include "microdns/dns_header.hpp"
#include "microdns/dns_message.hpp"
#include "microdns/wire_bytes.hpp"

namespace microdns {

namespace {

Forwarder::RandomId default_random() {
    auto engine = std::make_shared<std::mt19937>(std::random_device{}());
    return [engine] {
        return static_cast<std::uint16_t>(std::uniform_int_distribution<unsigned>(0, 0xffff)(*engine));
    };
}

void write_id(std::vector<std::uint8_t>& message, std::uint16_t id) {
    message[0] = static_cast<std::uint8_t>(id >> 8);
    message[1] = static_cast<std::uint8_t>(id & 0xff);
}

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

bool same_name(const WireName& a, const WireName& b) {
    return std::ranges::equal(a.labels, b.labels, [](const std::string& x, const std::string& y) {
        return std::ranges::equal(x, y, [](char p, char q) { return lower(p) == lower(q); });
    });
}

// True when `reply` answers `question` under `id`: QR set, the same ID, and
// exactly the question that was sent.
bool matches(std::span<const std::uint8_t> reply, std::uint16_t id, const Question& question) {
    ByteReader reader(reply);
    const auto header = decode_header(reader);
    if (!header || !header->qr || header->id != id || header->qdcount != 1) {
        return false;
    }
    const auto received = decode_question(reader);
    return received && received->type == question.type && received->qclass == question.qclass &&
           same_name(received->name, question.name);
}

bool is_truncated(std::span<const std::uint8_t> reply) {
    ByteReader reader(reply);
    const auto header = decode_header(reader);
    return header && header->tc;
}

} // namespace

bool same_endpoint(const Upstream& a, const Upstream& b) {
    if (a.port != b.port) {
        return false;
    }
    in_addr a4{}, b4{};
    if (inet_pton(AF_INET, a.address.c_str(), &a4) == 1) {
        return inet_pton(AF_INET, b.address.c_str(), &b4) == 1 && a4.s_addr == b4.s_addr;
    }
    in6_addr a6{}, b6{};
    return inet_pton(AF_INET6, a.address.c_str(), &a6) == 1 &&
           inet_pton(AF_INET6, b.address.c_str(), &b6) == 1 &&
           std::memcmp(&a6, &b6, sizeof a6) == 0;
}

Forwarder::Forwarder(std::vector<Upstream> upstreams, RandomId random)
    : upstreams_(std::move(upstreams)), random_(random ? std::move(random) : default_random()) {}

Forwarder::Action Forwarder::start(std::span<const std::uint8_t> query, Clock::time_point now) {
    const Id id = next_id_++;
    const auto parsed = parse_query(query);
    const auto* valid = std::get_if<Query>(&parsed);
    if (valid == nullptr || upstreams_.empty()) {
        return Finish{id, std::nullopt};
    }
    Pending pending;
    pending.message.assign(query.begin(), query.end());
    pending.question = valid->question;
    pending.client_id = valid->header.id;
    auto [it, inserted] = pending_.emplace(id, std::move(pending));
    return send(id, it->second, now);
}

Forwarder::Send Forwarder::send(Id id, Pending& pending, Clock::time_point now) {
    pending.upstream_id = random_();
    pending.deadline = now + attempt_timeout;
    write_id(pending.message, pending.upstream_id);
    return Send{id, pending.upstream, pending.transport, pending.message};
}

Forwarder::Action Forwarder::next_upstream(Id id, Pending& pending, Clock::time_point now) {
    if (pending.upstream + 1 >= upstreams_.size()) {
        pending_.erase(id);
        return Finish{id, std::nullopt};
    }
    ++pending.upstream;
    pending.transport = Transport::udp;
    return send(id, pending, now);
}

std::optional<Forwarder::Action> Forwarder::on_reply(Id id, const Upstream& from, Transport transport,
                                                     std::span<const std::uint8_t> reply,
                                                     Clock::time_point now) {
    const auto it = pending_.find(id);
    if (it == pending_.end()) {
        return std::nullopt;
    }
    Pending& pending = it->second;
    if (transport != pending.transport || !same_endpoint(from, upstreams_[pending.upstream]) ||
        !matches(reply, pending.upstream_id, pending.question)) {
        return std::nullopt;
    }
    if (transport == Transport::udp && is_truncated(reply)) {
        pending.transport = Transport::tcp;
        return send(id, pending, now);
    }
    std::vector<std::uint8_t> relayed(reply.begin(), reply.end());
    write_id(relayed, pending.client_id);
    pending_.erase(it);
    return Finish{id, std::move(relayed)};
}

std::optional<Forwarder::Action> Forwarder::on_error(Id id, Clock::time_point now) {
    const auto it = pending_.find(id);
    if (it == pending_.end()) {
        return std::nullopt;
    }
    return next_upstream(id, it->second, now);
}

std::vector<Forwarder::Action> Forwarder::expire(Clock::time_point now) {
    std::vector<Id> expired;
    for (const auto& [id, pending] : pending_) {
        if (pending.deadline <= now) {
            expired.push_back(id);
        }
    }
    std::ranges::sort(expired); // oldest first, for a stable order
    std::vector<Action> actions;
    actions.reserve(expired.size());
    for (const Id id : expired) {
        actions.push_back(next_upstream(id, pending_.at(id), now));
    }
    return actions;
}

std::optional<Forwarder::Clock::time_point> Forwarder::next_deadline() const {
    std::optional<Clock::time_point> earliest;
    for (const auto& [id, pending] : pending_) {
        if (!earliest || pending.deadline < *earliest) {
            earliest = pending.deadline;
        }
    }
    return earliest;
}

} // namespace microdns
