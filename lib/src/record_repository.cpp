#include "microdns/record_repository.hpp"

#include <charconv>
#include <cstdint>
#include <format>
#include <optional>
#include <utility>

#include <sqlite3.h>

namespace microdns {

namespace {

std::string db_error(sqlite3* db, std::string_view what) {
    return std::format("{}: {}", what, sqlite3_errmsg(db));
}

// A prepared statement, finalized on destruction.
class Statement {
public:
    Statement(sqlite3* db, std::string_view sql) {
        rc_ = sqlite3_prepare_v2(db, sql.data(), static_cast<int>(sql.size()), &stmt_, nullptr);
    }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    ~Statement() { sqlite3_finalize(stmt_); }

    bool ok() const { return rc_ == SQLITE_OK; }

    void bind(int index, std::string_view text) {
        sqlite3_bind_text(stmt_, index, text.data(), static_cast<int>(text.size()), SQLITE_TRANSIENT);
    }
    void bind(int index, std::int64_t value) { sqlite3_bind_int64(stmt_, index, value); }
    void bind_null(int index) { sqlite3_bind_null(stmt_, index); }

    // SQLITE_ROW, SQLITE_DONE or an error code.
    int step() { return sqlite3_step(stmt_); }
    void reset() {
        sqlite3_reset(stmt_);
        sqlite3_clear_bindings(stmt_);
    }

    std::int64_t column_int(int index) const { return sqlite3_column_int64(stmt_, index); }
    bool column_null(int index) const { return sqlite3_column_type(stmt_, index) == SQLITE_NULL; }
    std::string_view column_text(int index) const {
        const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt_, index));
        return text ? std::string_view(text, static_cast<std::size_t>(sqlite3_column_bytes(stmt_, index)))
                    : std::string_view();
    }

private:
    sqlite3_stmt* stmt_ = nullptr;
    int rc_;
};

std::expected<void, std::string> exec(sqlite3* db, const char* sql) {
    if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
        return std::unexpected(db_error(db, "database error"));
    }
    return {};
}

// Runs a single-value query returning an integer.
std::expected<std::int64_t, std::string> query_int(sqlite3* db, std::string_view sql) {
    Statement stmt(db, sql);
    if (!stmt.ok() || stmt.step() != SQLITE_ROW) {
        return std::unexpected(db_error(db, "database error"));
    }
    return stmt.column_int(0);
}

constexpr const char* create_schema_sql = R"sql(
CREATE TABLE records (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    owner TEXT NULL,
    name TEXT NOT NULL,
    type TEXT NOT NULL,
    ttl INTEGER NOT NULL,
    data TEXT NOT NULL
);
CREATE UNIQUE INDEX records_unique ON records (ifnull(owner, ''), name, type, data);
CREATE TABLE zones (
    name TEXT PRIMARY KEY NOT NULL
) WITHOUT ROWID;
)sql";

// Upgrades a version 1 database (records only) to version 2.
constexpr const char* upgrade_v1_to_v2_sql = R"sql(
CREATE TABLE zones (
    name TEXT PRIMARY KEY NOT NULL
) WITHOUT ROWID;
)sql";

