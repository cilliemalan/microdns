#include <gtest/gtest.h>

#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <vector>

#include <unistd.h>

#include <sqlite3.h>

#include "microdns/record_store.hpp"

using namespace microdns;

namespace {

template <typename T, typename E>
T ok(std::expected<T, E> result) {
    if constexpr (std::is_same_v<E, StoreError>) {
        EXPECT_TRUE(result.has_value()) << result.error().message;
    } else {
        EXPECT_TRUE(result.has_value()) << result.error();
    }
    return std::move(*result);
}

Record make(std::string_view n, RecordData data, std::optional<std::string> owner = {},
            std::uint32_t ttl = 0) {
    Record r{.id = {}, .name = ok(DomainName::parse(n)), .ttl = ttl, .owner = {}, .data = std::move(data)};
    if (owner) {
        r.owner = ok(Owner::parse(*owner));
    }
    return r;
}

RecordData a(std::string_view address) { return ok(Ipv4Address::parse(address)); }
RecordData txt(std::string_view text) { return ok(TxtData::parse(text)); }
RecordData cname(std::string_view target) {
    return CnameData{ok(DomainName::parse(target, DomainName::Wildcard::forbidden))};
}

RecordStore memory() { return ok(RecordStore::open(":memory:")); }

std::vector<std::string> ids(const std::vector<Record>& records) {
    std::vector<std::string> result;
    for (const auto& r : records) {
        result.push_back(r.id);
    }
    return result;
}

DomainName dn(std::string_view n) { return ok(DomainName::parse(n)); }

// A temporary database path, removed (with its WAL files) on destruction.
class TempDb {
public:
    TempDb() {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        path_ = std::filesystem::temp_directory_path() /
                std::format("microdns_{}_{}_{}.db", info->test_suite_name(), info->name(), ::getpid());
        cleanup();
    }
    ~TempDb() { cleanup(); }
    std::string path() const { return path_.string(); }

    // Runs one statement against the file through a separate connection.
    void exec(const std::string& sql) const {
        sqlite3* db = nullptr;
        ASSERT_EQ(sqlite3_open(path().c_str(), &db), SQLITE_OK);
        EXPECT_EQ(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK) << sqlite3_errmsg(db);
        sqlite3_close(db);
    }

private:
    void cleanup() {
        std::error_code ec;
        for (const char* suffix : {"", "-wal", "-shm"}) {
            std::filesystem::remove(path_.string() + suffix, ec);
        }
    }

    std::filesystem::path path_;
};

} // namespace

TEST(RecordStore, AddAssignsIdsAndUpdatesIndex) {
    auto store = memory();
    auto added = ok(store.add(std::vector{make("a.test", a("192.0.2.1"), {}, 60),
                                          make("b.test", txt("hi"))}));
    ASSERT_EQ(added.size(), 2u);
    EXPECT_FALSE(added[0].id.empty());
    EXPECT_FALSE(added[1].id.empty());
    EXPECT_NE(added[0].id, added[1].id);
    EXPECT_EQ(added[0].ttl, 60u);

    auto reader = store.index().read();
    EXPECT_EQ(reader.size(), 2u);
    EXPECT_EQ(reader.records_at(dn("a.test"), RecordType::A).size(), 1u);
    ASSERT_NE(reader.find(added[1].id), nullptr);
}

TEST(RecordStore, InputIdsAreIgnored) {
    auto store = memory();
    auto record = make("a.test", a("192.0.2.1"));
    record.id = "999";
    auto added = ok(store.add(std::vector{record}));
    EXPECT_NE(added[0].id, "999");
    EXPECT_TRUE(store.get(added[0].id));
}

TEST(RecordStore, DuplicateReturnsExistingRecordWithOriginalTtl) {
    auto store = memory();
    auto first = ok(store.add(std::vector{make("a.test", a("192.0.2.1"), "o", 60)}));
    auto second = ok(store.add(std::vector{make("A.test.", a("192.0.2.1"), "o", 300)}));
    ASSERT_EQ(second.size(), 1u);
    EXPECT_EQ(second[0].id, first[0].id);
    EXPECT_EQ(second[0].ttl, 60u);
    EXPECT_EQ(store.list().size(), 1u);
}

