#include <gtest/gtest.h>

#include <future>
#include <mutex>
#include <string>
#include <vector>

#include "microdns/log_queue.hpp"

using namespace microdns;

namespace {

// Collects written lines; thread-safe because the queue writes on its own thread.
struct Collected {
    std::mutex mutex;
    std::vector<std::string> lines;

    LogQueue::Writer writer() {
        return [this](std::string_view line) {
            std::lock_guard lock(mutex);
            lines.emplace_back(line);
        };
    }

    std::vector<std::string> snapshot() {
        std::lock_guard lock(mutex);
        return lines;
    }
};

} // namespace

TEST(LogQueue, WritesLinesInOrder) {
    Collected out;
    LogQueue queue(16, out.writer());
    EXPECT_TRUE(queue.push("one"));
    EXPECT_TRUE(queue.push("two"));
    EXPECT_TRUE(queue.push("three"));
    queue.stop();
    EXPECT_EQ(out.snapshot(), (std::vector<std::string>{"one", "two", "three"}));
    EXPECT_EQ(queue.dropped(), 0u);
}

TEST(LogQueue, DropsLinesWhenFullWithoutBlocking) {
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    std::vector<std::string> written;
    bool first = true;
    LogQueue queue(3, [&](std::string_view line) {
        if (first) {
            first = false;
            entered.set_value();
            released.wait();
        }
        written.emplace_back(line);
    });

    // The writer takes "held" and blocks, leaving the queue empty.
    ASSERT_TRUE(queue.push("held"));
    entered.get_future().wait();

    EXPECT_TRUE(queue.push("a"));
    EXPECT_TRUE(queue.push("b"));
    EXPECT_TRUE(queue.push("c"));
    EXPECT_FALSE(queue.push("d"));
    EXPECT_FALSE(queue.push("e"));
    EXPECT_EQ(queue.dropped(), 2u);

    release.set_value();
    queue.stop();
    EXPECT_EQ(written, (std::vector<std::string>{"held", "a", "b", "c"}));
}

TEST(LogQueue, StopFlushesQueuedLines) {
    Collected out;
    LogQueue queue(1000, out.writer());
    for (int i = 0; i < 500; ++i) {
        ASSERT_TRUE(queue.push(std::to_string(i)));
    }
    queue.stop();
    const auto lines = out.snapshot();
    ASSERT_EQ(lines.size(), 500u);
    EXPECT_EQ(lines.front(), "0");
    EXPECT_EQ(lines.back(), "499");
}

TEST(LogQueue, PushAfterStopIsRejected) {
    Collected out;
    LogQueue queue(4, out.writer());
    queue.stop();
    queue.stop(); // idempotent
    EXPECT_FALSE(queue.push("late"));
    EXPECT_TRUE(out.snapshot().empty());
}

TEST(LogQueue, DestructorFlushes) {
    Collected out;
    {
        LogQueue queue(4, out.writer());
        queue.push("last");
    }
    EXPECT_EQ(out.snapshot(), (std::vector<std::string>{"last"}));
}
