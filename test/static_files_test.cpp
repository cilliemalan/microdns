#include <gtest/gtest.h>

#include <array>

#include "microdns/static_files.hpp"

using namespace microdns;

namespace {

constexpr std::array<StaticFile, 2> files{{
    {"/index.html", "text/html; charset=utf-8", "<!doctype html>"},
    {"/assets/index-abc123.js", "text/javascript; charset=utf-8", "console.log(1)"},
}};

} // namespace

TEST(StaticFiles, FindsExactPaths) {
    StaticFiles table(files);
    const StaticFile* js = table.find("/assets/index-abc123.js");
    ASSERT_NE(js, nullptr);
    EXPECT_EQ(js->body, "console.log(1)");
    EXPECT_EQ(table.find("/assets/index-abc123.js/"), nullptr);
    EXPECT_EQ(table.find("/assets/"), nullptr);
    EXPECT_EQ(table.find("/index"), nullptr);
}

TEST(StaticFiles, RootIsIndex) {
    StaticFiles table(files);
    const StaticFile* root = table.find("/");
    ASSERT_NE(root, nullptr);
    EXPECT_EQ(root->path, "/index.html");
    EXPECT_EQ(table.find("/index.html"), root);
}

TEST(StaticFiles, EmptyTableFindsNothing) {
    StaticFiles table;
    EXPECT_TRUE(table.empty());
    EXPECT_EQ(table.find("/"), nullptr);
    EXPECT_FALSE(StaticFiles(files).empty());
}

TEST(StaticFiles, HashedAssetsAreImmutable) {
    EXPECT_EQ(StaticFiles::cache_control("/assets/index-abc123.js"),
              "public, max-age=31536000, immutable");
    EXPECT_EQ(StaticFiles::cache_control("/index.html"), "no-cache");
    EXPECT_EQ(StaticFiles::cache_control("/favicon.svg"), "no-cache");
}
