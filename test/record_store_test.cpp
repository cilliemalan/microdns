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

TEST(RecordStore, ReplaceSwapsTheSetWithNewIds) {
    auto store = memory();
    auto old = ok(store.add(std::vector{make("api.test", a("192.0.2.1"), "alice"),
                                        make("api.test", a("192.0.2.2"), "bob"),
                                        make("api.test", txt("keep"))}));

    auto next = ok(store.replace(dn("api.test"), RecordType::A,
                                 std::vector{make("api.test", a("192.0.2.2"), "bob"),
                                             make("api.test", a("192.0.2.3"), {}, 60)}));
    ASSERT_EQ(next.size(), 2u);
    EXPECT_EQ(next[0].data, a("192.0.2.2"));
    EXPECT_EQ(next[1].data, a("192.0.2.3"));
    EXPECT_EQ(next[1].ttl, 60u);
    for (const Record& r : next) {
        for (const Record& o : old) {
            EXPECT_NE(r.id, o.id);
        }
    }

    auto listed = store.list();
    EXPECT_EQ(ids(listed), (std::vector<std::string>{old[2].id, next[0].id, next[1].id}));
    EXPECT_EQ(store.index().read().records_at(dn("api.test"), RecordType::A).size(), 2u);
}

TEST(RecordStore, ReplaceCollapsesDuplicatesToTheFirst) {
    auto store = memory();
    auto next = ok(store.replace(dn("api.test"), RecordType::A,
                                 std::vector{make("api.test", a("192.0.2.1"), {}, 10),
                                             make("api.test", a("192.0.2.1"), {}, 20),
                                             make("api.test", a("192.0.2.1"), "x")}));
    ASSERT_EQ(next.size(), 2u);
    EXPECT_EQ(next[0].ttl, 10u);
    EXPECT_EQ(next[1].owner, ok(Owner::parse("x")));
    EXPECT_EQ(store.list().size(), 2u);
}

TEST(RecordStore, ReplaceWithNothingDeletesTheSet) {
    auto store = memory();
    ok(store.add(std::vector{make("api.test", a("192.0.2.1")), make("api.test", txt("keep"))}));
    EXPECT_TRUE(ok(store.replace(dn("api.test"), RecordType::A, {})).empty());
    auto listed = store.list();
    ASSERT_EQ(listed.size(), 1u);
    EXPECT_EQ(listed[0].data, txt("keep"));
}

TEST(RecordStore, ReplaceRejectsRecordsOutsideTheSet) {
    auto store = memory();
    auto wrong_name = store.replace(dn("api.test"), RecordType::A, std::vector{make("web.test", a("192.0.2.1"))});
    ASSERT_FALSE(wrong_name);
    EXPECT_EQ(wrong_name.error().kind, StoreError::Kind::invalid);
    auto wrong_type = store.replace(dn("api.test"), RecordType::A, std::vector{make("api.test", txt("t"))});
    ASSERT_FALSE(wrong_type);
    EXPECT_EQ(wrong_type.error().kind, StoreError::Kind::invalid);
    EXPECT_TRUE(store.list().empty());
}

TEST(RecordStore, ReplaceChecksCnameRulesAgainstTheResult) {
    auto store = memory();
    auto alias = ok(store.add(std::vector{make("alias.test", cname("a.test"), "x"),
                                          make("host.test", txt("t"))}));

    // Swapping a CNAME's target is allowed: the old CNAME goes away.
    auto swapped = ok(store.replace(dn("alias.test"), RecordType::CNAME,
                                    std::vector{make("alias.test", cname("b.test"))}));
    ASSERT_EQ(swapped.size(), 1u);

    auto conflict = store.replace(dn("host.test"), RecordType::CNAME,
                                  std::vector{make("host.test", cname("a.test"))});
    ASSERT_FALSE(conflict);
    EXPECT_EQ(conflict.error().kind, StoreError::Kind::conflict);
    EXPECT_EQ(store.index().read().records_at(dn("host.test"), RecordType::CNAME).size(), 0u);
    EXPECT_EQ(store.list().size(), 2u);
}