// Runs `sql` and sets user_version to the current schema version in one
// transaction.
std::expected<void, std::string> migrate(sqlite3* db, const char* sql) {
    if (auto r = exec(db, "BEGIN IMMEDIATE"); !r) {
        return r;
    }
    auto done = exec(db, sql);
    if (done) {
        done = exec(db, std::format("PRAGMA user_version = {}", RecordRepository::schema_version).c_str());
    }
    if (done) {
        done = exec(db, "COMMIT");
    }
    if (!done) {
        sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    return done;
}

std::expected<void, std::string> init_schema(sqlite3* db) {
    auto version = query_int(db, "PRAGMA user_version");
    if (!version) {
        return std::unexpected(version.error());
    }
    if (*version == RecordRepository::schema_version) {
        return {};
    }
    if (*version == 1) {
        return migrate(db, upgrade_v1_to_v2_sql);
    }
    if (*version != 0) {
        return std::unexpected(std::format("unsupported database schema version {} (expected {})",
                                           *version, RecordRepository::schema_version));
    }
    auto objects = query_int(db, "SELECT count(*) FROM sqlite_master");
    if (!objects) {
        return std::unexpected(objects.error());
    }
    if (*objects != 0) {
        return std::unexpected("not a microdns database: it has no schema version but contains tables");
    }
    return migrate(db, create_schema_sql);
}

// Parses a decimal id as the database stores it; nullopt for anything else.
std::optional<std::int64_t> parse_id(std::string_view id) {
    if (id.empty() || id.front() == '-' || id.front() == '+') {
        return std::nullopt;
    }
    std::int64_t value = 0;
    auto [end, ec] = std::from_chars(id.data(), id.data() + id.size(), value);
    if (ec != std::errc() || end != id.data() + id.size()) {
        return std::nullopt;
    }
    return value;
}

// A transaction rolled back on destruction unless committed.
class Transaction {
public:
    explicit Transaction(sqlite3* db) : db_(db) {}
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    ~Transaction() {
        if (active_) {
            sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        }
    }

    std::expected<void, std::string> begin() {
        auto r = exec(db_, "BEGIN IMMEDIATE");
        active_ = r.has_value();
        return r;
    }
    std::expected<void, std::string> commit() {
        auto r = exec(db_, "COMMIT");
        active_ = !r.has_value();
        return r;
    }

private:
    sqlite3* db_;
    bool active_ = false;
};

} // namespace

std::string record_data_to_text(const RecordData& data) {
    struct Visitor {
        std::string operator()(const Ipv4Address& a) const { return a.str(); }
        std::string operator()(const Ipv6Address& a) const { return a.str(); }
        std::string operator()(const CnameData& c) const { return c.target.str(); }
        std::string operator()(const MxData& mx) const {
            return std::format("{} {}", mx.preference, mx.exchange.str());
        }
        std::string operator()(const TxtData& t) const { return t.text(); }
        std::string operator()(const SrvData& srv) const {
            return std::format("{} {} {} {}", srv.priority, srv.weight, srv.port, srv.target.str());
        }
        std::string operator()(const PtrData& p) const { return p.target.str(); }
        std::string operator()(const TlsaData& t) const {
            return std::format("{} {} {} {}", t.usage, t.selector, t.matching_type, t.data.hex());
        }
    };
    return std::visit(Visitor{}, data);
}

namespace {

// Splits off the leading space-separated 16-bit number of `text`, leaving the
// rest in `text`.
std::optional<std::uint16_t> take_u16(std::string_view& text) {
    auto space = text.find(' ');
    if (space == std::string_view::npos) {
        return std::nullopt;
    }
    std::uint16_t value = 0;
    auto number = text.substr(0, space);
    auto [end, ec] = std::from_chars(number.data(), number.data() + number.size(), value);
    if (number.empty() || ec != std::errc() || end != number.data() + number.size()) {
        return std::nullopt;
    }
    text.remove_prefix(space + 1);
    return value;
}

} // namespace

