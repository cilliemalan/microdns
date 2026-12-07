#include <gtest/gtest.h>

#include "microdns/greeting.hpp"

TEST(Greeting, ReturnsHelloWorld) {
    EXPECT_EQ(microdns::greeting(), "Hello, world!");
}
