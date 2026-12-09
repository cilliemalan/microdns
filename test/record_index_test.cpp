#include <gtest/gtest.h>

#include <atomic>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "microdns/record_index.hpp"

using namespace microdns;

namespace {

template <typename T>
T ok(std::expected<T, std::string> result) {
    EXPECT_TRUE(result.has_value()) << result.error();
    return std::move(*result);
}

DomainName name(std::string_view text) { return ok(DomainName::parse(text)); }

Record make(std::string id, std::string_view n, RecordData data, std::optional<std::string> owner = {},
            std::uint32_t ttl = 0) {
    Record r{.id = std::move(id), .name = name(n), .ttl = ttl, .owner = {}, .data = std::move(data)};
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

std::vector<std::string> ids(const std::vector<Record>& records) {
    std::vector<std::string> result;
    for (const Record& r : records) {
        result.push_back(r.id);
    }
    return result;
}

} // namespace

TEST(RecordFilter, MatchesEveryGivenField) {
    Record r = make("1", "api.test", a("192.0.2.1"), "alice");
    EXPECT_TRUE(RecordFilter{}.matches(r));
    EXPECT_TRUE(RecordFilter{}.empty());
    EXPECT_TRUE((RecordFilter{.name = name("api.test"), .type = {}, .owner = {}}.matches(r)));
    EXPECT_FALSE((RecordFilter{.name = name("x.api.test"), .type = {}, .owner = {}}.matches(r)));
    EXPECT_TRUE((RecordFilter{.name = {}, .type = RecordType::A, .owner = {}}.matches(r)));
    EXPECT_FALSE((RecordFilter{.name = {}, .type = RecordType::AAAA, .owner = {}}.matches(r)));
    EXPECT_TRUE((RecordFilter{.name = {}, .type = {}, .owner = ok(Owner::parse("alice"))}.matches(r)));
    EXPECT_FALSE((RecordFilter{.name = {}, .type = {}, .owner = ok(Owner::parse("bob"))}.matches(r)));
    EXPECT_FALSE((RecordFilter{.name = name("api.test"), .type = RecordType::TXT, .owner = {}}.matches(r)));
}

TEST(RecordFilter, OwnerFilterSkipsRecordsWithoutOwner) {
    Record r = make("1", "api.test", a("192.0.2.1"));
    EXPECT_FALSE((RecordFilter{.name = {}, .type = {}, .owner = ok(Owner::parse("alice"))}.matches(r)));
}

TEST(RecordFilter, WildcardNameMatchesOnlyItself) {
    Record r = make("1", "*.preview.test", a("192.0.2.1"));
    EXPECT_FALSE((RecordFilter{.name = name("x.preview.test"), .type = {}, .owner = {}}.matches(r)));
    EXPECT_TRUE((RecordFilter{.name = name("*.preview.test"), .type = {}, .owner = {}}.matches(r)));
}

TEST(RecordIndex, LooksUpByIdAndByNameAndType) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "api.test", a("192.0.2.1"))));
    ASSERT_TRUE(index.insert(make("2", "api.test", a("192.0.2.2"))));
    ASSERT_TRUE(index.insert(make("3", "api.test", txt("hello"))));

    auto reader = index.read();
    EXPECT_EQ(reader.size(), 3u);
    ASSERT_NE(reader.find("2"), nullptr);
    EXPECT_EQ(reader.find("2")->data, a("192.0.2.2"));
    EXPECT_EQ(reader.find("4"), nullptr);

    auto set = reader.records_at(name("api.test"), RecordType::A);
    ASSERT_EQ(set.size(), 2u);
    EXPECT_EQ(set[0]->id, "1");
    EXPECT_EQ(set[1]->id, "2");
    EXPECT_EQ(reader.records_at(name("api.test"), RecordType::TXT).size(), 1u);
    EXPECT_TRUE(reader.records_at(name("api.test"), RecordType::MX).empty());
    EXPECT_TRUE(reader.records_at(name("other.test"), RecordType::A).empty());

    const RecordIndex::TypeMap* types = reader.records_at(name("api.test"));
    ASSERT_NE(types, nullptr);
    EXPECT_EQ(types->size(), 2u);
    EXPECT_EQ(reader.records_at(name("other.test")), nullptr);
}