std::expected<RecordData, std::string> record_data_from_text(RecordType type, std::string_view text) {
    auto wrap = [](auto parsed) -> std::expected<RecordData, std::string> {
        if (!parsed) {
            return std::unexpected(std::move(parsed.error()));
        }
        return RecordData(std::move(*parsed));
    };
    switch (type) {
    case RecordType::A:
        return wrap(Ipv4Address::parse(text));
    case RecordType::AAAA:
        return wrap(Ipv6Address::parse(text));
    case RecordType::CNAME: {
        auto target = DomainName::parse(text, DomainName::Wildcard::forbidden);
        if (!target) {
            return std::unexpected(std::move(target.error()));
        }
        return RecordData(CnameData{std::move(*target)});
    }
    case RecordType::MX: {
        auto space = text.find(' ');
        if (space == std::string_view::npos) {
            return std::unexpected(std::format("invalid MX data '{}'", text));
        }
        std::uint16_t preference = 0;
        auto pref_text = text.substr(0, space);
        auto [end, ec] = std::from_chars(pref_text.data(), pref_text.data() + pref_text.size(), preference);
        if (ec != std::errc() || end != pref_text.data() + pref_text.size()) {
            return std::unexpected(std::format("invalid MX preference in '{}'", text));
        }
        auto exchange = MxExchange::parse(text.substr(space + 1));
        if (!exchange) {
            return std::unexpected(std::move(exchange.error()));
        }
        return RecordData(MxData{preference, std::move(*exchange)});
    }
    case RecordType::TXT:
        return wrap(TxtData::parse(text));
    case RecordType::PTR: {
        auto target = DomainName::parse(text, DomainName::Wildcard::forbidden);
        if (!target) {
            return std::unexpected(std::move(target.error()));
        }
        return RecordData(PtrData{std::move(*target)});
    }
    case RecordType::SRV: {
        std::string_view rest = text;
        auto priority = take_u16(rest);
        auto weight = priority ? take_u16(rest) : std::nullopt;
        auto port = weight ? take_u16(rest) : std::nullopt;
        if (!port) {
            return std::unexpected(std::format("invalid SRV data '{}'", text));
        }
        auto target = SrvTarget::parse(rest);
        if (!target) {
            return std::unexpected(std::move(target.error()));
        }
        return RecordData(SrvData{*priority, *weight, *port, std::move(*target)});
    }
    case RecordType::TLSA: {
        std::string_view rest = text;
        auto usage = take_u16(rest);
        auto selector = usage ? take_u16(rest) : std::nullopt;
        auto matching_type = selector ? take_u16(rest) : std::nullopt;
        if (!matching_type || *usage > 255 || *selector > 255 || *matching_type > 255) {
            return std::unexpected(std::format("invalid TLSA data '{}'", text));
        }
        auto data = TlsaAssociation::parse_hex(rest);
        if (!data) {
            return std::unexpected(std::move(data.error()));
        }
        return RecordData(TlsaData{static_cast<std::uint8_t>(*usage), static_cast<std::uint8_t>(*selector),
                                   static_cast<std::uint8_t>(*matching_type), std::move(*data)});
    }
    }
    return std::unexpected("unsupported record type");
}

std::expected<RecordRepository, std::string> RecordRepository::open(const std::string& path) {
    sqlite3* db = nullptr;
    int rc = sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    RecordRepository repo(db); // closes the handle on every return path below
    if (rc != SQLITE_OK) {
        return std::unexpected(std::format("cannot open database '{}': {}", path,
                                           db ? sqlite3_errmsg(db) : sqlite3_errstr(rc)));
    }
    sqlite3_extended_result_codes(db, 1);
    sqlite3_busy_timeout(db, 5000);

    auto fail = [&](const std::string& message) {
        return std::unexpected(std::format("cannot open database '{}': {}", path, message));
    };

    if (auto r = exec(db, "PRAGMA foreign_keys = ON"); !r) {
        return fail(r.error());
    }
    if (path != ":memory:" && !path.empty()) {
        Statement stmt(db, "PRAGMA journal_mode = WAL");
        if (!stmt.ok() || stmt.step() != SQLITE_ROW) {
            return fail(sqlite3_errmsg(db));
        }
        if (stmt.column_text(0) != "wal") {
            return fail(std::format("cannot enable WAL mode (journal mode is '{}')", stmt.column_text(0)));
        }
    }
    if (auto r = init_schema(db); !r) {
        return fail(r.error());
    }
    return repo;
}

RecordRepository::RecordRepository(RecordRepository&& other) noexcept
    : db_(std::exchange(other.db_, nullptr)) {}

RecordRepository& RecordRepository::operator=(RecordRepository&& other) noexcept {
    if (this != &other) {
        sqlite3_close_v2(db_);
        db_ = std::exchange(other.db_, nullptr);
    }
    return *this;
}

RecordRepository::~RecordRepository() { sqlite3_close_v2(db_); }

std::expected<std::vector<std::string>, std::string> RecordRepository::insert(
    std::span<const Record> records) {
    Transaction tx(db_);
    if (auto r = tx.begin(); !r) {
        return std::unexpected(r.error());
    }
    auto ids = insert_rows(records);
    if (!ids) {
        return ids;
    }
    if (auto r = tx.commit(); !r) {
        return std::unexpected(r.error());
    }
    return ids;
}

