#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "microdns/config.hpp"
#include "microdns/zone_set.hpp"

namespace microdns {

// The startup log lines (spec §6): the version, the bound DNS and HTTP
// addresses (each with its own bind address) with the real ports, whether API auth is enabled (never the key),
// the database path or "in-memory", whether the query log is on, the cache
// size and TTL cap (v3 spec §5), and the zones with their sources and the upstreams (v2 spec §8).
std::vector<std::string> startup_log_lines(const Config& config, std::uint16_t dns_port,
                                           std::uint16_t http_port, std::span<const Zone> zones = {});

} // namespace microdns
