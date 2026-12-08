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

} // namespace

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