std::expected<RecordRepository::Replaced, std::string> RecordRepository::replace(
    const DomainName& name, RecordType type, std::span<const Record> records) {
    Transaction tx(db_);
    if (auto r = tx.begin(); !r) {
        return std::unexpected(r.error());
    }
    Statement remove(db_, "DELETE FROM records WHERE name = ? AND type = ?");
    if (!remove.ok()) {
        return std::unexpected(db_error(db_, "cannot replace records"));
    }
    remove.bind(1, name.str());
    remove.bind(2, to_string(type));
    if (remove.step() != SQLITE_DONE) {
        return std::unexpected(db_error(db_, "cannot replace records"));
    }
    Replaced result;
    result.removed = static_cast<std::size_t>(sqlite3_changes64(db_));
    auto ids = insert_rows(records);
    if (!ids) {
        return std::unexpected(std::move(ids.error()));
    }
    result.ids = std::move(*ids);
    if (auto r = tx.commit(); !r) {
        return std::unexpected(r.error());
    }
    return result;
}

std::expected<std::vector<std::string>, std::string> RecordRepository::insert_rows(
    std::span<const Record> records) {
    std::vector<std::string> ids;
    if (records.empty()) {
        return ids;
    }
    Statement stmt(db_, "INSERT INTO records (owner, name, type, ttl, data) VALUES (?, ?, ?, ?, ?)");
    if (!stmt.ok()) {
        return std::unexpected(db_error(db_, "cannot insert records"));
    }
    ids.reserve(records.size());
    for (const Record& record : records) {
        stmt.reset();
        if (record.owner) {
            stmt.bind(1, record.owner->str());
        } else {
            stmt.bind_null(1);
        }
        stmt.bind(2, record.name.str());
        stmt.bind(3, to_string(record.type()));
        stmt.bind(4, static_cast<std::int64_t>(record.ttl));
        stmt.bind(5, record_data_to_text(record.data));
        if (stmt.step() != SQLITE_DONE) {
            return std::unexpected(db_error(db_, "cannot insert records"));
        }
        ids.push_back(std::to_string(sqlite3_last_insert_rowid(db_)));
    }
    return ids;
}

std::expected<bool, std::string> RecordRepository::update(std::string_view id, const Record& record) {
    auto value = parse_id(id);
    if (!value) {
        return false;
    }
    Transaction tx(db_);
    if (auto r = tx.begin(); !r) {
        return std::unexpected(r.error());
    }
    Statement stmt(db_, "UPDATE records SET owner = ?, name = ?, type = ?, ttl = ?, data = ? WHERE id = ?");
    if (!stmt.ok()) {
        return std::unexpected(db_error(db_, "cannot update record"));
    }
    if (record.owner) {
        stmt.bind(1, record.owner->str());
    } else {
        stmt.bind_null(1);
    }
    stmt.bind(2, record.name.str());
    stmt.bind(3, to_string(record.type()));
    stmt.bind(4, static_cast<std::int64_t>(record.ttl));
    stmt.bind(5, record_data_to_text(record.data));
    stmt.bind(6, *value);
    if (stmt.step() != SQLITE_DONE) {
        return std::unexpected(db_error(db_, "cannot update record"));
    }
    const bool updated = sqlite3_changes(db_) > 0;
    if (auto r = tx.commit(); !r) {
        return std::unexpected(r.error());
    }
    return updated;
}

std::expected<bool, std::string> RecordRepository::remove(std::string_view id) {
    auto value = parse_id(id);
    if (!value) {
        return false;
    }
    Statement stmt(db_, "DELETE FROM records WHERE id = ?");
    if (!stmt.ok()) {
        return std::unexpected(db_error(db_, "cannot delete record"));
    }
    stmt.bind(1, *value);
    if (stmt.step() != SQLITE_DONE) {
        return std::unexpected(db_error(db_, "cannot delete record"));
    }
    return sqlite3_changes(db_) > 0;
}

