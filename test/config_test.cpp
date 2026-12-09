#include <gtest/gtest.h>

#include <cstdlib>
#include <map>
#include <string>
#include <vector>

#include "microdns/config.hpp"

using microdns::Config;

namespace {

Config::Getter env(std::map<std::string, std::string, std::less<>> vars) {
    return [vars = std::move(vars)](std::string_view name) -> std::optional<std::string> {
        auto it = vars.find(name);
        if (it == vars.end()) return std::nullopt;
        return it->second;
    };
}

void expect_error(std::map<std::string, std::string, std::less<>> vars, const std::string& variable) {
    auto config = Config::from_env(env(vars));
    ASSERT_FALSE(config.has_value()) << variable;
    EXPECT_NE(config.error().find(variable), std::string::npos) << config.error();
}

} // namespace

TEST(Config, DefaultsWhenNothingIsSet) {
    auto config = Config::from_env(env({}));
    ASSERT_TRUE(config.has_value()) << config.error();
    EXPECT_EQ(config->dns_port, 53);
    EXPECT_EQ(config->http_port, 8080);
    EXPECT_EQ(config->bind_address, "0.0.0.0");
    EXPECT_FALSE(config->http_bind_address.has_value());
    EXPECT_EQ(config->http_bind(), "0.0.0.0");
    EXPECT_FALSE(config->api_key.has_value());
    EXPECT_FALSE(config->db_path.has_value());
    EXPECT_TRUE(config->log_queries);
    EXPECT_EQ(config->query_log_size, 1000u);
}

TEST(Config, ReadsEveryVariable) {
    auto config = Config::from_env(env({
        {"MICRODNS_DNS_PORT", "5353"},
        {"MICRODNS_HTTP_PORT", "9090"},
        {"MICRODNS_BIND", "::"},
        {"MICRODNS_HTTP_BIND", "127.0.0.1"},
        {"MICRODNS_API_KEY", "secret"},
        {"MICRODNS_DB", "/data/microdns.db"},
        {"MICRODNS_LOG_QUERIES", "0"},
        {"MICRODNS_QUERY_LOG_SIZE", "50"},
    }));
    ASSERT_TRUE(config.has_value()) << config.error();
    EXPECT_EQ(config->dns_port, 5353);
    EXPECT_EQ(config->http_port, 9090);
    EXPECT_EQ(config->bind_address, "::");
    EXPECT_EQ(config->http_bind(), "127.0.0.1");
    EXPECT_EQ(config->api_key, "secret");
    EXPECT_EQ(config->db_path, "/data/microdns.db");
    EXPECT_FALSE(config->log_queries);
    EXPECT_EQ(config->query_log_size, 50u);
}

TEST(Config, AcceptsPortBounds) {
    auto low = Config::from_env(env({{"MICRODNS_DNS_PORT", "0"}, {"MICRODNS_HTTP_PORT", "0"}}));
    ASSERT_TRUE(low.has_value()) << low.error();
    EXPECT_EQ(low->dns_port, 0);
    EXPECT_EQ(low->http_port, 0);

    auto high = Config::from_env(env({{"MICRODNS_DNS_PORT", "65535"}, {"MICRODNS_HTTP_PORT", "65535"}}));
    ASSERT_TRUE(high.has_value()) << high.error();
    EXPECT_EQ(high->dns_port, 65535);
    EXPECT_EQ(high->http_port, 65535);
}

TEST(Config, RejectsInvalidPorts) {
    for (const char* bad : {"", "65536", "-1", "abc", "53x", " 53", "53 ", "+53", "99999999999"}) {
        expect_error({{"MICRODNS_DNS_PORT", bad}}, "MICRODNS_DNS_PORT");
        expect_error({{"MICRODNS_HTTP_PORT", bad}}, "MICRODNS_HTTP_PORT");
    }
}

TEST(Config, AcceptsIpLiterals) {
    for (const char* address : {"127.0.0.1", "0.0.0.0", "::", "::1", "fe80::1", "2001:db8::42"}) {
        auto config = Config::from_env(env({{"MICRODNS_BIND", address}}));
        ASSERT_TRUE(config.has_value()) << address;
        EXPECT_EQ(config->bind_address, address);
    }
}

