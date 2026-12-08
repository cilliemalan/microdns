#include <gtest/gtest.h>

#include <atomic>
#include <string_view>
#include <thread>
#include <vector>

#include "microdns/zone_set.hpp"

using namespace microdns;

namespace {

DomainName dn(std::string_view text) {
    auto name = DomainName::parse(text);
    EXPECT_TRUE(name.has_value()) << name.error();
    return *name;
}

} // namespace

TEST(ZoneSet, StartsEmpty) {
    ZoneSet zones;
    EXPECT_TRUE(zones.empty());
    EXPECT_TRUE(zones.list().empty());
    EXPECT_FALSE(zones.find(dn("test")));
    EXPECT_FALSE(zones.enclosing(dn("a.test")));
}

TEST(ZoneSet, AddReportsWhetherTheZoneIsNew) {
    ZoneSet zones;
    EXPECT_TRUE(zones.add(dn("test"), ZoneSource::api));
    EXPECT_FALSE(zones.add(dn("test"), ZoneSource::api));
    EXPECT_FALSE(zones.empty());
    EXPECT_EQ(zones.find(dn("test")), ZoneSource::api);
}

TEST(ZoneSet, AddNeverChangesAnExistingSource) {
    ZoneSet zones;
    EXPECT_TRUE(zones.add(dn("test"), ZoneSource::config));
    EXPECT_FALSE(zones.add(dn("test"), ZoneSource::api));
    EXPECT_EQ(zones.find(dn("test")), ZoneSource::config);
}

TEST(ZoneSet, RemoveReportsWhetherThereWasAZone) {
    ZoneSet zones;
    zones.add(dn("test"), ZoneSource::config);
    EXPECT_TRUE(zones.remove(dn("test")));
    EXPECT_FALSE(zones.remove(dn("test")));
    EXPECT_FALSE(zones.find(dn("test")));
}

TEST(ZoneSet, ListIsOrderedByName) {
    ZoneSet zones;
    zones.add(dn("test"), ZoneSource::api);
    zones.add(dn("internal"), ZoneSource::config);
    std::vector<Zone> expected{{dn("internal"), ZoneSource::config}, {dn("test"), ZoneSource::api}};
    EXPECT_EQ(zones.list(), expected);
}

TEST(ZoneSet, EnclosingZoneIncludesTheZoneItself) {
    ZoneSet zones;
    zones.add(dn("test"), ZoneSource::api);
    EXPECT_EQ(zones.enclosing(dn("test")), dn("test"));
    EXPECT_EQ(zones.enclosing(dn("a.b.test")), dn("test"));
    EXPECT_EQ(zones.enclosing(dn("*.b.test")), dn("test"));
}

TEST(ZoneSet, NamesOutsideEveryZoneHaveNoEnclosingZone) {
    ZoneSet zones;
    zones.add(dn("test"), ZoneSource::api);
    EXPECT_FALSE(zones.enclosing(dn("example.com")));
    EXPECT_FALSE(zones.enclosing(dn("atest")));
    EXPECT_FALSE(zones.enclosing(dn("test.com")));
}

TEST(ZoneSet, EnclosingZoneIsTheClosestOfNestedZones) {
    ZoneSet zones;
    zones.add(dn("test"), ZoneSource::config);
    zones.add(dn("lab.test"), ZoneSource::api);
    EXPECT_EQ(zones.enclosing(dn("a.lab.test")), dn("lab.test"));
    EXPECT_EQ(zones.enclosing(dn("lab.test")), dn("lab.test"));
    EXPECT_EQ(zones.enclosing(dn("other.test")), dn("test"));
    zones.remove(dn("lab.test"));
    EXPECT_EQ(zones.enclosing(dn("a.lab.test")), dn("test"));
}

TEST(ZoneSet, ReadersSeeConsistentAnswersWhileZonesChange) {
    ZoneSet zones;
    zones.add(dn("test"), ZoneSource::config);
    std::atomic<bool> done{false};
    std::thread reader([&] {
        while (!done) {
            auto zone = zones.enclosing(dn("a.lab.test"));
            ASSERT_TRUE(zone);
            ASSERT_TRUE(*zone == dn("lab.test") || *zone == dn("test"));
        }
    });
    for (int i = 0; i < 1000; ++i) {
        zones.add(dn("lab.test"), ZoneSource::api);
        zones.remove(dn("lab.test"));
    }
    done = true;
    reader.join();
}
