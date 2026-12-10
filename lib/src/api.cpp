#include "microdns/api.hpp"

#include <algorithm>
#include <charconv>
#include <format>

#include "microdns/cache_json.hpp"
#include "microdns/fault_json.hpp"
#include "microdns/query_log.hpp"
#include "microdns/record_json.hpp"
#include "microdns/record_type.hpp"

namespace microdns {

namespace {

using nlohmann::json;

char ascii_lower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }

bool iequals(std::string_view a, std::string_view b) {
    return a.size() == b.size() &&
           std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) { return ascii_lower(x) == ascii_lower(y); });
}

std::optional<std::string_view> find_header(const std::vector<std::pair<std::string, std::string>>& headers,
                                            std::string_view name) {
    for (const auto& [key, value] : headers) {
        if (iequals(key, name)) {
            return value;
        }
    }
    return std::nullopt;
}

ApiResponse json_response(int status, json body) {
    return ApiResponse{.status = status,
                       .headers = {{"Content-Type", "application/json"}},
                       .body = std::move(body)};
}

ApiResponse error(int status, std::string_view message) {
    return json_response(status, json{{"error", message}});
}

ApiResponse store_error(const StoreError& e) {
    switch (e.kind) {
    case StoreError::Kind::invalid:
        return error(400, e.message);
    case StoreError::Kind::conflict:
        return error(409, e.message);
    case StoreError::Kind::not_found:
        return error(404, e.message);
    case StoreError::Kind::storage:
        break;
    }
    return error(500, e.message);
}

int hex_value(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    c = ascii_lower(c);
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    return -1;
}

std::optional<std::string> percent_decode(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        if (c == '+') {
            out.push_back(' ');
        } else if (c == '%') {
            if (text.size() - i < 3) {
                return std::nullopt;
            }
            int hi = hex_value(text[i + 1]);
            int lo = hex_value(text[i + 2]);
            if (hi < 0 || lo < 0) {
                return std::nullopt;
            }
            out.push_back(static_cast<char>(hi * 16 + lo));
            i += 2;
        } else {
            out.push_back(c);
        }
    }
    return out;
}

// Query parameters for /records, validated.
struct RecordsQuery {
    RecordFilter filter;
    bool all = false;
};

std::expected<RecordsQuery, std::string> parse_records_query(std::string_view query, bool allow_all) {
    auto params = parse_query_string(query);
    if (!params) {
        return std::unexpected(std::string("malformed query string"));
    }
    RecordsQuery result;
    bool seen_all = false;
    for (const auto& [key, value] : *params) {
        auto duplicate = [&] { return std::unexpected(std::format("query parameter '{}' given more than once", key)); };
        if (key == "name") {
            if (result.filter.name) {
                return duplicate();
            }
            auto name = DomainName::parse(value);
            if (!name) {
                return std::unexpected(std::format("invalid name filter: {}", name.error()));
            }
            result.filter.name = std::move(*name);
        } else if (key == "type") {
            if (result.filter.type) {
                return duplicate();
            }
            auto type = parse_record_type(value);
            if (!type) {
                return std::unexpected(std::format("invalid type filter: {}", type.error()));
            }
            result.filter.type = *type;
        } else if (key == "owner") {
            if (result.filter.owner) {
                return duplicate();
            }
            auto owner = Owner::parse(value);
            if (!owner) {
                return std::unexpected(std::format("invalid owner filter: {}", owner.error()));
            }
            result.filter.owner = std::move(*owner);
        } else if (key == "all" && allow_all) {
            if (seen_all) {
                return duplicate();
            }
            seen_all = true;
            if (value != "true") {
                return std::unexpected(std::string("query parameter 'all' must be 'true'"));
            }
            result.all = true;
        } else {
            return std::unexpected(std::format("unknown query parameter '{}'", key));
        }
    }
    return result;
}

