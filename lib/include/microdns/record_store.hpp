#pragma once

#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "microdns/cache.hpp"
#include "microdns/record.hpp"
#include "microdns/record_index.hpp"
#include "microdns/record_repository.hpp"
#include "microdns/zone_set.hpp"

namespace microdns {

// Why a store write failed.
struct StoreError {
    enum class Kind {
        invalid,   // The request itself is wrong: HTTP 400.
        conflict,  // A CNAME rule (spec §3.3) or a duplicate would be broken: HTTP 409.
        storage,   // SQLite failed to commit: HTTP 500.
        not_found, // No record has the given id: HTTP 404.
    };

    Kind kind;
    std::string message;
};

// The write-through record store (spec §7, ADR 0001): every write commits to
// SQLite first and only then updates the in-memory index, so a failed commit
// leaves the index untouched. Reads come from the index.
//
// Records reach the store already validated (record_from_json); the store
// enforces the rules that depend on stored state: duplicates (spec §3.2) and
// CNAME conflicts (spec §3.3).
//
// Thread safety: SQLite is only touched by one thread at a time (ADR 0001):
// the starting thread until the servers run, then the HTTP thread. Writes are
// therefore not serialised and must not be called concurrently. The DNS
// thread reads through index(); the store's own reads are safe from any
// thread.
class RecordStore {
public:
    // Opens the repository at `path` (":memory:" for an in-memory database),
    // loads every stored record into the index, and builds the zone set from
    // `config_zones` and the stored API zones. A stored API zone that is also
    // a config zone counts as a config zone.
    static std::expected<RecordStore, std::string> open(const std::string& path,
                                                        std::span<const DomainName> config_zones = {});

    // Takes over an open repository and loads it as open() does.
    static std::expected<RecordStore, std::string> load(RecordRepository repository,
                                                        std::span<const DomainName> config_zones = {});

    RecordStore(RecordStore&&) noexcept = default;
    RecordStore& operator=(RecordStore&&) = delete;
    RecordStore(const RecordStore&) = delete;
    RecordStore& operator=(const RecordStore&) = delete;

    // Adds records, all-or-nothing. Returns the stored records in input
    // order: a record that duplicates a stored one (or an earlier one in the
    // batch) is not stored again, and the existing record is returned in its
    // place, with its original TTL. Input ids are ignored. When `stored` is
    // given it receives the number of records newly stored (0 when every
    // record was a duplicate). Aborts the process if the index rejects records
    // SQLite has already committed.
    std::expected<std::vector<Record>, StoreError> add(std::span<const Record> records,
                                                       std::size_t* stored = nullptr);

    // Replaces the record set at `name` and `type`, whatever the owners, with
    // `records` (v2 spec §3.2), all-or-nothing. Duplicates within `records`
    // collapse to the first; input ids are ignored and every stored record
    // gets a new id. An empty `records` deletes the set. Returns the new set
    // in input order. Fails with `invalid` if a record has another name or
    // type, and with `conflict` if the result breaks a CNAME rule. Aborts the
    // process if the index rejects what SQLite has already committed.
    std::expected<std::vector<Record>, StoreError> replace(const DomainName& name, RecordType type,
                                                           std::span<const Record> records);

    // Replaces the record with this id in place (v3 spec §2.1): it keeps its
    // id and takes its data, TTL and owner from `record` (whose id is
    // ignored). Fails with `not_found` for an unknown id, `invalid` if
    // `record` has another name or type than the stored record, and
    // `conflict` if it duplicates another record in the same record set or
    // the result breaks a CNAME rule. Returns the updated record. Aborts the
    // process if the index rejects what SQLite has already committed.
    std::expected<Record, StoreError> update(std::string_view id, const Record& record);

    // The record with this id, if any.
    std::optional<Record> get(std::string_view id) const;

    // Every record matching the filter, ordered by id.
    std::vector<Record> list(const RecordFilter& filter = {}) const;

    // Deletes the record with this id. Returns false if there was none.
    std::expected<bool, StoreError> remove(std::string_view id);

    // Deletes every record matching the filter and returns how many.
    std::expected<std::size_t, StoreError> remove_matching(const RecordFilter& filter);

    // Deletes every record and returns how many there were.
    std::expected<std::size_t, StoreError> remove_all();

    // What add_zone() found or stored.
    struct AddedZone {
        Zone zone;
        bool created = false;
    };

    // Registers an API zone (v2 spec §4.3), committing it to SQLite before
    // the zone set. A name that already is a zone (API or config) is
    // returned as it is with `created` false. Fails with `invalid` for a
    // wildcard name.
    std::expected<AddedZone, StoreError> add_zone(const DomainName& name);

    // Deletes an API zone; its records stay. Returns false if the name is not
    // a zone, and fails with `conflict` for a config zone.
    std::expected<bool, StoreError> remove_zone(const DomainName& name);

    // The answer cache whose shadowed answers (v3 spec §3.3) every record add
    // or replace and every zone add purges, after the index or zone set has
    // changed; null for none. Set it before the servers run; the cache must
    // outlive the store.
    void set_cache(Cache* cache) { cache_ = cache; }

    // The index the DNS thread answers from.
    const RecordIndex& index() const { return *index_; }

    // The zone set, API and config zones together, shared with the DNS
    // thread.
    const ZoneSet& zones() const { return *zones_; }

private:
    explicit RecordStore(RecordRepository repository);

    // Purges the cached answers that records added or replaced at these
    // names (as the index now holds them) shadow.
    void purge_cache(std::span<const DomainName> names) const;

    RecordRepository repository_;
    // Held by pointer: the index owns a mutex and must not move.
    std::unique_ptr<RecordIndex> index_;
    // Held by pointer for the same reason.
    std::unique_ptr<ZoneSet> zones_;
    Cache* cache_ = nullptr;
};

} // namespace microdns
