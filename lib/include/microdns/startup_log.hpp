#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "microdns/config.hpp"

namespace microdns {

// The startup log lines (spec §6): the version, the bound DNS and HTTP
// addresses (each with its own bind address) with the real ports, whether API auth is enabled (never the key),
// the database path or "in-memory", and whether the query log is on.
std::vector<std::string> startup_log_lines(const Config& config, std::uint16_t dns_port,
                                           std::uint16_t http_port);

} // namespace microdns