std::expected<QueryLogFilter, std::string> parse_queries_query(std::string_view query) {
    auto params = parse_query_string(query);
    if (!params) {
        return std::unexpected(std::string("malformed query string"));
    }
    QueryLogFilter filter;
    for (const auto& [key, value] : *params) {
        auto duplicate = [&] { return std::unexpected(std::format("query parameter '{}' given more than once", key)); };
        if (key == "name") {
            if (filter.name) {
                return duplicate();
            }
            filter.name = normalise_query_name(value);
            if (!filter.name) {
                return std::unexpected(std::string("invalid name filter: empty name"));
            }
        } else if (key == "type") {
            if (filter.type) {
                return duplicate();
            }
            filter.type = qtype_from_name(value);
            if (!filter.type) {
                return std::unexpected(std::format("invalid type filter: unknown type '{}'", value));
            }
        } else if (key == "after") {
            if (filter.after) {
                return duplicate();
            }
            std::uint64_t after = 0;
            const char* first = value.data();
            const char* last = first + value.size();
            auto [ptr, ec] = std::from_chars(first, last, after);
            if (value.empty() || ec != std::errc{} || ptr != last) {
                return std::unexpected(
                    std::format("invalid after filter '{}': expected a sequence number", value));
            }
            filter.after = after;
        } else {
            return std::unexpected(std::format("unknown query parameter '{}'", key));
        }
    }
    return filter;
}

// Query parameters for /cache (v3 spec §3.4): `name` normalised as the
// query log does, `type` as any type name the query log uses.
std::expected<CacheFilter, std::string> parse_cache_query(std::string_view query) {
    auto params = parse_query_string(query);
    if (!params) {
        return std::unexpected(std::string("malformed query string"));
    }
    CacheFilter filter;
    for (const auto& [key, value] : *params) {
        auto duplicate = [&] { return std::unexpected(std::format("query parameter '{}' given more than once", key)); };
        if (key == "name") {
            if (filter.name) {
                return duplicate();
            }
            filter.name = normalise_query_name(value);
            if (!filter.name) {
                return std::unexpected(std::string("invalid name filter: empty name"));
            }
        } else if (key == "type") {
            if (filter.type) {
                return duplicate();
            }
            filter.type = qtype_from_name(value);
            if (!filter.type) {
                return std::unexpected(std::format("invalid type filter: unknown type '{}'", value));
            }
        } else {
            return std::unexpected(std::format("unknown query parameter '{}'", key));
        }
    }
    return filter;
}

} // namespace

json query_log_entry_to_json(const QueryLogEntry& entry) {
    json result{
        {"seq", entry.seq},
        {"time", format_utc_millis(entry.time)},
        {"client", entry.client},
        {"proto", entry.transport == Transport::udp ? "udp" : "tcp"},
    };
    if (entry.name) {
        result["name"] = *entry.name;
    }
    if (entry.type) {
        result["type"] = qtype_name(*entry.type);
    }
    result["rcode"] = entry.dropped ? json(nullptr) : json(rcode_name(entry.rcode));
    result["answers"] = entry.answers;
    result["source"] = source_name(entry.source);
    return result;
}

json zone_to_json(const Zone& zone) {
    return json{{"name", zone.name.str()}, {"source", to_string(zone.source)}};
}

std::optional<std::string_view> ApiRequest::header(std::string_view name) const {
    return find_header(headers, name);
}

std::optional<std::string_view> ApiResponse::header(std::string_view name) const {
    return find_header(headers, name);
}

std::string ApiResponse::body_text() const {
    if (raw_body) {
        return std::string(*raw_body);
    }
    return body ? body->dump() : std::string();
}

bool constant_time_equal(std::string_view a, std::string_view b) {
    const std::size_t n = std::max(a.size(), b.size());
    volatile unsigned char diff = a.size() == b.size() ? 0 : 1;
    for (std::size_t i = 0; i < n; ++i) {
        const auto x = static_cast<unsigned char>(i < a.size() ? a[i] : 0);
        const auto y = static_cast<unsigned char>(i < b.size() ? b[i] : 0);
        diff = static_cast<unsigned char>(diff | (x ^ y));
    }
    return diff == 0;
}

std::optional<std::vector<std::pair<std::string, std::string>>> parse_query_string(std::string_view query) {
    std::vector<std::pair<std::string, std::string>> params;
    while (!query.empty()) {
        auto amp = query.find('&');
        std::string_view part = query.substr(0, amp);
        query = amp == std::string_view::npos ? std::string_view() : query.substr(amp + 1);
        if (part.empty()) {
            continue;
        }
        auto eq = part.find('=');
        auto key = percent_decode(part.substr(0, eq));
        auto value = percent_decode(eq == std::string_view::npos ? std::string_view() : part.substr(eq + 1));
        if (!key || !value) {
            return std::nullopt;
        }
        params.emplace_back(std::move(*key), std::move(*value));
    }
    return params;
}

