#include "microdns/log_queue.hpp"

#include <utility>

namespace microdns {

LogQueue::LogQueue(std::size_t capacity, Writer writer)
    : capacity_(capacity), writer_(std::move(writer)), thread_([this] { run(); }) {}

LogQueue::~LogQueue() { stop(); }

bool LogQueue::push(std::string line) {
    {
        std::lock_guard lock(mutex_);
        if (stopping_) {
            return false;
        }
        if (pending_.size() >= capacity_) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        pending_.push_back(std::move(line));
    }
    ready_.notify_one();
    return true;
}

void LogQueue::stop() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    ready_.notify_one();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void LogQueue::run() {
    std::vector<std::string> batch;
    for (;;) {
        bool last = false;
        {
            std::unique_lock lock(mutex_);
            ready_.wait(lock, [this] { return stopping_ || !pending_.empty(); });
            // Take the whole queue at once so writing happens without the lock.
            batch.swap(pending_);
            last = stopping_;
        }
        for (const auto& line : batch) {
            writer_(line);
        }
        batch.clear();
        if (last) {
            return;
        }
    }
}

} // namespace microdns