TEST(RecordIndex, RejectsEmptyAndDuplicateIds) {
    RecordIndex index;
    EXPECT_FALSE(index.insert(make("", "api.test", a("192.0.2.1"))));
    EXPECT_TRUE(index.insert(make("1", "api.test", a("192.0.2.1"))));
    EXPECT_FALSE(index.insert(make("1", "web.test", a("192.0.2.2"))));
    EXPECT_EQ(index.read().size(), 1u);
}

TEST(RecordIndex, BatchInsertIsAllOrNothing) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "api.test", a("192.0.2.1"))));

    std::vector<Record> clash{make("2", "a.test", a("192.0.2.2")), make("1", "b.test", a("192.0.2.3"))};
    EXPECT_FALSE(index.insert(std::move(clash)));
    std::vector<Record> repeated{make("2", "a.test", a("192.0.2.2")), make("2", "b.test", a("192.0.2.3"))};
    EXPECT_FALSE(index.insert(std::move(repeated)));
    EXPECT_EQ(index.read().size(), 1u);

    std::vector<Record> good{make("2", "a.test", a("192.0.2.2")), make("3", "b.test", a("192.0.2.3"))};
    EXPECT_TRUE(index.insert(std::move(good)));
    EXPECT_EQ(index.read().size(), 3u);
}

TEST(RecordIndex, TracksDescendants) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "a.b.c.test", a("192.0.2.1"))));
    ASSERT_TRUE(index.insert(make("2", "*.preview.test", a("192.0.2.2"))));
    {
        auto reader = index.read();
        EXPECT_TRUE(reader.has_descendants(name("b.c.test")));
        EXPECT_TRUE(reader.has_descendants(name("c.test")));
        EXPECT_TRUE(reader.has_descendants(name("test")));
        EXPECT_TRUE(reader.has_descendants(name("preview.test")));
        EXPECT_FALSE(reader.has_descendants(name("a.b.c.test")));
        EXPECT_FALSE(reader.has_descendants(name("x.c.test")));
        // An empty non-terminal has descendants but no records of its own.
        EXPECT_EQ(reader.records_at(name("b.c.test")), nullptr);
    }

    ASSERT_TRUE(index.remove("1"));
    auto reader = index.read();
    EXPECT_FALSE(reader.has_descendants(name("b.c.test")));
    EXPECT_FALSE(reader.has_descendants(name("c.test")));
    EXPECT_TRUE(reader.has_descendants(name("test")));
}

TEST(RecordIndex, RemoveById) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "api.test", a("192.0.2.1"))));
    ASSERT_TRUE(index.insert(make("2", "api.test", a("192.0.2.2"))));

    auto removed = index.remove("1");
    ASSERT_TRUE(removed);
    EXPECT_EQ(removed->id, "1");
    EXPECT_FALSE(index.remove("1"));

    auto reader = index.read();
    auto set = reader.records_at(name("api.test"), RecordType::A);
    ASSERT_EQ(set.size(), 1u);
    EXPECT_EQ(set[0]->id, "2");
}

TEST(RecordIndex, RemovingLastRecordAtNameDropsTheName) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "api.test", a("192.0.2.1"))));
    ASSERT_TRUE(index.remove("1"));
    auto reader = index.read();
    EXPECT_EQ(reader.records_at(name("api.test")), nullptr);
    EXPECT_FALSE(reader.has_descendants(name("test")));
}

TEST(RecordIndex, ListsByFiltersInIdOrder) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("10", "api.test", a("192.0.2.10"), "alice")));
    ASSERT_TRUE(index.insert(make("9", "api.test", txt("x"), "bob")));
    ASSERT_TRUE(index.insert(make("2", "web.test", a("192.0.2.2"), "alice")));
    ASSERT_TRUE(index.insert(make("100", "api.test", a("192.0.2.100"))));

    auto reader = index.read();
    EXPECT_EQ(ids(reader.list()), (std::vector<std::string>{"2", "9", "10", "100"}));
    EXPECT_EQ(ids(reader.list({.name = name("api.test"), .type = {}, .owner = {}})),
              (std::vector<std::string>{"9", "10", "100"}));
    EXPECT_EQ(ids(reader.list({.name = {}, .type = RecordType::A, .owner = ok(Owner::parse("alice"))})),
              (std::vector<std::string>{"2", "10"}));
    EXPECT_TRUE(reader.list({.name = name("none.test"), .type = {}, .owner = {}}).empty());
}

