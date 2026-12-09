#pragma once

#include <cstddef>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "microdns/record.hpp"
#include "microdns/record_index.hpp"

struct sqlite3;

namespace microdns {

// The SQLite persistence layer (spec §7, v2 spec §9, ADR 0001). Two tables:
//
//   records(id INTEGER PRIMARY KEY AUTOINCREMENT, owner TEXT NULL, name TEXT NOT NULL,
//           type TEXT NOT NULL, ttl INTEGER NOT NULL, data TEXT NOT NULL)
//   zones(name TEXT PRIMARY KEY)  -- API zones (v2 spec §4.2)
//
// with a unique index on records (ifnull(owner, ''), name, type, data).
// `data` is the canonical text of the type-specific fields (see
// record_data_to_text). The integer id is exposed as a decimal string; AUTOINCREMENT keeps ids of
// deleted records from being reused, so a stale id never hits a new record.
//
// Errors are returned as human-readable messages. Not thread-safe: only the
// HTTP thread uses the repository.
class RecordRepository {
public:
    // The schema version stored in `PRAGMA user_version`. Version 1
    // (microdns v1) had only the records table; version 2 adds the zones
    // table.
    static constexpr int schema_version = 2;

    // Opens (creating if needed) the database at `path`, or an in-memory
    // database for ":memory:". A new database gets the schema and
    // user_version 2; a version 1 database is upgraded in place, in one
    // transaction. A database with any other version, or an unversioned
    // database that already holds tables, is refused. File databases use WAL.
    static std::expected<RecordRepository, std::string> open(const std::string& path);

    RecordRepository(RecordRepository&& other) noexcept;
    RecordRepository& operator=(RecordRepository&& other) noexcept;
    RecordRepository(const RecordRepository&) = delete;
    RecordRepository& operator=(const RecordRepository&) = delete;
    ~RecordRepository();

    // Inserts the records in one transaction (their ids are ignored) and
    // returns the assigned ids in input order. Nothing is stored on failure.
    std::expected<std::vector<std::string>, std::string> insert(std::span<const Record> records);

    // What replace() did: how many records it deleted, and the ids of the
    // inserted records in input order.
    struct Replaced {
        std::size_t removed = 0;
        std::vector<std::string> ids;
    };

    // In one transaction, deletes every record with this name and type
    // (whatever its owner) and inserts `records` (their ids are ignored).
    // Nothing changes on failure.
    std::expected<Replaced, std::string> replace(const DomainName& name, RecordType type,
                                                 std::span<const Record> records);

    // Overwrites the row with this id with `record` (its id is ignored), in
    // one transaction. Returns false if there was none (including ids that
    // are not decimal integers).
    std::expected<bool, std::string> update(std::string_view id, const Record& record);

    // Deletes the record with this id. Returns false if there was none
    // (including ids that are not decimal integers).
    std::expected<bool, std::string> remove(std::string_view id);

    // Deletes every record matching the filter and returns how many.
    std::expected<std::size_t, std::string> remove_matching(const RecordFilter& filter);

    // Deletes every record and returns how many there were.
    std::expected<std::size_t, std::string> remove_all();

    // Every stored record, ordered by id.
    std::expected<std::vector<Record>, std::string> load_all() const;

    // Stores an API zone. Returns true if it was added, false if it was
    // already there. The caller validates the name (not a wildcard).
    std::expected<bool, std::string> add_zone(const DomainName& name);

    // Deletes an API zone. Returns false if there was none. Records are
    // untouched.
    std::expected<bool, std::string> remove_zone(const DomainName& name);

    // Every stored API zone, ordered by name.
    std::expected<std::vector<DomainName>, std::string> load_zones() const;

private:
    explicit RecordRepository(sqlite3* db) : db_(db) {}

    // Inserts rows inside the caller's transaction and returns their ids.
    std::expected<std::vector<std::string>, std::string> insert_rows(std::span<const Record> records);

    sqlite3* db_ = nullptr;
};

// The canonical text stored in the `data` column: the address for A and
// AAAA (canonical IPv6), the target for CNAME and PTR, "<preference>
// <exchange>" for MX, "<priority> <weight> <port> <target>" for SRV,
// "<usage> <selector> <matching_type> <hex>" for TLSA, and the joined text
// for TXT.
std::string record_data_to_text(const RecordData& data);

// Parses `data` column text back into record data of the given type.
std::expected<RecordData, std::string> record_data_from_text(RecordType type, std::string_view text);

} // namespace microdns
