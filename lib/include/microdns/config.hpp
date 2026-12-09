#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "microdns/domain_name.hpp"

namespace microdns {

// An upstream resolver from MICRODNS_UPSTREAM (v2 spec §6).
struct Upstream {
    std::string address; // An IPv4 or IPv6 literal, without brackets.
    std::uint16_t port = 53;

    // "address:port", with an IPv6 address in brackets.
    std::string str() const;

    bool operator==(const Upstream&) const = default;
};

// Process configuration, read from environment variables (spec §6).
struct Config {
    // MICRODNS_DNS_PORT: DNS port for UDP and TCP; 0 picks an ephemeral port.
    std::uint16_t dns_port = 53;
    // MICRODNS_HTTP_PORT: HTTP API port; 0 picks an ephemeral port.
    std::uint16_t http_port = 8080;
    // MICRODNS_BIND: an IPv4 or IPv6 literal; "::" listens dual-stack.
    std::string bind_address = "0.0.0.0";
    // MICRODNS_HTTP_BIND: the HTTP listen address; unset means bind_address.
    std::optional<std::string> http_bind_address;
    // MICRODNS_API_KEY: enables API auth; empty counts as unset.
    std::optional<std::string> api_key;
    // MICRODNS_DB: SQLite database path; unset (or empty) means in-memory.
    std::optional<std::string> db_path;
    // MICRODNS_LOG_QUERIES: "0" disables the query log, "1" enables it.
    bool log_queries = true;
    // MICRODNS_QUERY_LOG_SIZE: entries kept by the query log API; 0 disables it.
    std::size_t query_log_size = default_query_log_size;
    // MICRODNS_ZONES: comma-separated config zones (v2 spec §4.2), without
    // repeats, in the order given. Unset or empty means none.
    std::vector<DomainName> zones;
    // MICRODNS_UPSTREAM: upstream resolvers in the order they are tried.
    // Unset or empty means none, which disables forwarding.
    std::vector<Upstream> upstreams;
    // MICRODNS_CACHE_SIZE: cached answers kept (v3 spec §5); 0 disables the cache.
    std::size_t cache_size = default_cache_size;
    // MICRODNS_CACHE_MAX_TTL: the longest a cached answer lives, in seconds.
    std::uint32_t cache_max_ttl = default_cache_max_ttl;

    static constexpr std::size_t default_query_log_size = 1000;
    static constexpr std::size_t max_query_log_size = 1'000'000;
    static constexpr std::size_t default_cache_size = 10'000;
    static constexpr std::size_t max_cache_size = 1'000'000;
    static constexpr std::uint32_t default_cache_max_ttl = 300;
    static constexpr std::uint32_t max_cache_max_ttl = 86'400;

    // The address the HTTP API listens on.
    const std::string& http_bind() const { return http_bind_address ? *http_bind_address : bind_address; }

    // Looks up a variable by name; nullopt when it is unset.
    using Getter = std::function<std::optional<std::string>(std::string_view name)>;

    // Parses every variable through `get`, applying defaults for unset ones.
    // On an invalid value returns a message that names the variable.
    static std::expected<Config, std::string> from_env(const Getter& get);

    // Same, reading the process environment.
    static std::expected<Config, std::string> from_env();
};

} // namespace microdns