Api::Api(RecordStore& store, Options options)
    : store_(&store), dns_running_(std::move(options.dns_running)), query_log_(options.query_log),
      client_(options.client), cache_(options.cache), faults_(options.faults), started_(options.started),
      upstreams_(std::move(options.upstreams)) {
    if (options.api_key && !options.api_key->empty()) {
        api_key_ = std::move(options.api_key);
    }
}

Api::Api(RecordStore& store, std::optional<std::string> api_key, HealthCheck dns_running,
         QueryLogBuffer* query_log, StaticFiles client)
    : Api(store, [&] {
          Options options;
          options.api_key = std::move(api_key);
          options.dns_running = std::move(dns_running);
          options.query_log = query_log;
          options.client = client;
          return options;
      }()) {}

bool Api::authorized(const ApiRequest& request) const {
    if (!api_key_) {
        return true;
    }
    auto value = request.header("authorization");
    if (!value) {
        return false;
    }
    constexpr std::string_view scheme = "bearer";
    std::string_view text = *value;
    if (text.size() <= scheme.size() || !iequals(text.substr(0, scheme.size()), scheme) ||
        text[scheme.size()] != ' ') {
        return false;
    }
    std::string_view token = text.substr(scheme.size());
    auto start = token.find_first_not_of(' ');
    if (start == std::string_view::npos) {
        return false;
    }
    token = token.substr(start);
    token = token.substr(0, token.find_last_not_of(' ') + 1);
    return constant_time_equal(token, *api_key_);
}

ApiResponse Api::handle(const ApiRequest& request) const {
    const std::string_view path = request.path;
    const std::string_view method = request.method;

    if (const StaticFile* file = client_.find(path)) {
        return static_file(*file, method);
    }

    if (path == "/healthz") {
        return healthz(method);
    }

    if (!authorized(request)) {
        auto response = error(401, "missing or invalid API key");
        response.headers.emplace_back("WWW-Authenticate", "Bearer");
        return response;
    }

    if (path == "/queries") {
        if (!query_log_) {
            return error(404, "query log disabled");
        }
        if (method == "GET") {
            return get_queries(request);
        }
        if (method == "DELETE") {
            return json_response(200, json{{"deleted", query_log_->clear()}});
        }
        return error(405, "method not allowed");
    }

    if (path == "/cache") {
        if (!cache_) {
            return error(404, "cache disabled");
        }
        if (method != "GET" && method != "DELETE") {
            return error(405, "method not allowed");
        }
        return cache(request);
    }

    constexpr std::string_view faults_prefix = "/faults/";
    if (path == "/faults" || path.starts_with(faults_prefix)) {
        if (!faults_) {
            return error(404, "not found");
        }
        if (path == "/faults") {
            if (method == "GET") {
                return get_faults(request);
            }
            if (method == "POST") {
                if (request.body.size() > max_body_size) {
                    return error(413, "request body too large");
                }
                return post_fault(request);
            }
            if (method == "DELETE") {
                return delete_faults(request);
            }
            return error(405, "method not allowed");
        }
        const std::string_view id = path.substr(faults_prefix.size());
        if (id.empty() || id.find('/') != std::string_view::npos) {
            return error(404, "not found");
        }
        if (method == "PUT") {
            if (request.body.size() > max_body_size) {
                return error(413, "request body too large");
            }
            return put_fault(id, request);
        }
        if (method != "DELETE") {
            return error(405, "method not allowed");
        }
        return delete_fault(id);
    }

    constexpr std::string_view zones_prefix = "/zones/";
    if (path == "/zones") {
        if (method != "GET") {
            return error(405, "method not allowed");
        }
        return get_zones();
    }
    if (path.starts_with(zones_prefix)) {
        const std::string_view name = path.substr(zones_prefix.size());
        if (name.empty() || name.find('/') != std::string_view::npos) {
            return error(404, "not found");
        }
        if (method == "PUT") {
            return put_zone(name);
        }
        if (method == "DELETE") {
            return delete_zone(name);
        }
        return error(405, "method not allowed");
    }

    constexpr std::string_view records_prefix = "/records/";
    const bool is_collection = path == "/records";
    const bool is_item = path.size() > records_prefix.size() && path.starts_with(records_prefix) &&
                         path.find('/', records_prefix.size()) == std::string_view::npos;
    if (!is_collection && !is_item) {
        return error(404, "not found");
    }

    if (is_collection) {
        if (method != "GET" && method != "POST" && method != "PUT" && method != "DELETE") {
            return error(405, "method not allowed");
        }
    } else if (method != "GET" && method != "PUT" && method != "DELETE") {
        return error(405, "method not allowed");
    }

    if (request.body.size() > max_body_size) {
        return error(413, "request body too large");
    }

    if (is_collection) {
        if (method == "POST") {
            return post_records(request);
        }
        if (method == "GET") {
            return get_records(request);
        }
        if (method == "PUT") {
            return put_records(request);
        }
        return delete_records(request);
    }
    const std::string_view id = path.substr(records_prefix.size());
    if (method == "PUT") {
        return put_record(id, request);
    }
    return method == "GET" ? get_record(id) : delete_record(id);
}