TEST(RecordStore, FailedReplaceCommitLeavesIndexUntouched) {
    TempDb db;
    auto store = ok(RecordStore::open(db.path()));
    auto old = ok(store.add(std::vector{make("a.test", a("192.0.2.1"))}));
    db.exec("CREATE TRIGGER fail BEFORE INSERT ON records BEGIN SELECT RAISE(ABORT, 'injected'); END");

    auto result = store.replace(dn("a.test"), RecordType::A, std::vector{make("a.test", a("192.0.2.2"))});
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().kind, StoreError::Kind::storage);
    EXPECT_TRUE(store.get(old[0].id));
    EXPECT_EQ(store.index().read().records_at(dn("a.test"), RecordType::A).size(), 1u);
}

TEST(RecordStore, ReplacementSurvivesReopen) {
    TempDb db;
    std::vector<Record> next;
    {
        auto store = ok(RecordStore::open(db.path()));
        ok(store.add(std::vector{make("a.test", a("192.0.2.1"))}));
        next = ok(store.replace(dn("a.test"), RecordType::A, std::vector{make("a.test", a("192.0.2.2"))}));
    }
    auto store = ok(RecordStore::open(db.path()));
    EXPECT_EQ(ids(store.list()), ids(next));
}

TEST(RecordStore, UpdateKeepsTheIdAndTakesTheRest) {
    auto store = memory();
    auto old = ok(store.add(std::vector{make("a.test", a("192.0.2.1"), "alice", 60),
                                        make("a.test", a("192.0.2.2"))}));
    Record next = make("a.test", a("192.0.2.9"), {}, 300);
    next.id = "ignored";
    auto updated = ok(store.update(old[0].id, next));
    EXPECT_EQ(updated.id, old[0].id);
    EXPECT_EQ(updated.data, a("192.0.2.9"));
    EXPECT_EQ(updated.ttl, 300u);
    EXPECT_FALSE(updated.owner);
    EXPECT_EQ(store.get(old[0].id)->data, a("192.0.2.9"));
    EXPECT_EQ(ids(store.list()), ids(old));
}

TEST(RecordStore, UpdateToItsOwnDataChangesOnlyTheTtl) {
    auto store = memory();
    auto old = ok(store.add(std::vector{make("a.test", a("192.0.2.1"), "alice", 60)}));
    auto updated = ok(store.update(old[0].id, make("a.test", a("192.0.2.1"), "alice", 120)));
    EXPECT_EQ(updated.ttl, 120u);
}

TEST(RecordStore, UpdateOfAnUnknownIdIsNotFound) {
    auto store = memory();
    auto result = store.update("42", make("a.test", a("192.0.2.1")));
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().kind, StoreError::Kind::not_found);
}

TEST(RecordStore, UpdateCannotChangeNameOrType) {
    auto store = memory();
    auto old = ok(store.add(std::vector{make("a.test", a("192.0.2.1"))}));
    for (const Record& next : {make("b.test", a("192.0.2.1")), make("a.test", txt("t"))}) {
        auto result = store.update(old[0].id, next);
        ASSERT_FALSE(result);
        EXPECT_EQ(result.error().kind, StoreError::Kind::invalid);
    }
    EXPECT_EQ(store.get(old[0].id)->data, a("192.0.2.1"));
}

TEST(RecordStore, UpdateIntoAnotherRecordOfTheSetConflicts) {
    auto store = memory();
    auto old = ok(store.add(std::vector{make("a.test", a("192.0.2.1"), "x"), make("a.test", a("192.0.2.2"))}));
    auto result = store.update(old[1].id, make("a.test", a("192.0.2.1"), "x", 99));
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().kind, StoreError::Kind::conflict);
    EXPECT_EQ(store.get(old[1].id)->data, a("192.0.2.2"));
    // The same data under another owner is a different record.
    EXPECT_TRUE(store.update(old[1].id, make("a.test", a("192.0.2.1"))));
}

TEST(RecordStore, UpdateChecksCnameRulesAgainstTheResult) {
    auto store = memory();
    auto old = ok(store.add(std::vector{make("alias.test", cname("a.test"), "x"),
                                        make("alias.test", cname("a.test"), "y")}));
    // Changing one of two CNAMEs leaves two targets at the name.
    auto result = store.update(old[0].id, make("alias.test", cname("b.test"), "x"));
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().kind, StoreError::Kind::conflict);

    // A lone CNAME can change its target.
    ok(store.remove(old[1].id));
    auto updated = ok(store.update(old[0].id, make("alias.test", cname("b.test"), "x")));
    EXPECT_EQ(updated.data, cname("b.test"));
}