TEST(Config, RejectsNonLiteralAddresses) {
    for (const char* bad : {"", "localhost", "256.0.0.1", "1.2.3", "::g", "[::1]", "127.0.0.1:53"}) {
        expect_error({{"MICRODNS_BIND", bad}}, "MICRODNS_BIND");
    }
}

TEST(Config, HttpBindDefaultsToBind) {
    auto config = Config::from_env(env({{"MICRODNS_BIND", "::1"}}));
    ASSERT_TRUE(config.has_value()) << config.error();
    EXPECT_EQ(config->bind_address, "::1");
    EXPECT_EQ(config->http_bind(), "::1");
}

TEST(Config, HttpBindIsIndependentOfBind) {
    auto config = Config::from_env(env({{"MICRODNS_HTTP_BIND", "::"}}));
    ASSERT_TRUE(config.has_value()) << config.error();
    EXPECT_EQ(config->bind_address, "0.0.0.0");
    EXPECT_EQ(config->http_bind(), "::");
}

TEST(Config, RejectsNonLiteralHttpBind) {
    for (const char* bad : {"", "localhost", "256.0.0.1", "[::1]", "127.0.0.1:8080"}) {
        expect_error({{"MICRODNS_HTTP_BIND", bad}}, "MICRODNS_HTTP_BIND");
    }
}

TEST(Config, EmptyApiKeyCountsAsUnset) {
    auto config = Config::from_env(env({{"MICRODNS_API_KEY", ""}}));
    ASSERT_TRUE(config.has_value()) << config.error();
    EXPECT_FALSE(config->api_key.has_value());
}

TEST(Config, EmptyDatabasePathMeansInMemory) {
    auto config = Config::from_env(env({{"MICRODNS_DB", ""}}));
    ASSERT_TRUE(config.has_value()) << config.error();
    EXPECT_FALSE(config->db_path.has_value());
}

TEST(Config, ParsesLogQueries) {
    auto on = Config::from_env(env({{"MICRODNS_LOG_QUERIES", "1"}}));
    ASSERT_TRUE(on.has_value()) << on.error();
    EXPECT_TRUE(on->log_queries);

    for (const char* bad : {"", "yes", "true", "2", "00"}) {
        expect_error({{"MICRODNS_LOG_QUERIES", bad}}, "MICRODNS_LOG_QUERIES");
    }
}

TEST(Config, ParsesQueryLogSize) {
    auto off = Config::from_env(env({{"MICRODNS_QUERY_LOG_SIZE", "0"}}));
    ASSERT_TRUE(off.has_value()) << off.error();
    EXPECT_EQ(off->query_log_size, 0u);

    auto max = Config::from_env(env({{"MICRODNS_QUERY_LOG_SIZE", "1000000"}}));
    ASSERT_TRUE(max.has_value()) << max.error();
    EXPECT_EQ(max->query_log_size, 1'000'000u);

    for (const char* bad : {"", "-1", "1000001", "10k", " 5", "1.5"}) {
        expect_error({{"MICRODNS_QUERY_LOG_SIZE", bad}}, "MICRODNS_QUERY_LOG_SIZE");
    }
}

