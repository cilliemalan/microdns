#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace microdns {

// A bounded queue of log lines drained by its own writer thread (spec §2), so
// the DNS thread never waits on stdout. push() only takes a short lock to
// append; when the queue already holds `capacity` lines the line is dropped
// and counted. stop() writes every queued line before returning.
class LogQueue {
public:
    // Writes one line (without its newline). Called only on the writer thread.
    using Writer = std::function<void(std::string_view line)>;

    // Lines held by the stdout query log before new ones are dropped.
    static constexpr std::size_t default_capacity = 4096;

    LogQueue(std::size_t capacity, Writer writer);

    LogQueue(const LogQueue&) = delete;
    LogQueue& operator=(const LogQueue&) = delete;

    // Calls stop().
    ~LogQueue();

    // Queues `line`. Returns false, without blocking, when the queue is full
    // (the line is dropped and counted) or stopped (the line is discarded).
    bool push(std::string line);

    // Lines dropped because the queue was full.
    std::uint64_t dropped() const { return dropped_.load(std::memory_order_relaxed); }

    // Writes the remaining lines and joins the writer thread. Safe to call more
    // than once, from any thread other than the writer.
    void stop();

private:
    void run();

    const std::size_t capacity_;
    Writer writer_;
    std::mutex mutex_;
    std::condition_variable ready_;
    std::vector<std::string> pending_; // guarded by mutex_
    bool stopping_ = false;            // guarded by mutex_
    std::atomic<std::uint64_t> dropped_{0};
    std::thread thread_; // last, so it starts after the members above
};

} // namespace microdns
