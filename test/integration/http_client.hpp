#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace microdns::test {

struct HttpResult {
    int status = 0;
    std::vector<std::pair<std::string, std::string>> headers;  // Names lowercased.
    std::string body;

    std::optional<std::string> header(std::string_view name) const;
};

// A minimal blocking HTTP/1.1 client for tests: sends `raw` as-is to
// 127.0.0.1:`port` and reads one response (sized by Content-Length, or up to
// EOF). Returns nullopt on a socket error or an unparsable response.
std::optional<HttpResult> http_exchange(std::uint16_t port, std::string_view raw);

// Builds and sends one request with `Connection: close`.
std::optional<HttpResult> http_request(
    std::uint16_t port, std::string_view method, std::string_view target,
    std::string_view body = {},
    const std::vector<std::pair<std::string, std::string>>& headers = {});

} // namespace microdns::test
