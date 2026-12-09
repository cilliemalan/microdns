#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "microdns/dns_header.hpp"
#include "microdns/query_handler.hpp"
#include "microdns/wire_name.hpp"

namespace microdns {

// One answered query as the query log API reports it (spec §7).
struct QueryLogEntry {
    std::uint64_t seq = 0; // assigned by QueryLogBuffer::record
    std::chrono::system_clock::time_point time{};
    std::string client; // "address:port"
    Transport transport = Transport::udp;
    // The question name, lowercased, without a trailing dot ("." for the
    // root); absent when the question could not be parsed.
    std::optional<std::string> name;
    std::optional<std::uint16_t> type; // absent when the question could not be parsed
    Rcode rcode = Rcode::noerror;
    std::size_t answers = 0;
    QuerySource source = QuerySource::local;
    bool dropped = false; // no response was sent (v4 spec §2.4); `rcode` is meaningless
};

// Builds an entry (without a sequence number) for a handled query.
QueryLogEntry make_query_log_entry(std::chrono::system_clock::time_point time, std::string client,
                                   Transport transport, const HandledPacket& handled);

// Filters for QueryLogBuffer::list; an absent filter matches every entry.
struct QueryLogFilter {
    std::optional<std::string> name; // compared with QueryLogEntry::name
    std::optional<std::uint16_t> type;
    std::optional<std::uint64_t> after; // only entries with a higher seq
};

// The in-memory query log (spec §7): the most recent `capacity` entries in a
// ring buffer, numbered from 1 by a sequence that survives clear(). The DNS
// thread records and the HTTP thread reads; a mutex held only for the copy
// keeps both sides short.
class QueryLogBuffer {
public:
    // `capacity` must be at least 1; storage grows on demand up to it.
    explicit QueryLogBuffer(std::size_t capacity);

    QueryLogBuffer(const QueryLogBuffer&) = delete;
    QueryLogBuffer& operator=(const QueryLogBuffer&) = delete;

    std::size_t capacity() const { return capacity_; }

    // Appends `entry` with the next sequence number, evicting the oldest entry
    // when full. Returns the sequence number.
    std::uint64_t record(QueryLogEntry entry);

    // The entries matching every given filter, oldest first.
    std::vector<QueryLogEntry> list(const QueryLogFilter& filter = {}) const;

    // Removes every entry and returns how many there were.
    std::size_t clear();

private:
    const std::size_t capacity_;
    mutable std::mutex mutex_;
    std::vector<QueryLogEntry> entries_; // guarded by mutex_; ring once full
    std::size_t oldest_ = 0;             // index of the oldest entry when full
    std::uint64_t next_seq_ = 1;         // guarded by mutex_
};

// A question name as the query log shows it: to_text() ASCII lowercased.
std::string query_log_name(const WireName& name);

// The entry's normalised-name form of an API name filter: ASCII lowercased,
// one trailing dot removed (except for the root "."). nullopt for empty text.
std::optional<std::string> normalise_query_name(std::string_view text);

// "2026-12-08T10:15:30.123Z": UTC with millisecond precision.
std::string format_utc_millis(std::chrono::system_clock::time_point time);

} // namespace microdns