std::expected<std::size_t, std::string> RecordRepository::remove_matching(const RecordFilter& filter) {
    std::string sql = "DELETE FROM records WHERE 1";
    if (filter.name) {
        sql += " AND name = ?1";
    }
    if (filter.type) {
        sql += " AND type = ?2";
    }
    if (filter.owner) {
        sql += " AND owner = ?3";
    }
    Statement stmt(db_, sql);
    if (!stmt.ok()) {
        return std::unexpected(db_error(db_, "cannot delete records"));
    }
    if (filter.name) {
        stmt.bind(1, filter.name->str());
    }
    if (filter.type) {
        stmt.bind(2, to_string(*filter.type));
    }
    if (filter.owner) {
        stmt.bind(3, filter.owner->str());
    }
    if (stmt.step() != SQLITE_DONE) {
        return std::unexpected(db_error(db_, "cannot delete records"));
    }
    return static_cast<std::size_t>(sqlite3_changes64(db_));
}

std::expected<std::size_t, std::string> RecordRepository::remove_all() {
    return remove_matching(RecordFilter{});
}

std::expected<std::vector<Record>, std::string> RecordRepository::load_all() const {
    Statement stmt(db_, "SELECT id, owner, name, type, ttl, data FROM records ORDER BY id");
    if (!stmt.ok()) {
        return std::unexpected(db_error(db_, "cannot load records"));
    }
    std::vector<Record> records;
    int rc;
    while ((rc = stmt.step()) == SQLITE_ROW) {
        auto id = stmt.column_int(0);
        auto bad_row = [&](std::string_view message) {
            return std::unexpected(std::format("invalid stored record {}: {}", id, message));
        };

        std::optional<Owner> owner;
        if (!stmt.column_null(1)) {
            auto parsed = Owner::parse(stmt.column_text(1));
            if (!parsed) {
                return bad_row(parsed.error());
            }
            owner = std::move(*parsed);
        }
        auto name = DomainName::parse(stmt.column_text(2));
        if (!name) {
            return bad_row(name.error());
        }
        auto type = parse_record_type(stmt.column_text(3));
        if (!type) {
            return bad_row(type.error());
        }
        auto ttl = parse_ttl(stmt.column_int(4));
        if (!ttl) {
            return bad_row(ttl.error());
        }
        auto data = record_data_from_text(*type, stmt.column_text(5));
        if (!data) {
            return bad_row(data.error());
        }
        records.push_back(Record{.id = std::to_string(id), .name = std::move(*name), .ttl = *ttl,
                                 .owner = std::move(owner), .data = std::move(*data)});
    }
    if (rc != SQLITE_DONE) {
        return std::unexpected(db_error(db_, "cannot load records"));
    }
    return records;
}

std::expected<bool, std::string> RecordRepository::add_zone(const DomainName& name) {
    Statement stmt(db_, "INSERT OR IGNORE INTO zones (name) VALUES (?)");
    if (!stmt.ok()) {
        return std::unexpected(db_error(db_, "cannot add zone"));
    }
    stmt.bind(1, name.str());
    if (stmt.step() != SQLITE_DONE) {
        return std::unexpected(db_error(db_, "cannot add zone"));
    }
    return sqlite3_changes(db_) > 0;
}

std::expected<bool, std::string> RecordRepository::remove_zone(const DomainName& name) {
    Statement stmt(db_, "DELETE FROM zones WHERE name = ?");
    if (!stmt.ok()) {
        return std::unexpected(db_error(db_, "cannot delete zone"));
    }
    stmt.bind(1, name.str());
    if (stmt.step() != SQLITE_DONE) {
        return std::unexpected(db_error(db_, "cannot delete zone"));
    }
    return sqlite3_changes(db_) > 0;
}

std::expected<std::vector<DomainName>, std::string> RecordRepository::load_zones() const {
    Statement stmt(db_, "SELECT name FROM zones ORDER BY name");
    if (!stmt.ok()) {
        return std::unexpected(db_error(db_, "cannot load zones"));
    }
    std::vector<DomainName> zones;
    int rc;
    while ((rc = stmt.step()) == SQLITE_ROW) {
        auto name = DomainName::parse(stmt.column_text(0), DomainName::Wildcard::forbidden);
        if (!name) {
            return std::unexpected(
                std::format("invalid stored zone '{}': {}", stmt.column_text(0), name.error()));
        }
        zones.push_back(std::move(*name));
    }
    if (rc != SQLITE_DONE) {
        return std::unexpected(db_error(db_, "cannot load zones"));
    }
    return zones;
}

} // namespace microdns