TEST(RecordIndex, RemoveMatchingAndRemoveAll) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "api.test", a("192.0.2.1"), "alice")));
    ASSERT_TRUE(index.insert(make("2", "api.test", a("192.0.2.2"), "bob")));
    ASSERT_TRUE(index.insert(make("3", "x.web.test", a("192.0.2.3"), "alice")));

    auto removed = index.remove_matching({.name = {}, .type = {}, .owner = ok(Owner::parse("alice"))});
    EXPECT_EQ(ids(removed), (std::vector<std::string>{"1", "3"}));
    {
        auto reader = index.read();
        EXPECT_EQ(ids(reader.list()), (std::vector<std::string>{"2"}));
        EXPECT_FALSE(reader.has_descendants(name("web.test")));
    }
    EXPECT_TRUE(index.remove_matching({.name = name("none.test"), .type = {}, .owner = {}}).empty());

    EXPECT_EQ(index.remove_all(), 1u);
    auto reader = index.read();
    EXPECT_EQ(reader.size(), 0u);
    EXPECT_EQ(reader.records_at(name("api.test")), nullptr);
    EXPECT_FALSE(reader.has_descendants(name("test")));
}

TEST(RecordIndex, FindsDuplicatesIgnoringTtlAndId) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "api.test", a("192.0.2.1"), "alice", 300)));
    ASSERT_TRUE(index.insert(make("2", "api.test", a("192.0.2.1"))));

    auto reader = index.read();
    const Record* dup = reader.find_duplicate(make("", "api.test", a("192.0.2.1"), "alice", 60));
    ASSERT_NE(dup, nullptr);
    EXPECT_EQ(dup->id, "1");
    EXPECT_EQ(dup->ttl, 300u);

    const Record* ownerless = reader.find_duplicate(make("", "api.test", a("192.0.2.1")));
    ASSERT_NE(ownerless, nullptr);
    EXPECT_EQ(ownerless->id, "2");

    EXPECT_EQ(reader.find_duplicate(make("", "api.test", a("192.0.2.1"), "bob")), nullptr);
    EXPECT_EQ(reader.find_duplicate(make("", "api.test", a("192.0.2.9"), "alice")), nullptr);
    EXPECT_EQ(reader.find_duplicate(make("", "web.test", a("192.0.2.1"), "alice")), nullptr);
}

TEST(RecordIndex, CnameConflictsAgainstIndex) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "api.test", a("192.0.2.1"))));
    ASSERT_TRUE(index.insert(make("2", "www.test", cname("api.test"), "alice")));
    auto reader = index.read();

    std::vector<Record> cname_next_to_a{make("", "api.test", cname("web.test"))};
    EXPECT_FALSE(reader.check_cname_conflicts(cname_next_to_a));

    std::vector<Record> a_next_to_cname{make("", "www.test", a("192.0.2.2"))};
    EXPECT_FALSE(reader.check_cname_conflicts(a_next_to_cname));

    std::vector<Record> other_target{make("", "www.test", cname("web.test"))};
    auto conflict = reader.check_cname_conflicts(other_target);
    ASSERT_FALSE(conflict);
    EXPECT_NE(conflict.error().find("www.test"), std::string::npos);

    std::vector<Record> same_target_other_owner{make("", "www.test", cname("api.test"), "bob")};
    EXPECT_TRUE(reader.check_cname_conflicts(same_target_other_owner));

    std::vector<Record> unrelated{make("", "other.test", cname("api.test")),
                                  make("", "api.test", a("192.0.2.2"))};
    EXPECT_TRUE(reader.check_cname_conflicts(unrelated));
}

TEST(RecordIndex, CnameConflictsWithinBatch) {
    RecordIndex index;
    auto reader = index.read();

    std::vector<Record> cname_then_a{make("", "x.test", cname("api.test")), make("", "x.test", a("192.0.2.1"))};
    EXPECT_FALSE(reader.check_cname_conflicts(cname_then_a));

    std::vector<Record> a_then_cname{make("", "x.test", a("192.0.2.1")), make("", "x.test", cname("api.test"))};
    EXPECT_FALSE(reader.check_cname_conflicts(a_then_cname));

    std::vector<Record> two_targets{make("", "x.test", cname("a.test")), make("", "x.test", cname("b.test"))};
    EXPECT_FALSE(reader.check_cname_conflicts(two_targets));

    std::vector<Record> same_target{make("", "x.test", cname("a.test"), "alice"),
                                    make("", "x.test", cname("a.test"), "bob")};
    EXPECT_TRUE(reader.check_cname_conflicts(same_target));

    // Wildcard names are their own names.
    std::vector<Record> wildcard{make("", "*.x.test", cname("a.test")), make("", "x.test", a("192.0.2.1"))};
    EXPECT_TRUE(reader.check_cname_conflicts(wildcard));
}

