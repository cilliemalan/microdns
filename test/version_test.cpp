#include <gtest/gtest.h>

#include "microdns/version.hpp"

TEST(Version, MatchesProjectVersion) {
    EXPECT_EQ(microdns::version(), "0.1.0");
}