TEST(RecordStore, ReportsHowManyRecordsWereNewlyStored) {
    auto store = memory();
    std::size_t stored = 99;
    ok(store.add(std::vector{make("a.test", a("192.0.2.1")), make("a.test", a("192.0.2.1"))}, &stored));
    EXPECT_EQ(stored, 1u);
    ok(store.add(std::vector{make("a.test", a("192.0.2.1"))}, &stored));
    EXPECT_EQ(stored, 0u);
    ok(store.add(std::vector{make("a.test", a("192.0.2.1")), make("b.test", a("192.0.2.2"))}, &stored));
    EXPECT_EQ(stored, 1u);
}

TEST(RecordStore, SameDataUnderDifferentOwnersIsStoredTwice) {
    auto store = memory();
    ok(store.add(std::vector{make("a.test", a("192.0.2.1"), "x")}));
    ok(store.add(std::vector{make("a.test", a("192.0.2.1"), "y")}));
    ok(store.add(std::vector{make("a.test", a("192.0.2.1"))}));
    EXPECT_EQ(store.list().size(), 3u);
}

TEST(RecordStore, DuplicatesWithinBatchAreStoredOnce) {
    auto store = memory();
    auto existing = ok(store.add(std::vector{make("c.test", txt("old"))}));
    auto added = ok(store.add(std::vector{
        make("a.test", a("192.0.2.1"), {}, 10),
        make("c.test", txt("old"), {}, 99),
        make("a.test", a("192.0.2.1"), {}, 20),
        make("b.test", a("192.0.2.2")),
    }));
    ASSERT_EQ(added.size(), 4u);
    EXPECT_EQ(added[0].id, added[2].id);
    EXPECT_EQ(added[2].ttl, 10u);
    EXPECT_EQ(added[1].id, existing[0].id);
    EXPECT_EQ(added[1].ttl, 0u);
    EXPECT_NE(added[3].id, added[0].id);
    EXPECT_EQ(store.list().size(), 3u);
}

TEST(RecordStore, CnameConflictWithIndexStoresNothing) {
    auto store = memory();
    ok(store.add(std::vector{make("a.test", a("192.0.2.1"))}));
    auto result = store.add(std::vector{make("ok.test", txt("x")), make("a.test", cname("t.test"))});
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().kind, StoreError::Kind::conflict);
    EXPECT_FALSE(result.error().message.empty());
    EXPECT_EQ(store.list().size(), 1u);
}

TEST(RecordStore, CnameConflictWithinBatchStoresNothing) {
    auto store = memory();
    auto result = store.add(std::vector{make("a.test", cname("x.test")), make("a.test", cname("y.test"))});
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().kind, StoreError::Kind::conflict);
    EXPECT_TRUE(store.list().empty());
}

TEST(RecordStore, SameCnameUnderAnotherOwnerIsAllowed) {
    auto store = memory();
    ok(store.add(std::vector{make("a.test", cname("x.test"), "o1")}));
    ok(store.add(std::vector{make("a.test", cname("x.test"), "o2")}));
    EXPECT_EQ(store.list().size(), 2u);
}

TEST(RecordStore, EmptyBatchAddsNothing) {
    auto store = memory();
    EXPECT_TRUE(ok(store.add(std::vector<Record>{})).empty());
}

TEST(RecordStore, GetAndList) {
    auto store = memory();
    auto added = ok(store.add(std::vector{make("a.test", a("192.0.2.1"), "x"), make("b.test", txt("t"))}));
    ASSERT_TRUE(store.get(added[0].id));
    EXPECT_EQ(store.get(added[0].id)->name, dn("a.test"));
    EXPECT_FALSE(store.get("12345"));
    EXPECT_EQ(ids(store.list()), ids(added));
    RecordFilter by_owner{.name = {}, .type = {}, .owner = ok(Owner::parse("x"))};
    EXPECT_EQ(ids(store.list(by_owner)), std::vector{added[0].id});
}

TEST(RecordStore, RemoveById) {
    auto store = memory();
    auto added = ok(store.add(std::vector{make("a.test", a("192.0.2.1"))}));
    EXPECT_TRUE(ok(store.remove(added[0].id)));
    EXPECT_FALSE(ok(store.remove(added[0].id)));
    EXPECT_FALSE(ok(store.remove("not-a-number")));
    EXPECT_EQ(store.index().read().size(), 0u);
}

TEST(RecordStore, RemoveMatchingAndAll) {
    auto store = memory();
    ok(store.add(std::vector{make("a.test", a("192.0.2.1"), "x"), make("b.test", a("192.0.2.2"), "x"),
                             make("c.test", a("192.0.2.3"), "y")}));
    RecordFilter by_owner{.name = {}, .type = {}, .owner = ok(Owner::parse("x"))};
    EXPECT_EQ(ok(store.remove_matching(by_owner)), 2u);
    EXPECT_EQ(store.index().read().size(), 1u);
    EXPECT_EQ(ok(store.remove_all()), 1u);
    EXPECT_EQ(store.index().read().size(), 0u);
    EXPECT_TRUE(store.list().empty());
}

