#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <unordered_map>
#include <variant>
#include <vector>

#include "microdns/config.hpp"
#include "microdns/dns_question.hpp"
#include "microdns/query_handler.hpp"

namespace microdns {

// The forwarding state machine (v2 spec §6), free of I/O so it runs in unit
// tests against a fake upstream. The DNS loop feeds it events (a query to
// forward, a reply or error on an upstream socket, the clock passing a
// deadline) and carries out the actions it returns:
//
// - `Send`: open a new socket to `upstreams()[upstream]` over `transport`
//   (closing any earlier one of the same query) and send `message`.
// - `Finish`: close the query's socket and answer the client with `reply`,
//   which carries the client's ID; nullopt means SERVFAIL.
//
// Upstreams are tried in list order. Each attempt goes out with a new random
// ID and gets `attempt_timeout`. A reply is accepted only from the attempt's
// upstream address and port, with QR set and a matching ID and question
// (names compared case-insensitively); anything else is ignored. A truncated
// UDP reply is retried against the same upstream over TCP with a fresh
// deadline. A timeout or socket error moves on to the next upstream; when none
// is left the query finishes with nullopt.
class Forwarder {
public:
    using Clock = std::chrono::steady_clock;
    using Id = std::uint64_t;
    using RandomId = std::function<std::uint16_t()>;

    static constexpr std::chrono::milliseconds attempt_timeout{2000};

    struct Send {
        Id id = 0;
        std::size_t upstream = 0; // index into upstreams()
        Transport transport = Transport::udp;
        std::vector<std::uint8_t> message; // without a TCP length prefix

        friend bool operator==(const Send&, const Send&) = default;
    };

    struct Finish {
        Id id = 0;
        std::optional<std::vector<std::uint8_t>> reply; // nullopt: SERVFAIL

        friend bool operator==(const Finish&, const Finish&) = default;
    };

    using Action = std::variant<Send, Finish>;

    // `random` supplies upstream query IDs; empty means a seeded PRNG.
    explicit Forwarder(std::vector<Upstream> upstreams, RandomId random = {});

    const std::vector<Upstream>& upstreams() const { return upstreams_; }

    // Starts forwarding `query`, a client's query as received. Its first send
    // is returned; a packet that is not a well-formed query, or an empty
    // upstream list, finishes at once with nullopt.
    Action start(std::span<const std::uint8_t> query, Clock::time_point now);

    // A message arrived on the socket of query `id` from `from`. Returns
    // nullopt when it is ignored (unknown query, wrong transport, sender, ID
    // or question).
    std::optional<Action> on_reply(Id id, const Upstream& from, Transport transport,
                                   std::span<const std::uint8_t> reply, Clock::time_point now);

    // The socket of query `id` failed (say ICMP port unreachable, or a TCP
    // connection that closed early): move on to the next upstream. Nullopt
    // for an unknown query.
    std::optional<Action> on_error(Id id, Clock::time_point now);

    // Moves every query whose deadline is at or before `now` on to its next
    // upstream (or finishes it).
    std::vector<Action> expire(Clock::time_point now);

    // The earliest deadline among queries in flight; nullopt with none.
    std::optional<Clock::time_point> next_deadline() const;

    // Drops query `id` without an answer (say its TCP client went away).
    void cancel(Id id) { pending_.erase(id); }

    std::size_t in_flight() const { return pending_.size(); }

private:
    struct Pending {
        std::vector<std::uint8_t> message; // the query, ID rewritten per attempt
        Question question;
        std::uint16_t client_id = 0;
        std::uint16_t upstream_id = 0;
        std::size_t upstream = 0;
        Transport transport = Transport::udp;
        Clock::time_point deadline;
    };

    Send send(Id id, Pending& pending, Clock::time_point now);
    Action next_upstream(Id id, Pending& pending, Clock::time_point now);

    std::vector<Upstream> upstreams_;
    RandomId random_;
    std::unordered_map<Id, Pending> pending_;
    Id next_id_ = 1;
};

// True when `a` and `b` name the same address and port, whatever the
// spelling of the address ("::1" and "0:0::1" are equal).
bool same_endpoint(const Upstream& a, const Upstream& b);

} // namespace microdns
