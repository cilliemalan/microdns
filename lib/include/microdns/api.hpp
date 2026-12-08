#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "microdns/record_store.hpp"

namespace microdns {

// An HTTP request as the API layer sees it, independent of the transport.
struct ApiRequest {
    std::string method;  // Uppercase, e.g. "GET".
    std::string path;    // Without the query string, e.g. "/records/1".
    std::string query;   // The raw query string without '?', e.g. "name=a.test".
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;

    // The first header with this name (case-insensitive), if any.
    std::optional<std::string_view> header(std::string_view name) const;
};

// An HTTP response from the API layer. `body` is absent for 204.
struct ApiResponse {
    int status = 200;
    std::vector<std::pair<std::string, std::string>> headers;
    std::optional<nlohmann::json> body;

    // The first header with this name (case-insensitive), if any.
    std::optional<std::string_view> header(std::string_view name) const;

    // The serialised body, or an empty string when there is none.
    std::string body_text() const;
};

// The HTTP API (spec §5) over a RecordStore. Transport adapters turn their
// requests into ApiRequests and write the ApiResponse back.
//
// Thread safety: handle() is as thread-safe as the store.
class Api {
public:
    // Request bodies larger than this get 413.
    static constexpr std::size_t max_body_size = 1024 * 1024;

    // Reports whether the DNS thread is still serving; /healthz answers 503
    // when it returns false.
    using HealthCheck = std::function<bool()>;

    // With no key (or an empty key), every endpoint is open. With no health
    // check, /healthz always reports ok.
    Api(RecordStore& store, std::optional<std::string> api_key, HealthCheck dns_running = {});

    ApiResponse handle(const ApiRequest& request) const;

    // True if the request may proceed: no key is configured, or it carries
    // `Authorization: Bearer <key>`. The key comparison is constant-time.
    bool authorized(const ApiRequest& request) const;

private:
    ApiResponse post_records(const ApiRequest& request) const;
    ApiResponse get_records(const ApiRequest& request) const;
    ApiResponse put_records(const ApiRequest& request) const;
    ApiResponse delete_records(const ApiRequest& request) const;
    ApiResponse get_record(std::string_view id) const;
    ApiResponse delete_record(std::string_view id) const;

    RecordStore* store_;
    std::optional<std::string> api_key_;
    HealthCheck dns_running_;
};

// Compares two strings in time that depends only on their lengths, not on
// where they differ.
bool constant_time_equal(std::string_view a, std::string_view b);

// Splits a query string into decoded (key, value) pairs: '&'-separated,
// '+' as space, percent-escapes decoded. Returns nullopt on a malformed
// percent-escape.
std::optional<std::vector<std::pair<std::string, std::string>>> parse_query_string(
    std::string_view query);

} // namespace microdns
