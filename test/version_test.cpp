#include <gtest/gtest.h>

#include "microdns/version.hpp"

TEST(Version, MatchesProjectVersion) {
    EXPECT_EQ(microdns::version(), "3.1.0");
}