TEST(RecordIndex, ReplaceSwapsOneRecordSet) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "api.test", a("192.0.2.1"), "alice")));
    ASSERT_TRUE(index.insert(make("2", "api.test", a("192.0.2.2"))));
    ASSERT_TRUE(index.insert(make("3", "api.test", txt("keep"))));
    ASSERT_TRUE(index.insert(make("4", "x.api.test", a("192.0.2.9"))));

    std::vector<Record> next{make("5", "api.test", a("192.0.2.5"), "bob")};
    ASSERT_TRUE(index.replace(name("api.test"), RecordType::A, std::move(next)));

    auto reader = index.read();
    EXPECT_EQ(ids(reader.list()), (std::vector<std::string>{"3", "4", "5"}));
    auto set = reader.records_at(name("api.test"), RecordType::A);
    ASSERT_EQ(set.size(), 1u);
    EXPECT_EQ(set[0]->data, a("192.0.2.5"));
    EXPECT_TRUE(reader.has_descendants(name("api.test")));
}

TEST(RecordIndex, ReplaceWithNothingDropsTheSetAndItsAncestorCounts) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "x.api.test", a("192.0.2.1"))));
    ASSERT_TRUE(index.replace(name("x.api.test"), RecordType::A, {}));
    auto reader = index.read();
    EXPECT_EQ(reader.size(), 0u);
    EXPECT_EQ(reader.records_at(name("x.api.test")), nullptr);
    EXPECT_FALSE(reader.has_descendants(name("api.test")));
}

TEST(RecordIndex, ReplaceOfAnEmptySetInserts) {
    RecordIndex index;
    std::vector<Record> next{make("1", "api.test", a("192.0.2.1"))};
    ASSERT_TRUE(index.replace(name("api.test"), RecordType::A, std::move(next)));
    EXPECT_EQ(index.read().records_at(name("api.test"), RecordType::A).size(), 1u);
}

TEST(RecordIndex, ReplaceRejectsBadRecordsAndChangesNothing) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "api.test", a("192.0.2.1"))));
    ASSERT_TRUE(index.insert(make("2", "web.test", a("192.0.2.2"))));

    auto rejected = [&](std::vector<Record> next) {
        return !index.replace(name("api.test"), RecordType::A, std::move(next));
    };
    EXPECT_TRUE(rejected({make("3", "web.test", a("192.0.2.3"))}));                  // other name
    EXPECT_TRUE(rejected({make("3", "api.test", txt("t"))}));                         // other type
    EXPECT_TRUE(rejected({make("", "api.test", a("192.0.2.3"))}));                    // empty id
    EXPECT_TRUE(rejected({make("3", "api.test", a("192.0.2.3")),
                          make("3", "api.test", a("192.0.2.4"))}));                   // repeated id
    EXPECT_TRUE(rejected({make("2", "api.test", a("192.0.2.3"))}));                   // id outside the set
    auto reader = index.read();
    EXPECT_EQ(ids(reader.list()), (std::vector<std::string>{"1", "2"}));
}

