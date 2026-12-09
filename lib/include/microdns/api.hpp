#pragma once

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "microdns/query_log_buffer.hpp"
#include "microdns/record_store.hpp"
#include "microdns/static_files.hpp"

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
    // A body sent as-is, in place of `body` (static files). It points into the
    // StaticFiles table, which outlives the response.
    std::optional<std::string_view> raw_body = std::nullopt;
    // For HEAD: send the headers and the body's Content-Length, not the body.
    bool omit_body = false;

    // The first header with this name (case-insensitive), if any.
    std::optional<std::string_view> header(std::string_view name) const;

    // The serialised body, or an empty string when there is none.
    std::string body_text() const;
};

// The HTTP API (spec §5, §7; v2 spec §4.3, §7) over a RecordStore, its zones
// and the query log, plus the web client's static files. Transport adapters
// turn their requests into ApiRequests and write the ApiResponse back.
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
    // check, /healthz always reports ok. With no query log, /queries is 404.
    // `query_log` must outlive the Api. The client's files are served without
    // the key, like /healthz: they hold no secrets, and the page asks for the
    // key itself.
    Api(RecordStore& store, std::optional<std::string> api_key, HealthCheck dns_running = {},
        QueryLogBuffer* query_log = nullptr, StaticFiles client = {});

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
    ApiResponse put_record(std::string_view id, const ApiRequest& request) const;
    ApiResponse delete_record(std::string_view id) const;
    ApiResponse get_queries(const ApiRequest& request) const;
    ApiResponse get_zones() const;
    ApiResponse put_zone(std::string_view name) const;
    ApiResponse delete_zone(std::string_view name) const;
    ApiResponse static_file(const StaticFile& file, std::string_view method) const;

    RecordStore* store_;
    std::optional<std::string> api_key_;
    HealthCheck dns_running_;
    QueryLogBuffer* query_log_;
    StaticFiles client_;
};

// The JSON form of a query log entry (spec §7); "name" and "type" are
// omitted when the question could not be parsed.
nlohmann::json query_log_entry_to_json(const QueryLogEntry& entry);

// The JSON form of a zone (v2 spec §4.3): {"name": ..., "source": "api"|"config"}.
nlohmann::json zone_to_json(const Zone& zone);

// Compares two strings in time that depends only on their lengths, not on
// where they differ.
bool constant_time_equal(std::string_view a, std::string_view b);

// Splits a query string into decoded (key, value) pairs: '&'-separated,
// '+' as space, percent-escapes decoded. Returns nullopt on a malformed
// percent-escape.
std::optional<std::vector<std::pair<std::string, std::string>>> parse_query_string(
    std::string_view query);

} // namespace microdns
