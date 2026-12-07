#include <gtest/gtest.h>

#include "microdns/version.hpp"

// Placeholder until the in-process server fixture exists (todo phase 8): proves
// the integration test executable builds and links against libmicrodns.
TEST(IntegrationSmoke, LinksAgainstLibrary) {
    EXPECT_FALSE(microdns::version().empty());
}