ApiResponse Api::post_records(const ApiRequest& request) const {
    json body = json::parse(request.body, nullptr, false);
    if (body.is_discarded()) {
        return error(400, "request body is not valid JSON");
    }
    if (!body.is_object() && !body.is_array()) {
        return error(400, "request body must be a record object or an array of them");
    }

    std::vector<Record> records;
    if (body.is_object()) {
        auto record = record_from_json(body);
        if (!record) {
            return error(400, record.error());
        }
        records.push_back(std::move(*record));
    } else {
        records.reserve(body.size());
        for (std::size_t i = 0; i < body.size(); ++i) {
            auto record = record_from_json(body[i]);
            if (!record) {
                return error(400, std::format("record {}: {}", i, record.error()));
            }
            records.push_back(std::move(*record));
        }
    }

    std::size_t stored_count = 0;
    auto stored = store_->add(records, &stored_count);
    if (!stored) {
        return store_error(stored.error());
    }
    // 200 when every record was a duplicate and nothing new was stored.
    const int status = stored_count > 0 ? 201 : 200;
    if (body.is_object()) {
        return json_response(status, record_to_json(stored->front()));
    }
    json result = json::array();
    for (const auto& record : *stored) {
        result.push_back(record_to_json(record));
    }
    return json_response(status, std::move(result));
}

ApiResponse Api::put_records(const ApiRequest& request) const {
    auto query = parse_records_query(request.query, false);
    if (!query) {
        return error(400, query.error());
    }
    if (!query->filter.name || !query->filter.type || query->filter.owner) {
        return error(400, "PUT /records takes exactly the query parameters 'name' and 'type'");
    }
    const DomainName& name = *query->filter.name;
    const RecordType type = *query->filter.type;

    json body = json::parse(request.body, nullptr, false);
    if (body.is_discarded()) {
        return error(400, "request body is not valid JSON");
    }
    if (!body.is_array()) {
        return error(400, "request body must be an array of record objects");
    }
    std::vector<Record> records;
    records.reserve(body.size());
    for (std::size_t i = 0; i < body.size(); ++i) {
        auto record = record_from_json(body[i]);
        if (!record) {
            return error(400, std::format("record {}: {}", i, record.error()));
        }
        if (record->name != name || record->type() != type) {
            return error(400, std::format("record {}: name and type must be {} {}", i, name.str(),
                                          to_string(type)));
        }
        records.push_back(std::move(*record));
    }

    auto replaced = store_->replace(name, type, records);
    if (!replaced) {
        return store_error(replaced.error());
    }
    json result = json::array();
    for (const auto& record : *replaced) {
        result.push_back(record_to_json(record));
    }
    return json_response(200, std::move(result));
}

ApiResponse Api::get_records(const ApiRequest& request) const {
    auto query = parse_records_query(request.query, false);
    if (!query) {
        return error(400, query.error());
    }
    json result = json::array();
    for (const auto& record : store_->list(query->filter)) {
        result.push_back(record_to_json(record));
    }
    return json_response(200, std::move(result));
}