TEST(Config, CacheDefaults) {
    auto config = Config::from_env(env({}));
    ASSERT_TRUE(config.has_value()) << config.error();
    EXPECT_EQ(config->cache_size, 10'000u);
    EXPECT_EQ(config->cache_max_ttl, 300u);
}

TEST(Config, CacheSizeAcceptsZeroToOneMillion) {
    auto off = Config::from_env(env({{"MICRODNS_CACHE_SIZE", "0"}}));
    ASSERT_TRUE(off.has_value()) << off.error();
    EXPECT_EQ(off->cache_size, 0u);

    auto max = Config::from_env(env({{"MICRODNS_CACHE_SIZE", "1000000"}}));
    ASSERT_TRUE(max.has_value()) << max.error();
    EXPECT_EQ(max->cache_size, 1'000'000u);

    for (const char* bad : {"", "-1", "1000001", "10k", " 5", "1.5"}) {
        expect_error({{"MICRODNS_CACHE_SIZE", bad}}, "MICRODNS_CACHE_SIZE");
    }
}

TEST(Config, CacheMaxTtlAcceptsOneToOneDay) {
    auto min = Config::from_env(env({{"MICRODNS_CACHE_MAX_TTL", "1"}}));
    ASSERT_TRUE(min.has_value()) << min.error();
    EXPECT_EQ(min->cache_max_ttl, 1u);

    auto max = Config::from_env(env({{"MICRODNS_CACHE_MAX_TTL", "86400"}}));
    ASSERT_TRUE(max.has_value()) << max.error();
    EXPECT_EQ(max->cache_max_ttl, 86'400u);

    for (const char* bad : {"", "0", "-1", "86401", "5m", " 5", "99999999999999999999999"}) {
        expect_error({{"MICRODNS_CACHE_MAX_TTL", bad}}, "MICRODNS_CACHE_MAX_TTL");
    }
}

std::vector<std::string> zone_names(const Config& config) {
    std::vector<std::string> names;
    for (const auto& zone : config.zones) {
        names.push_back(zone.str());
    }
    return names;
}

TEST(Config, ZonesDefaultToNone) {
    EXPECT_TRUE(Config::from_env(env({}))->zones.empty());
    auto empty = Config::from_env(env({{"MICRODNS_ZONES", ""}}));
    ASSERT_TRUE(empty.has_value()) << empty.error();
    EXPECT_TRUE(empty->zones.empty());
}

TEST(Config, ParsesZones) {
    auto config = Config::from_env(env({{"MICRODNS_ZONES", "Test, internal. ,lab.test,test"}}));
    ASSERT_TRUE(config.has_value()) << config.error();
    EXPECT_EQ(zone_names(*config), (std::vector<std::string>{"test", "internal", "lab.test"}));
}

TEST(Config, RejectsInvalidZones) {
    for (const char* bad : {"test,", ",test", "test,,internal", "*.test", ".", "bad zone", "a..b", " , "}) {
        expect_error({{"MICRODNS_ZONES", bad}}, "MICRODNS_ZONES");
    }
}

TEST(Config, UpstreamsDefaultToNone) {
    EXPECT_TRUE(Config::from_env(env({}))->upstreams.empty());
    auto empty = Config::from_env(env({{"MICRODNS_UPSTREAM", " "}}));
    ASSERT_TRUE(empty.has_value()) << empty.error();
    EXPECT_TRUE(empty->upstreams.empty());
}

TEST(Config, ParsesUpstreamsWithOptionalPorts) {
    auto config = Config::from_env(env({{"MICRODNS_UPSTREAM",
                                         "1.1.1.1, 1.1.1.1:5353 ,[2606:4700:4700::1111]:53,::1,[fd00::2]"}}));
    ASSERT_TRUE(config.has_value()) << config.error();
    std::vector<microdns::Upstream> expected{
        {"1.1.1.1", 53}, {"1.1.1.1", 5353}, {"2606:4700:4700::1111", 53}, {"::1", 53}, {"fd00::2", 53}};
    EXPECT_EQ(config->upstreams, expected);
    EXPECT_EQ(config->upstreams[1].str(), "1.1.1.1:5353");
    EXPECT_EQ(config->upstreams[2].str(), "[2606:4700:4700::1111]:53");
}

TEST(Config, RejectsInvalidUpstreams) {
    for (const char* bad : {"1.1.1.1,", ",1.1.1.1", "1.1.1.1,,8.8.8.8", "dns.google", "1.1.1.1:0",
                            "1.1.1.1:65536", "1.1.1.1:", "1.1.1.1:53x", "[::1", "[::1]53", "[1.1.1.1]:53",
                            "[::1]:", "::1:53:x", "256.1.1.1", "1.1.1.1:-1", " , "}) {
        expect_error({{"MICRODNS_UPSTREAM", bad}}, "MICRODNS_UPSTREAM");
    }
}

TEST(Config, ReadsTheProcessEnvironment) {
    ::setenv("MICRODNS_HTTP_PORT", "1234", 1);
    auto config = Config::from_env();
    ::unsetenv("MICRODNS_HTTP_PORT");
    ASSERT_TRUE(config.has_value()) << config.error();
    EXPECT_EQ(config->http_port, 1234);
}
