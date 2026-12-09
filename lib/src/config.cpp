#include "microdns/config.hpp"

#include <arpa/inet.h>

#include <charconv>
#include <cstdlib>
#include <format>

namespace microdns {

namespace {

std::expected<std::uint16_t, std::string> parse_port(std::string_view name, const std::string& text) {
    unsigned value = 0;
    const char* first = text.data();
    const char* last = first + text.size();
    auto [ptr, ec] = std::from_chars(first, last, value);
    if (text.empty() || ec != std::errc{} || ptr != last || value > 65535) {
        return std::unexpected(
            std::format("{}: invalid port '{}' (expected an integer from 0 to 65535)", name, text));
    }
    return static_cast<std::uint16_t>(value);
}

// An unsigned integer from `min` to `max`, digits only.
std::expected<std::uint64_t, std::string> parse_bounded(std::string_view name, std::string_view what,
                                                        const std::string& text, std::uint64_t min,
                                                        std::uint64_t max) {
    std::uint64_t value = 0;
    const char* first = text.data();
    const char* last = first + text.size();
    auto [ptr, ec] = std::from_chars(first, last, value);
    if (text.empty() || ec != std::errc{} || ptr != last || value < min || value > max) {
        return std::unexpected(std::format("{}: invalid {} '{}' (expected an integer from {} to {})", name,
                                           what, text, min, max));
    }
    return value;
}

bool is_ip_literal(const std::string& text) {
    in_addr v4{};
    in6_addr v6{};
    return inet_pton(AF_INET, text.c_str(), &v4) == 1 || inet_pton(AF_INET6, text.c_str(), &v6) == 1;
}

std::expected<std::string, std::string> parse_address(std::string_view name, const std::string& text) {
    if (!is_ip_literal(text)) {
        return std::unexpected(
            std::format("{}: invalid address '{}' (expected an IPv4 or IPv6 literal)", name, text));
    }
    return text;
}

std::string_view trim(std::string_view text) {
    constexpr std::string_view space = " \t";
    auto first = text.find_first_not_of(space);
    if (first == std::string_view::npos) {
        return {};
    }
    return text.substr(first, text.find_last_not_of(space) - first + 1);
}

// "test, internal" -> {test, internal}. Whitespace around each zone is
// ignored; an empty value means no zones, but an empty item is an error.
std::expected<std::vector<DomainName>, std::string> parse_zones(std::string_view text) {
    std::vector<DomainName> zones;
    if (trim(text).empty()) {
        return zones;
    }
    std::size_t start = 0;
    while (true) {
        std::size_t comma = text.find(',', start);
        std::string_view item = trim(text.substr(start, comma == std::string_view::npos ? text.npos : comma - start));
        if (item.empty()) {
            return std::unexpected(std::format("MICRODNS_ZONES: empty zone name in '{}'", text));
        }
        if (item == ".") {
            return std::unexpected("MICRODNS_ZONES: the root cannot be a zone");
        }
        auto name = DomainName::parse(item, DomainName::Wildcard::forbidden);
        if (!name) {
            return std::unexpected(std::format("MICRODNS_ZONES: invalid zone '{}': {}", item, name.error()));
        }
        bool repeated = false;
        for (const DomainName& zone : zones) {
            repeated = repeated || zone == *name;
        }
        if (!repeated) {
            zones.push_back(std::move(*name));
        }
        if (comma == std::string_view::npos) {
            return zones;
        }
        start = comma + 1;
    }
}

bool is_ipv4(const std::string& text) {
    in_addr v4{};
    return inet_pton(AF_INET, text.c_str(), &v4) == 1;
}

bool is_ipv6(const std::string& text) {
    in6_addr v6{};
    return inet_pton(AF_INET6, text.c_str(), &v6) == 1;
}

// One MICRODNS_UPSTREAM item: "1.1.1.1", "1.1.1.1:5353", "2606:4700::1111",
// "[2606:4700::1111]" or "[2606:4700::1111]:53". The port must be 1-65535.
std::expected<Upstream, std::string> parse_upstream(std::string_view item) {
    auto invalid = [&](std::string_view why) {
        return std::unexpected(std::format("MICRODNS_UPSTREAM: invalid upstream '{}' ({})", item, why));
    };
    Upstream upstream;
    std::string_view host = item;
    std::optional<std::string_view> port;
    if (item.starts_with('[')) {
        auto close = item.find(']');
        if (close == std::string_view::npos) {
            return invalid("missing ']'");
        }
        host = item.substr(1, close - 1);
        std::string_view rest = item.substr(close + 1);
        if (!rest.empty()) {
            if (!rest.starts_with(':')) {
                return invalid("expected ':port' after ']'");
            }
            port = rest.substr(1);
        }
        if (!is_ipv6(std::string(host))) {
            return invalid("expected an IPv6 literal in brackets");
        }
    } else if (auto colon = item.find(':'); colon != std::string_view::npos && item.find(':', colon + 1) == std::string_view::npos) {
        host = item.substr(0, colon);
        port = item.substr(colon + 1);
        if (!is_ipv4(std::string(host))) {
            return invalid("expected an IPv4 literal before ':port'");
        }
    } else if (!is_ipv4(std::string(host)) && !is_ipv6(std::string(host))) {
        return invalid("expected an IPv4 or IPv6 literal");
    }
    upstream.address = std::string(host);
    if (port) {
        unsigned value = 0;
        auto [ptr, ec] = std::from_chars(port->data(), port->data() + port->size(), value);
        if (port->empty() || ec != std::errc{} || ptr != port->data() + port->size() || value == 0 ||
            value > 65535) {
            return invalid("expected a port from 1 to 65535");
        }
        upstream.port = static_cast<std::uint16_t>(value);
    }
    return upstream;
}

// A comma-separated list of upstreams; whitespace around each is ignored. An
// empty value means none, but an empty item is an error.
std::expected<std::vector<Upstream>, std::string> parse_upstreams(std::string_view text) {
    std::vector<Upstream> upstreams;
    if (trim(text).empty()) {
        return upstreams;
    }
    std::size_t start = 0;
    while (true) {
        std::size_t comma = text.find(',', start);
        std::string_view item = trim(text.substr(start, comma == std::string_view::npos ? text.npos : comma - start));
        if (item.empty()) {
            return std::unexpected(std::format("MICRODNS_UPSTREAM: empty upstream in '{}'", text));
        }
        auto upstream = parse_upstream(item);
        if (!upstream) return std::unexpected(upstream.error());
        upstreams.push_back(std::move(*upstream));
        if (comma == std::string_view::npos) {
            return upstreams;
        }
        start = comma + 1;
    }
}

} // namespace

std::string Upstream::str() const {
    if (address.find(':') != std::string::npos) {
        return std::format("[{}]:{}", address, port);
    }
    return std::format("{}:{}", address, port);
}

std::expected<Config, std::string> Config::from_env(const Getter& get) {
    Config config;

    if (auto value = get("MICRODNS_DNS_PORT")) {
        auto port = parse_port("MICRODNS_DNS_PORT", *value);
        if (!port) return std::unexpected(port.error());
        config.dns_port = *port;
    }
    if (auto value = get("MICRODNS_HTTP_PORT")) {
        auto port = parse_port("MICRODNS_HTTP_PORT", *value);
        if (!port) return std::unexpected(port.error());
        config.http_port = *port;
    }
    if (auto value = get("MICRODNS_BIND")) {
        auto address = parse_address("MICRODNS_BIND", *value);
        if (!address) return std::unexpected(address.error());
        config.bind_address = *address;
    }
    if (auto value = get("MICRODNS_HTTP_BIND")) {
        auto address = parse_address("MICRODNS_HTTP_BIND", *value);
        if (!address) return std::unexpected(address.error());
        config.http_bind_address = *address;
    }
    if (auto value = get("MICRODNS_API_KEY"); value && !value->empty()) {
        config.api_key = *value;
    }
    if (auto value = get("MICRODNS_DB"); value && !value->empty()) {
        config.db_path = *value;
    }
    if (auto value = get("MICRODNS_LOG_QUERIES")) {
        if (*value == "0") {
            config.log_queries = false;
        } else if (*value == "1") {
            config.log_queries = true;
        } else {
            return std::unexpected(
                std::format("MICRODNS_LOG_QUERIES: invalid value '{}' (expected 0 or 1)", *value));
        }
    }
    if (auto value = get("MICRODNS_QUERY_LOG_SIZE")) {
        std::size_t size = 0;
        const char* first = value->data();
        const char* last = first + value->size();
        auto [ptr, ec] = std::from_chars(first, last, size);
        if (value->empty() || ec != std::errc{} || ptr != last || size > max_query_log_size) {
            return std::unexpected(std::format(
                "MICRODNS_QUERY_LOG_SIZE: invalid size '{}' (expected an integer from 0 to {})",
                *value, max_query_log_size));
        }
        config.query_log_size = size;
    }
    if (auto value = get("MICRODNS_CACHE_SIZE")) {
        auto size = parse_bounded("MICRODNS_CACHE_SIZE", "size", *value, 0, max_cache_size);
        if (!size) return std::unexpected(size.error());
        config.cache_size = static_cast<std::size_t>(*size);
    }
    if (auto value = get("MICRODNS_CACHE_MAX_TTL")) {
        auto ttl = parse_bounded("MICRODNS_CACHE_MAX_TTL", "TTL", *value, 1, max_cache_max_ttl);
        if (!ttl) return std::unexpected(ttl.error());
        config.cache_max_ttl = static_cast<std::uint32_t>(*ttl);
    }
    if (auto value = get("MICRODNS_ZONES")) {
        auto zones = parse_zones(*value);
        if (!zones) return std::unexpected(zones.error());
        config.zones = std::move(*zones);
    }
    if (auto value = get("MICRODNS_UPSTREAM")) {
        auto upstreams = parse_upstreams(*value);
        if (!upstreams) return std::unexpected(upstreams.error());
        config.upstreams = std::move(*upstreams);
    }
    return config;
}

std::expected<Config, std::string> Config::from_env() {
    return from_env([](std::string_view name) -> std::optional<std::string> {
        const char* value = std::getenv(std::string(name).c_str());
        if (value == nullptr) return std::nullopt;
        return std::string(value);
    });
}

} // namespace microdns
