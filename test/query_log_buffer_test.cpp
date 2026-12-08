#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

#include "microdns/query_log_buffer.hpp"

using namespace microdns;
using namespace std::chrono_literals;

namespace {

QueryLogEntry entry(std::string name, std::uint16_t type = 1) {
    QueryLogEntry e;
    e.client = "127.0.0.1:5000";
    e.name = std::move(name);
    e.type = type;
    return e;
}

std::vector<std::uint64_t> seqs(const std::vector<QueryLogEntry>& entries) {
    std::vector<std::uint64_t> result;
    for (const auto& e : entries) {
        result.push_back(e.seq);
    }
    return result;
}

} // namespace

TEST(QueryLogBuffer, NumbersEntriesFromOneAndListsOldestFirst) {
    QueryLogBuffer log(10);
    EXPECT_EQ(log.record(entry("a.test")), 1u);
    EXPECT_EQ(log.record(entry("b.test")), 2u);
    const auto entries = log.list();
    ASSERT_EQ(entries.size(), 2u);
    EXPECT_EQ(entries[0].seq, 1u);
    EXPECT_EQ(entries[0].name, "a.test");
    EXPECT_EQ(entries[1].seq, 2u);
    EXPECT_EQ(entries[1].name, "b.test");
}

TEST(QueryLogBuffer, EvictsTheOldestWhenFull) {
    QueryLogBuffer log(3);
    for (int i = 0; i < 7; ++i) {
        log.record(entry("a.test"));
    }
    EXPECT_EQ(seqs(log.list()), (std::vector<std::uint64_t>{5, 6, 7}));
}

TEST(QueryLogBuffer, ClearReturnsTheCountAndKeepsTheSequence) {
    QueryLogBuffer log(3);
    for (int i = 0; i < 5; ++i) {
        log.record(entry("a.test"));
    }
    EXPECT_EQ(log.clear(), 3u);
    EXPECT_TRUE(log.list().empty());
    EXPECT_EQ(log.clear(), 0u);
    EXPECT_EQ(log.record(entry("a.test")), 6u);
    EXPECT_EQ(seqs(log.list()), (std::vector<std::uint64_t>{6}));
}

TEST(QueryLogBuffer, FiltersByNameTypeAndAfter) {
    QueryLogBuffer log(10);
    log.record(entry("a.test", 1));  // 1
    log.record(entry("b.test", 1));  // 2
    log.record(entry("a.test", 28)); // 3
    log.record(entry("a.test", 1));  // 4
    QueryLogEntry formerr;          // 5: no question
    log.record(formerr);

    QueryLogFilter by_name;
    by_name.name = "a.test";
    EXPECT_EQ(seqs(log.list(by_name)), (std::vector<std::uint64_t>{1, 3, 4}));
    QueryLogFilter by_type;
    by_type.type = 1;
    EXPECT_EQ(seqs(log.list(by_type)), (std::vector<std::uint64_t>{1, 2, 4}));
    QueryLogFilter after;
    after.after = 2;
    EXPECT_EQ(seqs(log.list(after)), (std::vector<std::uint64_t>{3, 4, 5}));
    after.after = 5;
    EXPECT_TRUE(log.list(after).empty());
    const QueryLogFilter all{"a.test", 1, 1};
    EXPECT_EQ(seqs(log.list(all)), (std::vector<std::uint64_t>{4}));
}

TEST(QueryLogBuffer, OneWriterAndOneReaderConcurrently) {
    QueryLogBuffer log(64);
    constexpr std::uint64_t total = 20'000;
    std::atomic<bool> done{false};
    std::thread writer([&] {
        for (std::uint64_t i = 0; i < total; ++i) {
            log.record(entry("a.test"));
        }
        done = true;
    });
    bool ordered = true;
    while (!done) {
        const auto entries = log.list();
        for (std::size_t i = 1; i < entries.size(); ++i) {
            ordered = ordered && entries[i].seq == entries[i - 1].seq + 1;
        }
    }
    writer.join();
    EXPECT_TRUE(ordered);
    const auto entries = log.list();
    ASSERT_EQ(entries.size(), 64u);
    EXPECT_EQ(entries.back().seq, total);
}

TEST(QueryLogBuffer, BuildsEntriesFromHandledPackets) {
    HandledPacket handled;
    handled.question = Question{WireName{{"API", "Test"}}, 33, class_in};
    handled.rcode = Rcode::nxdomain;
    handled.answers = 0;
    const auto time = std::chrono::system_clock::time_point(1s);
    const auto e = make_query_log_entry(time, "1.2.3.4:5", Transport::tcp, handled);
    EXPECT_EQ(e.time, time);
    EXPECT_EQ(e.client, "1.2.3.4:5");
    EXPECT_EQ(e.transport, Transport::tcp);
    EXPECT_EQ(e.name, "api.test");
    EXPECT_EQ(e.type, 33);
    EXPECT_EQ(e.rcode, Rcode::nxdomain);
    EXPECT_EQ(e.source, QuerySource::local);

    HandledPacket formerr;
    formerr.rcode = Rcode::formerr;
    const auto f = make_query_log_entry(time, "1.2.3.4:5", Transport::udp, formerr);
    EXPECT_FALSE(f.name.has_value());
    EXPECT_FALSE(f.type.has_value());
}

TEST(QueryLogBuffer, NormalisesNameFilters) {
    EXPECT_EQ(normalise_query_name("API.Test."), "api.test");
    EXPECT_EQ(normalise_query_name("api.test"), "api.test");
    EXPECT_EQ(normalise_query_name("."), ".");
    EXPECT_EQ(normalise_query_name(""), std::nullopt);
}

TEST(QueryLogBuffer, FormatsUtcWithMilliseconds) {
    using namespace std::chrono;
    const auto time = sys_days{2026y / December / 8} + 10h + 15min + 30s + 123ms + 456us;
    EXPECT_EQ(format_utc_millis(time), "2026-12-08T10:15:30.123Z");
    EXPECT_EQ(format_utc_millis(sys_days{2026y / January / 1}), "2026-01-01T00:00:00.000Z");
}
