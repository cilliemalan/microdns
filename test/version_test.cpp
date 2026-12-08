#include <gtest/gtest.h>

#include "microdns/version.hpp"

TEST(Version, MatchesProjectVersion) {
    EXPECT_EQ(microdns::version(), "2.0.0");
}