TEST(RecordStore, FailedUpdateCommitLeavesIndexUntouched) {
    TempDb db;
    auto store = ok(RecordStore::open(db.path()));
    auto old = ok(store.add(std::vector{make("a.test", a("192.0.2.1"))}));
    db.exec("CREATE TRIGGER fail BEFORE UPDATE ON records BEGIN SELECT RAISE(ABORT, 'injected'); END");

    auto result = store.update(old[0].id, make("a.test", a("192.0.2.2")));
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().kind, StoreError::Kind::storage);
    EXPECT_EQ(store.get(old[0].id)->data, a("192.0.2.1"));
}

TEST(RecordStore, UpdateSurvivesReopen) {
    TempDb db;
    std::string id;
    {
        auto store = ok(RecordStore::open(db.path()));
        id = ok(store.add(std::vector{make("a.test", a("192.0.2.1"))}))[0].id;
        ok(store.update(id, make("a.test", a("192.0.2.2"), "x", 30)));
    }
    auto store = ok(RecordStore::open(db.path()));
    auto record = store.get(id);
    ASSERT_TRUE(record);
    EXPECT_EQ(record->data, a("192.0.2.2"));
    EXPECT_EQ(record->ttl, 30u);
    EXPECT_EQ(record->owner->str(), "x");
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

TEST(RecordStore, StartsWithTheConfigZones) {
    std::vector config_zones{dn("internal"), dn("test")};
    auto store = ok(RecordStore::open(":memory:", config_zones));
    std::vector<Zone> expected{{dn("internal"), ZoneSource::config}, {dn("test"), ZoneSource::config}};
    EXPECT_EQ(store.zones().list(), expected);
}

TEST(RecordStore, AddZoneStoresAnApiZone) {
    auto store = memory();
    auto added = ok(store.add_zone(dn("test")));
    EXPECT_TRUE(added.created);
    EXPECT_EQ(added.zone, (Zone{dn("test"), ZoneSource::api}));
    EXPECT_EQ(store.zones().enclosing(dn("a.test")), dn("test"));

    auto again = ok(store.add_zone(dn("test")));
    EXPECT_FALSE(again.created);
    EXPECT_EQ(again.zone, (Zone{dn("test"), ZoneSource::api}));
}

TEST(RecordStore, AddZoneReturnsAnExistingConfigZone) {
    std::vector config_zones{dn("test")};
    auto store = ok(RecordStore::open(":memory:", config_zones));
    auto added = ok(store.add_zone(dn("test")));
    EXPECT_FALSE(added.created);
    EXPECT_EQ(added.zone.source, ZoneSource::config);
}

TEST(RecordStore, AddZoneRejectsWildcards) {
    auto store = memory();
    auto result = store.add_zone(dn("*.test"));
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().kind, StoreError::Kind::invalid);
    EXPECT_TRUE(store.zones().empty());
}

TEST(RecordStore, RemoveZoneLeavesRecords) {
    auto store = memory();
    ok(store.add(std::vector{make("a.test", a("192.0.2.1"))}));
    ok(store.add_zone(dn("test")));
    EXPECT_TRUE(ok(store.remove_zone(dn("test"))));
    EXPECT_FALSE(ok(store.remove_zone(dn("test"))));
    EXPECT_TRUE(store.zones().empty());
    EXPECT_EQ(store.list().size(), 1u);
}

TEST(RecordStore, ConfigZonesCannotBeRemoved) {
    std::vector config_zones{dn("test")};
    auto store = ok(RecordStore::open(":memory:", config_zones));
    auto result = store.remove_zone(dn("test"));
    ASSERT_FALSE(result);
    EXPECT_EQ(result.error().kind, StoreError::Kind::conflict);
    EXPECT_EQ(store.zones().find(dn("test")), ZoneSource::config);
}