TEST(RecordStore, RemovedRecordCanBeAddedAgainWithNewId) {
    auto store = memory();
    auto first = ok(store.add(std::vector{make("a.test", a("192.0.2.1"))}));
    ok(store.remove(first[0].id));
    auto second = ok(store.add(std::vector{make("a.test", a("192.0.2.1"))}));
    EXPECT_NE(second[0].id, first[0].id);
}

TEST(RecordStore, FailedInsertCommitLeavesIndexUntouched) {
    TempDb db;
    auto store = ok(RecordStore::open(db.path()));
    ok(store.add(std::vector{make("a.test", a("192.0.2.1"))}));
    db.exec("CREATE TRIGGER fail BEFORE INSERT ON records BEGIN SELECT RAISE(ABORT, 'injected'); END");

    auto result = store.add(std::vector{make("b.test", a("192.0.2.2")), make("c.test", a("192.0.2.3"))});
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().kind, StoreError::Kind::storage);
    EXPECT_EQ(store.index().read().size(), 1u);
    EXPECT_EQ(store.index().read().records_at(dn("b.test")), nullptr);
}

TEST(RecordStore, FailedDeleteCommitLeavesIndexUntouched) {
    TempDb db;
    auto store = ok(RecordStore::open(db.path()));
    auto added = ok(store.add(std::vector{make("a.test", a("192.0.2.1"), "x")}));
    db.exec("CREATE TRIGGER fail BEFORE DELETE ON records BEGIN SELECT RAISE(ABORT, 'injected'); END");

    auto by_id = store.remove(added[0].id);
    ASSERT_FALSE(by_id);
    EXPECT_EQ(by_id.error().kind, StoreError::Kind::storage);

    RecordFilter by_owner{.name = {}, .type = {}, .owner = ok(Owner::parse("x"))};
    EXPECT_FALSE(store.remove_matching(by_owner));
    EXPECT_FALSE(store.remove_all());
    EXPECT_EQ(store.index().read().size(), 1u);
    EXPECT_TRUE(store.get(added[0].id));
}

TEST(RecordStore, ReopenRebuildsIndexWithStableIds) {
    TempDb db;
    std::vector<Record> added;
    {
        auto store = ok(RecordStore::open(db.path()));
        added = ok(store.add(std::vector{make("a.test", a("192.0.2.1"), "x", 30),
                                         make("*.w.test", txt("wild")),
                                         make("c.test", cname("a.test"))}));
        ok(store.remove(ok(store.add(std::vector{make("gone.test", txt("bye"))}))[0].id));
    }

    auto store = ok(RecordStore::open(db.path()));
    auto listed = store.list();
    EXPECT_EQ(ids(listed), ids(added));
    for (std::size_t i = 0; i < listed.size(); ++i) {
        EXPECT_TRUE(is_duplicate(listed[i], added[i]));
        EXPECT_EQ(listed[i].ttl, added[i].ttl);
    }
    auto reader = store.index().read();
    EXPECT_EQ(reader.records_at(dn("*.w.test"), RecordType::TXT).size(), 1u);
    EXPECT_TRUE(reader.has_descendants(dn("test")));
    EXPECT_EQ(reader.records_at(dn("gone.test")), nullptr);
}

TEST(RecordStore, OpenReportsRepositoryErrors) {
    TempDb db;
    db.exec("PRAGMA user_version = 7");
    auto result = RecordStore::open(db.path());
    ASSERT_FALSE(result);
    EXPECT_FALSE(result.error().empty());
}

TEST(RecordStoreDeathTest, IndexInsertFailureAfterCommitAborts) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    TempDb db; // Outside the statement so the parent removes the file.
    EXPECT_DEATH(
        {
            auto store = ok(RecordStore::open(db.path()));
            ok(store.add(std::vector{make("a.test", a("192.0.2.1"))}));
            // Make SQLite hand out id 1 again, which the index already holds.
            db.exec("DELETE FROM records; UPDATE sqlite_sequence SET seq = 0 WHERE name = 'records'");
            (void)store.add(std::vector{make("b.test", a("192.0.2.2"))});
        },
        "index no longer matches the database");
}
