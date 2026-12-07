// Smoke tests proving the third-party dependencies link.
#include <gtest/gtest.h>

#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <App.h>

TEST(Dependencies, NlohmannJsonParses) {
    auto j = nlohmann::json::parse(R"({"name": "example.com", "ttl": 60})");
    EXPECT_EQ(j.at("name").get<std::string>(), "example.com");
    EXPECT_EQ(j.at("ttl").get<int>(), 60);
}

TEST(Dependencies, SqliteRunsSelectOne) {
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(":memory:", &db), SQLITE_OK);

    sqlite3_stmt* stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db, "SELECT 1", -1, &stmt, nullptr), SQLITE_OK);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_ROW);
    EXPECT_EQ(sqlite3_column_int(stmt, 0), 1);
    EXPECT_EQ(sqlite3_step(stmt), SQLITE_DONE);
    sqlite3_finalize(stmt);

    EXPECT_EQ(sqlite3_threadsafe(), 1);
    sqlite3_close(db);
}

TEST(Dependencies, UWebSocketsAppConstructs) {
    uWS::App app;
    EXPECT_FALSE(app.constructorFailed());
}