TEST(RecordStore, ApiZonesSurviveReopenAndConfigWinsOverlaps) {
    TempDb db;
    {
        auto store = ok(RecordStore::open(db.path()));
        ok(store.add_zone(dn("test")));
        ok(store.add_zone(dn("lab")));
    }
    std::vector config_zones{dn("test")};
    auto store = ok(RecordStore::open(db.path(), config_zones));
    std::vector<Zone> expected{{dn("lab"), ZoneSource::api}, {dn("test"), ZoneSource::config}};
    EXPECT_EQ(store.zones().list(), expected);

    // Without the config zone the stored API zone is back.
    auto reopened = ok(RecordStore::open(db.path()));
    EXPECT_EQ(reopened.zones().find(dn("test")), ZoneSource::api);
}

TEST(RecordStore, FailedZoneCommitLeavesZonesUntouched) {
    TempDb db;
    auto store = ok(RecordStore::open(db.path()));
    ok(store.add_zone(dn("lab")));
    db.exec("CREATE TRIGGER fail_insert BEFORE INSERT ON zones BEGIN SELECT RAISE(ABORT, 'injected'); END");
    db.exec("CREATE TRIGGER fail_delete BEFORE DELETE ON zones BEGIN SELECT RAISE(ABORT, 'injected'); END");

    auto added = store.add_zone(dn("test"));
    ASSERT_FALSE(added);
    EXPECT_EQ(added.error().kind, StoreError::Kind::storage);
    EXPECT_FALSE(store.zones().find(dn("test")));

    auto removed = store.remove_zone(dn("lab"));
    ASSERT_FALSE(removed);
    EXPECT_EQ(removed.error().kind, StoreError::Kind::storage);
    EXPECT_EQ(store.zones().find(dn("lab")), ZoneSource::api);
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

// Shadowed cached answers (v3 spec §3.3, §3.6).
namespace {

constexpr std::uint16_t type_a = 1;
constexpr std::uint16_t type_aaaa = 28;

// A store with a cache holding A and AAAA answers at each of `names`.
struct CachedStore {
    RecordStore store = memory();
    Cache cache{100, 300};

    explicit CachedStore(std::initializer_list<std::string_view> names) {
        store.set_cache(&cache);
        for (std::string_view text : names) {
            const WireName name = WireName::from(dn(text));
            for (std::uint16_t type : {type_a, type_aaaa}) {
                UpstreamReply reply;
                reply.answers.push_back(ResourceRecord{name, 60, OpaqueData{type, class_in, {1}}});
                EXPECT_TRUE(cache.store(Question{name, type}, reply)) << text;
            }
        }
    }

    // The cached names, each once, in order.
    std::vector<std::string> names() {
        std::vector<std::string> result;
        for (const CachedAnswer& answer : cache.list()) {
            if (result.empty() || result.back() != answer.key.name) {
                result.push_back(answer.key.name);
            }
        }
        return result;
    }
};

using Names = std::vector<std::string>;

} // namespace

TEST(RecordStoreCache, AddDropsTheNameForEveryType) {
    CachedStore s({"a.test", "b.test", "x.a.test"});
    const std::uint64_t before = s.cache.generation();
    ok(s.store.add(std::vector{make("a.test", txt("hello"))}));
    // The TXT record shadows the cached A and AAAA answers at its name.
    EXPECT_EQ(s.names(), (Names{"b.test", "x.a.test"}));
    EXPECT_EQ(s.cache.generation(), before + 1);
}

TEST(RecordStoreCache, ReplaceAndUpdateDropTheName) {
    CachedStore s({"a.test", "b.test", "c.test"});
    const Record added = ok(s.store.add(std::vector{make("c.test", a("192.0.2.9"))}))[0];
    EXPECT_EQ(s.names(), (Names{"a.test", "b.test"}));

    ok(s.store.replace(dn("a.test"), RecordType::A, std::vector{make("a.test", a("192.0.2.1"))}));
    EXPECT_EQ(s.names(), (Names{"b.test"}));

    // An update at a name that something cached since.
    UpstreamReply reply;
    const WireName c = WireName::from(dn("c.test"));
    reply.answers.push_back(ResourceRecord{c, 60, OpaqueData{type_aaaa, class_in, {1}}});
    ASSERT_TRUE(s.cache.store(Question{c, type_aaaa}, reply));
    const std::uint64_t before = s.cache.generation();
    ok(s.store.update(added.id, make("c.test", a("192.0.2.10"))));
    EXPECT_EQ(s.names(), (Names{"b.test"}));
    EXPECT_EQ(s.cache.generation(), before + 1);
}

TEST(RecordStoreCache, WildcardDropsNamesBelowItsParent) {
    CachedStore s({"lab.test", "a.lab.test", "x.y.lab.test", "other.test"});
    s.store.set_cache(nullptr);
    ok(s.store.add(std::vector{make("lab.test", a("192.0.2.9"))}));
    s.store.set_cache(&s.cache);
    ok(s.store.add(std::vector{make("*.lab.test", a("192.0.2.1"))}));
    // The parent holds records, so it is not shadowed.
    EXPECT_EQ(s.names(), (Names{"lab.test", "other.test"}));
}

TEST(RecordStoreCache, NewEmptyNonTerminalsAreDropped) {
    CachedStore s({"b.c.test", "c.test", "test", "x.c.test"});
    ok(s.store.add(std::vector{make("c.test", a("192.0.2.1"))}));
    // test became an empty non-terminal; c.test holds the record.
    EXPECT_EQ(s.names(), (Names{"b.c.test", "x.c.test"}));

    // Refill the ancestors: b.c.test becomes an empty non-terminal, but
    // c.test has records, so it and test stay.
    for (std::string_view text : {"c.test", "test"}) {
        const WireName name = WireName::from(dn(text));
        UpstreamReply reply;
        reply.answers.push_back(ResourceRecord{name, 60, OpaqueData{type_a, class_in, {1}}});
        ASSERT_TRUE(s.cache.store(Question{name, type_a}, reply));
    }
    ok(s.store.add(std::vector{make("a.b.c.test", a("192.0.2.2"))}));
    EXPECT_EQ(s.names(), (Names{"c.test", "test", "x.c.test"}));
}

TEST(RecordStoreCache, ZoneAddDropsNamesAtOrBelowIt) {
    CachedStore s({"lab", "a.lab", "b.a.lab", "labx", "test"});
    const std::uint64_t before = s.cache.generation();
    ok(s.store.add_zone(dn("lab")));
    EXPECT_EQ(s.names(), (Names{"labx", "test"}));
    EXPECT_EQ(s.cache.generation(), before + 1);
    // Adding an existing zone still advances the generation.
    ok(s.store.add_zone(dn("lab")));
    EXPECT_EQ(s.cache.generation(), before + 2);
}

TEST(RecordStoreCache, DuplicateAddStillAdvancesTheGeneration) {
    CachedStore s({});
    ok(s.store.add(std::vector{make("a.test", a("192.0.2.1"))}));
    const std::uint64_t before = s.cache.generation();
    std::size_t stored = 1;
    ok(s.store.add(std::vector{make("a.test", a("192.0.2.1"))}, &stored));
    EXPECT_EQ(stored, 0u);
    EXPECT_EQ(s.cache.generation(), before + 1);
}

TEST(RecordStoreCache, DeletesAndFailedWritesDropNothing) {
    CachedStore s({"a.test", "b.test", "lab"});
    s.store.set_cache(nullptr);
    const Record added = ok(s.store.add(std::vector{make("a.test", a("192.0.2.1"), "x")}))[0];
    ok(s.store.add_zone(dn("lab")));
    s.store.set_cache(&s.cache);
    const std::uint64_t before = s.cache.generation();

    EXPECT_TRUE(ok(s.store.remove(added.id)));
    RecordFilter filter;
    filter.name = dn("b.test");
    ok(s.store.remove_matching(filter));
    ok(s.store.remove_all());
    EXPECT_TRUE(ok(s.store.remove_zone(dn("lab"))));
    // A CNAME conflict fails before anything changes.
    ok(s.store.add(std::vector{make("c.test", a("192.0.2.3"))}));
    const std::uint64_t after_add = s.cache.generation();
    EXPECT_FALSE(s.store.add(std::vector{make("c.test", cname("a.test"))}));
    EXPECT_FALSE(s.store.add_zone(dn("*.wild")));

    EXPECT_EQ(s.names(), (Names{"a.test", "b.test", "lab"}));
    EXPECT_EQ(after_add, before + 1);
    EXPECT_EQ(s.cache.generation(), after_add);
}