ApiResponse Api::delete_records(const ApiRequest& request) const {
    auto query = parse_records_query(request.query, true);
    if (!query) {
        return error(400, query.error());
    }
    std::expected<std::size_t, StoreError> deleted;
    if (query->all) {
        if (!query->filter.empty()) {
            return error(400, "'all' cannot be combined with filters");
        }
        deleted = store_->remove_all();
    } else {
        if (query->filter.empty()) {
            return error(400, "at least one filter (name, type, owner) or all=true is required");
        }
        deleted = store_->remove_matching(query->filter);
    }
    if (!deleted) {
        return store_error(deleted.error());
    }
    return json_response(200, json{{"deleted", *deleted}});
}

ApiResponse Api::get_record(std::string_view id) const {
    auto record = store_->get(id);
    if (!record) {
        return error(404, "record not found");
    }
    return json_response(200, record_to_json(*record));
}

ApiResponse Api::put_record(std::string_view id, const ApiRequest& request) const {
    json body = json::parse(request.body, nullptr, false);
    if (body.is_discarded()) {
        return error(400, "request body is not valid JSON");
    }
    if (!body.is_object()) {
        return error(400, "request body must be a record object");
    }
    auto record = record_from_json(body);
    if (!record) {
        return error(400, record.error());
    }
    auto updated = store_->update(id, *record);
    if (!updated) {
        return store_error(updated.error());
    }
    return json_response(200, record_to_json(*updated));
}

ApiResponse Api::delete_record(std::string_view id) const {
    auto removed = store_->remove(id);
    if (!removed) {
        return store_error(removed.error());
    }
    if (!*removed) {
        return error(404, "record not found");
    }
    return ApiResponse{.status = 204, .headers = {}, .body = std::nullopt};
}

ApiResponse Api::get_queries(const ApiRequest& request) const {
    auto filter = parse_queries_query(request.query);
    if (!filter) {
        return error(400, filter.error());
    }
    json result = json::array();
    for (const auto& entry : query_log_->list(*filter)) {
        result.push_back(query_log_entry_to_json(entry));
    }
    return json_response(200, std::move(result));
}

ApiResponse Api::healthz(std::string_view method) const {
    if (method != "GET") {
        return error(405, "method not allowed");
    }
    const bool running = !dns_running_ || dns_running_();
    return json_response(running ? 200 : 503,
                         json{{"status", running ? "ok" : "dns stopped"},
                              {"started", format_utc_millis(started_)},
                              {"upstreams", upstreams_},
                              {"cache_size", cache_ ? cache_->capacity() : 0},
                              {"query_log_size", query_log_ ? query_log_->capacity() : 0}});
}

ApiResponse Api::cache(const ApiRequest& request) const {
    auto filter = parse_cache_query(request.query);
    if (!filter) {
        return error(400, filter.error());
    }
    if (request.method == "DELETE") {
        return json_response(200, json{{"deleted", cache_->erase(*filter)}});
    }
    json result = json::array();
    for (const auto& answer : cache_->list(*filter)) {
        result.push_back(cached_answer_to_json(answer));
    }
    return json_response(200, std::move(result));
}

namespace {

// Query parameters for /faults (v4 spec §2.3): `owner`, and `all` when
// `allow_all`.
struct FaultsQuery {
    std::optional<Owner> owner;
    bool all = false;
};

std::expected<FaultsQuery, std::string> parse_faults_query(std::string_view query, bool allow_all) {
    auto params = parse_query_string(query);
    if (!params) {
        return std::unexpected(std::string("malformed query string"));
    }
    FaultsQuery result;
    bool seen_all = false;
    for (const auto& [key, value] : *params) {
        auto duplicate = [&] { return std::unexpected(std::format("query parameter '{}' given more than once", key)); };
        if (key == "owner") {
            if (result.owner) {
                return duplicate();
            }
            auto owner = Owner::parse(value);
            if (!owner) {
                return std::unexpected(std::format("invalid owner filter: {}", owner.error()));
            }
            result.owner = std::move(*owner);
        } else if (key == "all" && allow_all) {
            if (seen_all) {
                return duplicate();
            }
            seen_all = true;
            if (value != "true") {
                return std::unexpected(std::string("query parameter 'all' must be 'true'"));
            }
            result.all = true;
        } else {
            return std::unexpected(std::format("unknown query parameter '{}'", key));
        }
    }
    return result;
}

} // namespace

