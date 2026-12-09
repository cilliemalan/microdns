#include "microdns/startup_log.hpp"

#include <format>
#include <string_view>

#include "microdns/version.hpp"

namespace microdns {

namespace {

// "address:port", with IPv6 addresses in brackets.
std::string format_listen(std::string_view address, std::uint16_t port) {
    if (address.find(':') != std::string_view::npos) {
        return std::format("[{}]:{}", address, port);
    }
    return std::format("{}:{}", address, port);
}

} // namespace

std::vector<std::string> startup_log_lines(const Config& config, std::uint16_t dns_port,
                                           std::uint16_t http_port, std::span<const Zone> zones) {
    std::string zone_list;
    for (const Zone& zone : zones) {
        zone_list += std::format("{}{} ({})", zone_list.empty() ? "" : ", ", zone.name.str(),
                                 to_string(zone.source));
    }
    std::string upstream_list;
    for (const Upstream& upstream : config.upstreams) {
        upstream_list += std::format("{}{}", upstream_list.empty() ? "" : ", ", upstream.str());
    }
    return {
        std::format("microdns {}", version()),
        std::format("dns listening on {} (udp, tcp)", format_listen(config.bind_address, dns_port)),
        std::format("http listening on {}", format_listen(config.http_bind(), http_port)),
        std::format("api auth {}", config.api_key ? "enabled" : "disabled"),
        std::format("database {}", config.db_path ? *config.db_path : "in-memory"),
        std::format("query log {}", config.log_queries ? "enabled" : "disabled"),
        config.query_log_size > 0
            ? std::format("query log api enabled ({} entries)", config.query_log_size)
            : std::string("query log api disabled"),
        config.cache_size > 0 ? std::format("cache enabled ({} answers, max ttl {}s)", config.cache_size,
                                            config.cache_max_ttl)
                              : std::string("cache disabled"),
        std::format("zones: {}", zone_list.empty() ? "none" : zone_list),
        std::format("upstreams: {}", upstream_list.empty() ? "none" : upstream_list),
    };
}

} // namespace microdns
