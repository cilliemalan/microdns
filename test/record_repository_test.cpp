#include <gtest/gtest.h>

#include <filesystem>
#include <format>

#include <unistd.h>
#include <optional>
#include <string>
#include <vector>

#include <sqlite3.h>

#include "microdns/record_repository.hpp"

using namespace microdns;

namespace {

template <typename T>
T ok(std::expected<T, std::string> result) {
    EXPECT_TRUE(result.has_value()) << result.error();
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
RecordData aaaa(std::string_view address) { return ok(Ipv6Address::parse(address)); }
RecordData txt(std::string_view text) { return ok(TxtData::parse(text)); }
RecordData cname(std::string_view target) {
    return CnameData{ok(DomainName::parse(target, DomainName::Wildcard::forbidden))};
}
RecordData mx(std::uint16_t preference, std::string_view exchange) {
    return MxData{preference, ok(MxExchange::parse(exchange))};
}

RecordData srv(std::uint16_t priority, std::uint16_t weight, std::uint16_t port, std::string_view target) {
    return SrvData{priority, weight, port, ok(SrvTarget::parse(target))};
}
RecordData tlsa(std::uint8_t usage, std::uint8_t selector, std::uint8_t matching_type, std::string_view hex) {
    return TlsaData{usage, selector, matching_type, ok(TlsaAssociation::parse_hex(hex))};
}
RecordData ptr(std::string_view target) {
    return PtrData{ok(DomainName::parse(target, DomainName::Wildcard::forbidden))};
}

RecordRepository memory() { return ok(RecordRepository::open(":memory:")); }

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

    // Runs one statement directly against the file with SQLite.
    void exec(const std::string& sql) const {
        sqlite3* db = nullptr;
        ASSERT_EQ(sqlite3_open(path().c_str(), &db), SQLITE_OK);
        EXPECT_EQ(sqlite3_exec(db, sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK) << sqlite3_errmsg(db);
        sqlite3_close(db);
    }
    std::string query_text(const std::string& sql) const {
        sqlite3* db = nullptr;
        sqlite3_open(path().c_str(), &db);
        sqlite3_stmt* stmt = nullptr;
        sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr);
        std::string result;
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            result = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
        }
        sqlite3_finalize(stmt);
        sqlite3_close(db);
        return result;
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

TEST(RecordDataText, RoundTripsEveryType) {
    const std::vector<std::pair<RecordData, std::string>> cases = {
        {a("192.0.2.1"), "192.0.2.1"},
        {aaaa("2001:DB8:0:0::1"), "2001:db8::1"},
        {cname("Target.Test."), "target.test"},
        {mx(10, "Mail.Test"), "10 mail.test"},
        {mx(0, "."), "0 ."},
        {txt("hello world"), "hello world"},
        {txt(""), ""},
        {srv(10, 60, 8080, "Web.Test."), "10 60 8080 web.test"},
        {srv(0, 0, 0, "."), "0 0 0 ."},
        {srv(65535, 65535, 65535, "t.test"), "65535 65535 65535 t.test"},
        {ptr("Host.Test"), "host.test"},
        {tlsa(3, 1, 1, "ABCDEF"), "3 1 1 abcdef"},
        {tlsa(255, 255, 255, "00"), "255 255 255 00"},
    };
    for (const auto& [data, text] : cases) {
        EXPECT_EQ(record_data_to_text(data), text);
        EXPECT_EQ(ok(record_data_from_text(record_type_of(data), text)), data) << text;
    }
}

TEST(RecordDataText, RejectsInvalidText) {
    EXPECT_FALSE(record_data_from_text(RecordType::A, "nope"));
    EXPECT_FALSE(record_data_from_text(RecordType::MX, "mail.test"));
    EXPECT_FALSE(record_data_from_text(RecordType::MX, "70000 mail.test"));
    EXPECT_FALSE(record_data_from_text(RecordType::MX, "x mail.test"));
    EXPECT_FALSE(record_data_from_text(RecordType::CNAME, "*.test"));
    EXPECT_FALSE(record_data_from_text(RecordType::SRV, "1 2 t.test"));
    EXPECT_FALSE(record_data_from_text(RecordType::SRV, "1 2 70000 t.test"));
    EXPECT_FALSE(record_data_from_text(RecordType::SRV, "1 -2 3 t.test"));
    EXPECT_FALSE(record_data_from_text(RecordType::SRV, "1  2 3 t.test"));
    EXPECT_FALSE(record_data_from_text(RecordType::SRV, "1 2 3 *.t.test"));
    EXPECT_FALSE(record_data_from_text(RecordType::SRV, "1 2 3 "));
    EXPECT_FALSE(record_data_from_text(RecordType::PTR, "*.test"));
    EXPECT_FALSE(record_data_from_text(RecordType::PTR, "."));
    EXPECT_FALSE(record_data_from_text(RecordType::TLSA, "3 1 abcd"));
    EXPECT_FALSE(record_data_from_text(RecordType::TLSA, "3 1 256 abcd"));
    EXPECT_FALSE(record_data_from_text(RecordType::TLSA, "3 1 1 abc"));
    EXPECT_FALSE(record_data_from_text(RecordType::TLSA, "3 1 1 "));
}

TEST(RecordRepository, NewMemoryDatabaseIsEmpty) {
    auto repo = memory();
    EXPECT_TRUE(ok(repo.load_all()).empty());
}

TEST(RecordRepository, InsertReturnsDecimalIdsInOrderAndLoadsBack) {
    auto repo = memory();
    std::vector<Record> batch = {
        make("api.test", a("192.0.2.1"), "alice", 60),
        make("api.test", aaaa("2001:db8::1")),
        make("www.test", cname("api.test"), "bob"),
        make("test", mx(10, "mail.test"), {}, 300),
        make("test", txt("v=spf1 -all")),
        make("_http._tcp.test", srv(10, 60, 8080, "web.test"), {}, 30),
        make("1.2.0.192.in-addr.arpa", ptr("api.test")),
    };
    auto ids = ok(repo.insert(batch));
    ASSERT_EQ(ids.size(), batch.size());
    EXPECT_EQ(ids, (std::vector<std::string>{"1", "2", "3", "4", "5", "6", "7"}));

    auto loaded = ok(repo.load_all());
    ASSERT_EQ(loaded.size(), batch.size());
    for (std::size_t i = 0; i < batch.size(); ++i) {
        EXPECT_EQ(loaded[i].id, ids[i]);
        EXPECT_TRUE(is_duplicate(loaded[i], batch[i])) << i;
        EXPECT_EQ(loaded[i].ttl, batch[i].ttl);
    }
}

TEST(RecordRepository, EmptyBatchInsertsNothing) {
    auto repo = memory();
    EXPECT_TRUE(ok(repo.insert({})).empty());
}

TEST(RecordRepository, UniqueIndexRejectsDuplicatesAndRollsBackTheBatch) {
    auto repo = memory();
    ok(repo.insert(std::vector{make("api.test", a("192.0.2.1"))}));

    // The second record duplicates the first stored one (no owner).
    auto result = repo.insert(std::vector{make("x.test", a("192.0.2.9")), make("api.test", a("192.0.2.1"), {}, 99)});
    EXPECT_FALSE(result);
    EXPECT_EQ(ok(repo.load_all()).size(), 1u);

    // A different owner, or an owner versus none, is not a duplicate.
    ok(repo.insert(std::vector{make("api.test", a("192.0.2.1"), "alice")}));
    EXPECT_FALSE(repo.insert(std::vector{make("api.test", a("192.0.2.1"), "alice")}));
    EXPECT_EQ(ok(repo.load_all()).size(), 2u);
}

TEST(RecordRepository, ReplaceSwapsTheSetWhateverTheOwner) {
    auto repo = memory();
    ok(repo.insert(std::vector{make("api.test", a("192.0.2.1"), "alice"),
                               make("api.test", a("192.0.2.2")),
                               make("api.test", txt("keep")),
                               make("other.test", a("192.0.2.9"))}));

    auto replaced = ok(repo.replace(ok(DomainName::parse("api.test")), RecordType::A,
                                    std::vector{make("api.test", a("192.0.2.3"), "bob", 30),
                                                make("api.test", a("192.0.2.4"))}));
    EXPECT_EQ(replaced.removed, 2u);
    EXPECT_EQ(replaced.ids, (std::vector<std::string>{"5", "6"}));

    auto all = ok(repo.load_all());
    ASSERT_EQ(all.size(), 4u);
    EXPECT_EQ(all[0].data, txt("keep"));
    EXPECT_EQ(all[1].data, a("192.0.2.9"));
    EXPECT_EQ(all[2].id, "5");
    EXPECT_EQ(all[2].data, a("192.0.2.3"));
    EXPECT_EQ(all[2].owner, ok(Owner::parse("bob")));
    EXPECT_EQ(all[2].ttl, 30u);
    EXPECT_EQ(all[3].data, a("192.0.2.4"));
}

TEST(RecordRepository, ReplaceWithNothingDeletesTheSet) {
    auto repo = memory();
    ok(repo.insert(std::vector{make("api.test", a("192.0.2.1")), make("api.test", txt("keep"))}));
    auto replaced = ok(repo.replace(ok(DomainName::parse("api.test")), RecordType::A, {}));
    EXPECT_EQ(replaced.removed, 1u);
    EXPECT_TRUE(replaced.ids.empty());
    auto all = ok(repo.load_all());
    ASSERT_EQ(all.size(), 1u);
    EXPECT_EQ(all[0].data, txt("keep"));
}

TEST(RecordRepository, ReplaceCanReinsertTheRecordsItDeletes) {
    auto repo = memory();
    ok(repo.insert(std::vector{make("api.test", a("192.0.2.1"))}));
    auto replaced = ok(repo.replace(ok(DomainName::parse("api.test")), RecordType::A,
                                    std::vector{make("api.test", a("192.0.2.1"))}));
    EXPECT_EQ(replaced.removed, 1u);
    EXPECT_EQ(replaced.ids, (std::vector<std::string>{"2"}));
}

TEST(RecordRepository, FailedReplaceChangesNothing) {
    auto repo = memory();
    ok(repo.insert(std::vector{make("api.test", a("192.0.2.1"))}));
    // Two identical records break the unique index, so the insert half fails
    // and the delete half must roll back with it.
    auto result = repo.replace(ok(DomainName::parse("api.test")), RecordType::A,
                               std::vector{make("api.test", a("192.0.2.2")), make("api.test", a("192.0.2.2"))});
    EXPECT_FALSE(result);
    auto all = ok(repo.load_all());
    ASSERT_EQ(all.size(), 1u);
    EXPECT_EQ(all[0].data, a("192.0.2.1"));
}

TEST(RecordRepository, RemoveById) {
    auto repo = memory();
    auto ids = ok(repo.insert(std::vector{make("a.test", a("192.0.2.1")), make("b.test", a("192.0.2.2"))}));
    EXPECT_TRUE(ok(repo.remove(ids[0])));
    EXPECT_FALSE(ok(repo.remove(ids[0])));
    EXPECT_FALSE(ok(repo.remove("999")));
    EXPECT_FALSE(ok(repo.remove("abc")));
    EXPECT_FALSE(ok(repo.remove("")));
    EXPECT_FALSE(ok(repo.remove("-2")));
    EXPECT_FALSE(ok(repo.remove("2x")));
    auto left = ok(repo.load_all());
    ASSERT_EQ(left.size(), 1u);
    EXPECT_EQ(left[0].id, ids[1]);
}

TEST(RecordRepository, UpdateOverwritesOneRowAndKeepsItsId) {
    auto repo = memory();
    auto ids = ok(repo.insert(std::vector{make("a.test", a("192.0.2.1"), "alice", 60),
                                          make("a.test", a("192.0.2.2"))}));
    EXPECT_TRUE(ok(repo.update(ids[0], make("a.test", a("192.0.2.9"), {}, 300))));

    auto all = ok(repo.load_all());
    ASSERT_EQ(all.size(), 2u);
    EXPECT_EQ(all[0].id, ids[0]);
    EXPECT_EQ(all[0].data, a("192.0.2.9"));
    EXPECT_EQ(all[0].ttl, 300u);
    EXPECT_FALSE(all[0].owner);
    EXPECT_EQ(all[1].data, a("192.0.2.2"));
}

TEST(RecordRepository, UpdateOfAnUnknownIdChangesNothing) {
    auto repo = memory();
    auto ids = ok(repo.insert(std::vector{make("a.test", a("192.0.2.1"))}));
    for (const char* id : {"999", "abc", "", "-1"}) {
        EXPECT_FALSE(ok(repo.update(id, make("a.test", a("192.0.2.9"))))) << id;
    }
    EXPECT_EQ(ok(repo.load_all())[0].data, a("192.0.2.1"));
}

TEST(RecordRepository, UpdateIntoADuplicateFailsAndChangesNothing) {
    auto repo = memory();
    auto ids = ok(repo.insert(std::vector{make("a.test", a("192.0.2.1")), make("a.test", a("192.0.2.2"))}));
    EXPECT_FALSE(repo.update(ids[1], make("a.test", a("192.0.2.1"))));
    auto all = ok(repo.load_all());
    EXPECT_EQ(all[1].data, a("192.0.2.2"));
    // The failed statement left no transaction open.
    EXPECT_TRUE(ok(repo.update(ids[1], make("a.test", a("192.0.2.3")))));
}

TEST(RecordRepository, RemoveMatchingFilters) {
    auto repo = memory();
    ok(repo.insert(std::vector{
        make("a.test", a("192.0.2.1"), "alice"),
        make("a.test", txt("hi"), "alice"),
        make("b.test", a("192.0.2.2"), "alice"),
        make("a.test", a("192.0.2.3"), "bob"),
        make("a.test", a("192.0.2.4")),
    }));

    RecordFilter by_owner_name_type{.name = ok(DomainName::parse("a.test")), .type = RecordType::A,
                                    .owner = ok(Owner::parse("alice"))};
    EXPECT_EQ(ok(repo.remove_matching(by_owner_name_type)), 1u);

    RecordFilter by_owner{.name = {}, .type = {}, .owner = ok(Owner::parse("alice"))};
    EXPECT_EQ(ok(repo.remove_matching(by_owner)), 2u);
    EXPECT_EQ(ok(repo.remove_matching(by_owner)), 0u);

    RecordFilter by_type{.name = {}, .type = RecordType::A, .owner = {}};
    EXPECT_EQ(ok(repo.remove_matching(by_type)), 2u);
    EXPECT_TRUE(ok(repo.load_all()).empty());
}

TEST(RecordRepository, RemoveAllReturnsCount) {
    auto repo = memory();
    ok(repo.insert(std::vector{make("a.test", a("192.0.2.1")), make("b.test", a("192.0.2.2"))}));
    EXPECT_EQ(ok(repo.remove_all()), 2u);
    EXPECT_EQ(ok(repo.remove_all()), 0u);
}

TEST(RecordRepository, IdsAreNotReusedAfterDeletingTheHighest) {
    auto repo = memory();
    auto first = ok(repo.insert(std::vector{make("a.test", a("192.0.2.1")), make("b.test", a("192.0.2.2"))}));
    EXPECT_TRUE(ok(repo.remove(first[1])));
    auto second = ok(repo.insert(std::vector{make("c.test", a("192.0.2.3"))}));
    EXPECT_NE(second[0], first[0]);
    EXPECT_NE(second[0], first[1]);
}

TEST(RecordRepository, FileDatabaseUsesWalAndSetsUserVersion) {
    TempDb db;
    { auto repo = ok(RecordRepository::open(db.path())); }
    EXPECT_EQ(db.query_text("PRAGMA journal_mode"), "wal");
    EXPECT_EQ(db.query_text("PRAGMA user_version"), "2");
}

TEST(RecordRepository, FileDatabaseKeepsRecordsAndIdsAcrossReopen) {
    TempDb db;
    std::vector<std::string> ids;
    {
        auto repo = ok(RecordRepository::open(db.path()));
        ids = ok(repo.insert(std::vector{make("a.test", a("192.0.2.1"), "alice", 5), make("b.test", txt("x"))}));
    }
    auto repo = ok(RecordRepository::open(db.path()));
    auto loaded = ok(repo.load_all());
    ASSERT_EQ(loaded.size(), 2u);
    EXPECT_EQ(loaded[0].id, ids[0]);
    EXPECT_EQ(loaded[1].id, ids[1]);
    EXPECT_EQ(loaded[0].owner->str(), "alice");
    EXPECT_EQ(loaded[0].ttl, 5u);
}

TEST(RecordRepository, RefusesUnknownSchemaVersion) {
    TempDb db;
    db.exec("PRAGMA user_version = 3");
    auto repo = RecordRepository::open(db.path());
    ASSERT_FALSE(repo);
    EXPECT_NE(repo.error().find("version 3"), std::string::npos) << repo.error();
}

// The exact schema microdns v1 created, with user_version 1.
constexpr const char* v1_schema_sql = R"sql(
CREATE TABLE records (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    owner TEXT NULL,
    name TEXT NOT NULL,
    type TEXT NOT NULL,
    ttl INTEGER NOT NULL,
    data TEXT NOT NULL
);
CREATE UNIQUE INDEX records_unique ON records (ifnull(owner, ''), name, type, data);
PRAGMA user_version = 1;
)sql";

TEST(RecordRepository, UpgradesVersion1DatabaseInPlace) {
    TempDb db;
    db.exec(v1_schema_sql);
    db.exec("INSERT INTO records (owner, name, type, ttl, data) VALUES "
            "('alice', 'a.test', 'A', 5, '192.0.2.1'), (NULL, 'b.test', 'TXT', 0, 'hello')");
    db.exec("DELETE FROM records WHERE name = 'b.test'"); // id 2 must stay retired

    {
        auto repo = ok(RecordRepository::open(db.path()));
        auto loaded = ok(repo.load_all());
        ASSERT_EQ(loaded.size(), 1u);
        EXPECT_EQ(loaded[0].id, "1");
        EXPECT_EQ(loaded[0].name.str(), "a.test");
        EXPECT_EQ(loaded[0].owner->str(), "alice");
        EXPECT_EQ(loaded[0].ttl, 5u);
        EXPECT_TRUE(ok(repo.load_zones()).empty());
        EXPECT_TRUE(ok(repo.add_zone(ok(DomainName::parse("test")))));
        EXPECT_EQ(ok(repo.insert(std::vector{make("c.test", a("192.0.2.3"))})), std::vector<std::string>{"3"});
    }
    EXPECT_EQ(db.query_text("PRAGMA user_version"), "2");

    auto repo = ok(RecordRepository::open(db.path()));
    auto zones = ok(repo.load_zones());
    ASSERT_EQ(zones.size(), 1u);
    EXPECT_EQ(zones[0].str(), "test");
    EXPECT_EQ(ok(repo.load_all()).size(), 2u);
}

TEST(RecordRepository, FailedUpgradeLeavesVersion1Untouched) {
    TempDb db;
    db.exec(v1_schema_sql);
    db.exec("CREATE TABLE zones (x INTEGER)"); // makes the upgrade's CREATE TABLE fail
    EXPECT_FALSE(RecordRepository::open(db.path()));
    EXPECT_EQ(db.query_text("PRAGMA user_version"), "1");
}

TEST(RecordRepository, AddZoneReportsWhetherItWasNew) {
    auto repo = memory();
    auto zone = ok(DomainName::parse("test"));
    EXPECT_TRUE(ok(repo.add_zone(zone)));
    EXPECT_FALSE(ok(repo.add_zone(zone)));
    EXPECT_EQ(ok(repo.load_zones()).size(), 1u);
}

TEST(RecordRepository, LoadZonesIsOrderedByName) {
    auto repo = memory();
    for (const char* name : {"internal", "b.test", "a.test"}) {
        ok(repo.add_zone(ok(DomainName::parse(name))));
    }
    auto zones = ok(repo.load_zones());
    ASSERT_EQ(zones.size(), 3u);
    EXPECT_EQ(zones[0].str(), "a.test");
    EXPECT_EQ(zones[1].str(), "b.test");
    EXPECT_EQ(zones[2].str(), "internal");
}

TEST(RecordRepository, RemoveZoneLeavesRecords) {
    auto repo = memory();
    auto zone = ok(DomainName::parse("test"));
    ok(repo.add_zone(zone));
    ok(repo.insert(std::vector{make("test", a("192.0.2.1")), make("a.test", a("192.0.2.2"))}));
    EXPECT_TRUE(ok(repo.remove_zone(zone)));
    EXPECT_FALSE(ok(repo.remove_zone(zone)));
    EXPECT_TRUE(ok(repo.load_zones()).empty());
    EXPECT_EQ(ok(repo.load_all()).size(), 2u);
}

TEST(RecordRepository, ZonesPersistAcrossReopen) {
    TempDb db;
    { ok(ok(RecordRepository::open(db.path())).add_zone(ok(DomainName::parse("internal")))); }
    auto repo = ok(RecordRepository::open(db.path()));
    auto zones = ok(repo.load_zones());
    ASSERT_EQ(zones.size(), 1u);
    EXPECT_EQ(zones[0].str(), "internal");
}

TEST(RecordRepository, LoadZonesReportsCorruptRows) {
    TempDb db;
    { ok(RecordRepository::open(db.path())); }
    db.exec("INSERT INTO zones (name) VALUES ('bad name!')");
    auto repo = ok(RecordRepository::open(db.path()));
    EXPECT_FALSE(repo.load_zones());
}

TEST(RecordRepository, RefusesUnversionedDatabaseWithTables) {
    TempDb db;
    db.exec("CREATE TABLE other (x INTEGER)");
    EXPECT_FALSE(RecordRepository::open(db.path()));
}

TEST(RecordRepository, ReportsUnopenablePath) {
    auto repo = RecordRepository::open("/nonexistent-dir/microdns.db");
    ASSERT_FALSE(repo);
    EXPECT_NE(repo.error().find("/nonexistent-dir/microdns.db"), std::string::npos);
}

TEST(RecordRepository, LoadReportsCorruptRows) {
    TempDb db;
    { ok(RecordRepository::open(db.path())); }
    db.exec("INSERT INTO records (owner, name, type, ttl, data) VALUES (NULL, 'a.test', 'A', 0, 'bogus')");
    auto repo = ok(RecordRepository::open(db.path()));
    EXPECT_FALSE(repo.load_all());
}

TEST(RecordRepository, MoveTransfersTheConnection) {
    auto repo = memory();
    ok(repo.insert(std::vector{make("a.test", a("192.0.2.1"))}));
    RecordRepository moved = std::move(repo);
    EXPECT_EQ(ok(moved.load_all()).size(), 1u);
}
