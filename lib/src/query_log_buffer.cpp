#include "microdns/query_log_buffer.hpp"

#include <format>
#include <utility>

namespace microdns {

namespace {

char ascii_lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

std::string lowercase(std::string text) {
    for (char& c : text) {
        c = ascii_lower(c);
    }
    return text;
}

bool matches(const QueryLogEntry& entry, const QueryLogFilter& filter) {
    if (filter.after && entry.seq <= *filter.after) {
        return false;
    }
    if (filter.name && entry.name != filter.name) {
        return false;
    }
    if (filter.type && entry.type != filter.type) {
        return false;
    }
    return true;
}

} // namespace

std::string query_log_name(const WireName& name) { return lowercase(name.to_text()); }

QueryLogEntry make_query_log_entry(std::chrono::system_clock::time_point time, std::string client,
                                   Transport transport, const HandledPacket& handled) {
    QueryLogEntry entry;
    entry.time = time;
    entry.client = std::move(client);
    entry.transport = transport;
    if (handled.question) {
        entry.name = query_log_name(handled.question->name);
        entry.type = handled.question->type;
    }
    entry.rcode = handled.rcode;
    entry.answers = handled.answers;
    entry.source = handled.source;
    entry.dropped = handled.dropped;
    return entry;
}

QueryLogBuffer::QueryLogBuffer(std::size_t capacity) : capacity_(capacity == 0 ? 1 : capacity) {}

std::uint64_t QueryLogBuffer::record(QueryLogEntry entry) {
    std::lock_guard lock(mutex_);
    entry.seq = next_seq_++;
    const std::uint64_t seq = entry.seq;
    if (entries_.size() < capacity_) {
        entries_.push_back(std::move(entry));
    } else {
        entries_[oldest_] = std::move(entry);
        oldest_ = (oldest_ + 1) % capacity_;
    }
    return seq;
}

std::vector<QueryLogEntry> QueryLogBuffer::list(const QueryLogFilter& filter) const {
    std::vector<QueryLogEntry> result;
    std::lock_guard lock(mutex_);
    const std::size_t size = entries_.size();
    for (std::size_t i = 0; i < size; ++i) {
        const auto& entry = entries_[(oldest_ + i) % size];
        if (matches(entry, filter)) {
            result.push_back(entry);
        }
    }
    return result;
}

std::size_t QueryLogBuffer::clear() {
    std::lock_guard lock(mutex_);
    const std::size_t count = entries_.size();
    entries_.clear();
    oldest_ = 0;
    return count;
}

std::optional<std::string> normalise_query_name(std::string_view text) {
    if (text.empty()) {
        return std::nullopt;
    }
    if (text.size() > 1 && text.back() == '.') {
        text.remove_suffix(1);
    }
    return lowercase(std::string(text));
}

std::string format_utc_millis(std::chrono::system_clock::time_point time) {
    const auto millis = std::chrono::floor<std::chrono::milliseconds>(time);
    return std::format("{:%Y-%m-%dT%H:%M:%S}Z", millis);
}

} // namespace microdns
