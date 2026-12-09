#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "microdns/config.hpp"
#include "microdns/startup_log.hpp"
#include "microdns/version.hpp"

using namespace microdns;

TEST(StartupLog, DefaultsReportAddressesAuthAndInMemoryDatabase) {
    Config config;
    auto lines = startup_log_lines(config, 53, 8080);
    std::vector<std::string> expected{
        "microdns " + std::string(version()),
        "dns listening on 0.0.0.0:53 (udp, tcp)",
        "http listening on 0.0.0.0:8080",
        "api auth disabled",
        "database in-memory",
        "query log enabled",
        "query log api enabled (1000 entries)",
        "cache enabled (10000 answers, max ttl 300s)",
        "zones: none",
        "upstreams: none",
    };
    EXPECT_EQ(lines, expected);
}

TEST(StartupLog, ReportsRealPortsBracketedIpv6AndDatabasePath) {
    Config config;
    config.bind_address = "::";
    config.db_path = "/data/microdns.db";
    config.log_queries = false;
    auto lines = startup_log_lines(config, 40000, 40001);
    ASSERT_EQ(lines.size(), 10u);
    EXPECT_EQ(lines[1], "dns listening on [::]:40000 (udp, tcp)");
    EXPECT_EQ(lines[2], "http listening on [::]:40001");
    EXPECT_EQ(lines[4], "database /data/microdns.db");
    EXPECT_EQ(lines[5], "query log disabled");
}

TEST(StartupLog, ReportsQueryLogApiDisabled) {
    Config config;
    config.query_log_size = 0;
    auto lines = startup_log_lines(config, 53, 8080);
    ASSERT_EQ(lines.size(), 10u);
    EXPECT_EQ(lines[6], "query log api disabled");
}

TEST(StartupLog, ReportsAuthEnabledWithoutTheKey) {
    Config config;
    config.api_key = "s3cret-key";
    auto lines = startup_log_lines(config, 53, 8080);
    EXPECT_EQ(lines[3], "api auth enabled");
    for (const auto& line : lines) {
        EXPECT_EQ(line.find("s3cret-key"), std::string::npos) << line;
    }
}

TEST(StartupLog, ReportsSeparateHttpBindAddress) {
    Config config;
    config.bind_address = "::";
    config.http_bind_address = "127.0.0.1";
    auto lines = startup_log_lines(config, 53, 8080);
    EXPECT_EQ(lines[1], "dns listening on [::]:53 (udp, tcp)");
    EXPECT_EQ(lines[2], "http listening on 127.0.0.1:8080");
}

TEST(StartupLog, ListsZonesWithTheirSources) {
    Config config;
    std::vector<Zone> zones{{*DomainName::parse("internal"), ZoneSource::config},
                            {*DomainName::parse("test"), ZoneSource::api}};
    auto lines = startup_log_lines(config, 53, 8080, zones);
    EXPECT_EQ(lines[8], "zones: internal (config), test (api)");
}

TEST(StartupLog, ListsUpstreamsInOrder) {
    Config config;
    config.upstreams = {{"1.1.1.1", 53}, {"2606:4700:4700::1111", 5353}};
    auto lines = startup_log_lines(config, 53, 8080);
    EXPECT_EQ(lines.back(), "upstreams: 1.1.1.1:53, [2606:4700:4700::1111]:5353");
}

TEST(StartupLog, ReportsCacheSizeAndTtlCap) {
    Config config;
    config.cache_size = 50;
    config.cache_max_ttl = 60;
    auto lines = startup_log_lines(config, 53, 8080);
    ASSERT_EQ(lines.size(), 10u);
    EXPECT_EQ(lines[7], "cache enabled (50 answers, max ttl 60s)");

    config.cache_size = 0;
    EXPECT_EQ(startup_log_lines(config, 53, 8080)[7], "cache disabled");
}