ApiResponse Api::post_fault(const ApiRequest& request) const {
    json body = json::parse(request.body, nullptr, false);
    if (body.is_discarded()) {
        return error(400, "request body is not valid JSON");
    }
    if (!body.is_object()) {
        return error(400, "request body must be a fault object");
    }
    auto fault = fault_from_json(body);
    if (!fault) {
        return error(400, fault.error());
    }
    return json_response(201, fault_to_json(faults_->add(std::move(*fault))));
}

ApiResponse Api::put_fault(std::string_view id, const ApiRequest& request) const {
    json body = json::parse(request.body, nullptr, false);
    if (body.is_discarded()) {
        return error(400, "request body is not valid JSON");
    }
    if (!body.is_object()) {
        return error(400, "request body must be a fault object");
    }
    auto fault = fault_from_json(body);
    if (!fault) {
        return error(400, fault.error());
    }
    auto updated = faults_->update(id, std::move(*fault));
    if (!updated) {
        if (updated.error() == FaultUpdateError::not_found) {
            return error(404, "fault not found");
        }
        return error(409, "another fault has this name and type");
    }
    return json_response(200, fault_to_json(*updated));
}

ApiResponse Api::get_faults(const ApiRequest& request) const {
    auto query = parse_faults_query(request.query, false);
    if (!query) {
        return error(400, query.error());
    }
    json result = json::array();
    for (const auto& fault : faults_->list(query->owner)) {
        result.push_back(fault_to_json(fault));
    }
    return json_response(200, std::move(result));
}

ApiResponse Api::delete_faults(const ApiRequest& request) const {
    auto query = parse_faults_query(request.query, true);
    if (!query) {
        return error(400, query.error());
    }
    if (query->all == query->owner.has_value()) {
        return error(400, "DELETE /faults takes either 'owner' or all=true");
    }
    return json_response(200, json{{"deleted", faults_->remove_matching(query->owner)}});
}

ApiResponse Api::delete_fault(std::string_view id) const {
    if (!faults_->remove(id)) {
        return error(404, "fault not found");
    }
    return ApiResponse{.status = 204, .headers = {}, .body = std::nullopt};
}

namespace {

// A zone name from a /zones/{name} path: percent-decoded, not the root and
// not a wildcard (v2 spec §4.1).
std::expected<DomainName, std::string> parse_zone_name(std::string_view text) {
    auto decoded = percent_decode(text);
    if (!decoded) {
        return std::unexpected(std::string("malformed percent-escape in zone name"));
    }
    if (*decoded == ".") {
        return std::unexpected(std::string("the root cannot be a zone"));
    }
    auto name = DomainName::parse(*decoded, DomainName::Wildcard::forbidden);
    if (!name) {
        return std::unexpected(std::format("invalid zone name: {}", name.error()));
    }
    return name;
}

} // namespace

ApiResponse Api::static_file(const StaticFile& file, std::string_view method) const {
    if (method != "GET" && method != "HEAD") {
        auto response = error(405, "method not allowed");
        response.headers.emplace_back("Allow", "GET, HEAD");
        return response;
    }
    return ApiResponse{
        .status = 200,
        .headers = {{"Content-Type", std::string(file.content_type)},
                    {"Cache-Control", std::string(StaticFiles::cache_control(file.path))}},
        .body = std::nullopt,
        .raw_body = file.body,
        .omit_body = method == "HEAD",
    };
}

ApiResponse Api::get_zones() const {
    json result = json::array();
    for (const auto& zone : store_->zones().list()) {
        result.push_back(zone_to_json(zone));
    }
    return json_response(200, std::move(result));
}

ApiResponse Api::put_zone(std::string_view text) const {
    auto name = parse_zone_name(text);
    if (!name) {
        return error(400, name.error());
    }
    auto added = store_->add_zone(*name);
    if (!added) {
        return store_error(added.error());
    }
    return json_response(added->created ? 201 : 200, zone_to_json(added->zone));
}

ApiResponse Api::delete_zone(std::string_view text) const {
    auto name = parse_zone_name(text);
    if (!name) {
        return error(400, name.error());
    }
    auto removed = store_->remove_zone(*name);
    if (!removed) {
        return store_error(removed.error());
    }
    if (!*removed) {
        return error(404, "zone not found");
    }
    return ApiResponse{.status = 204, .headers = {}, .body = std::nullopt};
}

} // namespace microdns