TEST(RecordIndex, CnameConflictsForAReplacementIgnoreTheReplacedSet) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "alias.test", cname("a.test"))));
    ASSERT_TRUE(index.insert(make("2", "host.test", a("192.0.2.1"))));
    ASSERT_TRUE(index.insert(make("3", "host.test", txt("t"))));

    auto reader = index.read();
    // The old CNAME is being replaced, so a CNAME to another target is fine.
    std::vector<Record> other_target{make("", "alias.test", cname("b.test"))};
    EXPECT_TRUE(reader.check_cname_conflicts(name("alias.test"), RecordType::CNAME, other_target));
    // But two different targets in the new set conflict.
    std::vector<Record> two_targets{make("", "alias.test", cname("b.test")),
                                    make("", "alias.test", cname("c.test"))};
    EXPECT_FALSE(reader.check_cname_conflicts(name("alias.test"), RecordType::CNAME, two_targets));
    // Replacing the A set with a CNAME still conflicts with the TXT there.
    std::vector<Record> over_txt{make("", "host.test", cname("a.test"))};
    EXPECT_FALSE(reader.check_cname_conflicts(name("host.test"), RecordType::CNAME, over_txt));
    // A records cannot go where the CNAME stays.
    std::vector<Record> under_cname{make("", "alias.test", a("192.0.2.1"))};
    EXPECT_FALSE(reader.check_cname_conflicts(name("alias.test"), RecordType::A, under_cname));
}

TEST(RecordIndex, ReadersNeverSeeAReplacedSetMissing) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "api.test", a("192.0.2.1"))));
    std::atomic<bool> done{false};
    std::atomic<int> empty_reads{0};
    std::thread reader_thread([&] {
        while (!done) {
            if (index.read().records_at(name("api.test"), RecordType::A).empty()) {
                ++empty_reads;
            }
        }
    });
    for (int i = 2; i < 2000; ++i) {
        std::vector<Record> next{make(std::to_string(i), "api.test", a("192.0.2.1"))};
        ASSERT_TRUE(index.replace(name("api.test"), RecordType::A, std::move(next)));
    }
    done = true;
    reader_thread.join();
    EXPECT_EQ(empty_reads, 0);
}

TEST(RecordIndex, UpdateSwapsOneRecordInPlace) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "api.test", a("192.0.2.1"), "alice", 60)));
    ASSERT_TRUE(index.insert(make("2", "api.test", a("192.0.2.2"))));

    ASSERT_TRUE(index.update(make("1", "api.test", a("192.0.2.9"), {}, 300)));

    auto reader = index.read();
    auto set = reader.records_at(name("api.test"), RecordType::A);
    ASSERT_EQ(set.size(), 2u);
    EXPECT_EQ(set[0]->id, "1");
    EXPECT_EQ(set[0]->data, a("192.0.2.9"));
    EXPECT_EQ(set[0]->ttl, 300u);
    EXPECT_FALSE(set[0]->owner);
    EXPECT_EQ(reader.find("1"), set[0]);
}

TEST(RecordIndex, UpdateRejectsUnknownIdsAndOtherNamesOrTypes) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "api.test", a("192.0.2.1"))));
    EXPECT_FALSE(index.update(make("2", "api.test", a("192.0.2.9"))));
    EXPECT_FALSE(index.update(make("1", "web.test", a("192.0.2.9"))));
    EXPECT_FALSE(index.update(make("1", "api.test", txt("t"))));
    EXPECT_EQ(index.read().find("1")->data, a("192.0.2.1"));
}

TEST(RecordIndex, ReadersNeverSeeAnUpdatedRecordMissing) {
    RecordIndex index;
    ASSERT_TRUE(index.insert(make("1", "api.test", a("192.0.2.1"))));
    std::atomic<bool> done{false};
    std::atomic<int> bad_reads{0};
    std::thread reader_thread([&] {
        while (!done) {
            if (index.read().records_at(name("api.test"), RecordType::A).size() != 1) {
                ++bad_reads;
            }
        }
    });
    for (int i = 0; i < 2000; ++i) {
        ASSERT_TRUE(index.update(make("1", "api.test", a(i % 2 ? "192.0.2.1" : "192.0.2.2"))));
    }
    done = true;
    reader_thread.join();
    EXPECT_EQ(bad_reads, 0);
}

TEST(RecordIndex, ReadersRunAlongsideWriters) {
    RecordIndex index;
    std::thread writer([&] {
        for (int i = 1; i <= 200; ++i) {
            index.insert(make(std::to_string(i), "api.test", a("192.0.2.1")));
            if (i % 2 == 0) {
                index.remove(std::to_string(i - 1));
            }
        }
    });
    for (int i = 0; i < 200; ++i) {
        auto reader = index.read();
        for (const Record* r : reader.records_at(name("api.test"), RecordType::A)) {
            EXPECT_EQ(r->name.str(), "api.test");
        }
    }
    writer.join();
    EXPECT_EQ(index.read().size(), 100u);
}
