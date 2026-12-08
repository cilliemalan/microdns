#pragma once

#include <cstddef>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "microdns/record.hpp"
#include "microdns/record_index.hpp"
#include "microdns/record_repository.hpp"

namespace microdns {

// Why a store write failed.
struct StoreError {
    enum class Kind {
        invalid,  // The request itself is wrong: HTTP 400.
        conflict, // A CNAME rule (spec §3.3) would be broken: HTTP 409.
        storage,  // SQLite failed to commit: HTTP 500.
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
    // Opens the repository at `path` (":memory:" for an in-memory database)
    // and loads every stored record into the index.
    static std::expected<RecordStore, std::string> open(const std::string& path);

    // Takes over an open repository and loads its records into the index.
    static std::expected<RecordStore, std::string> load(RecordRepository repository);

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

    // The index the DNS thread answers from.
    const RecordIndex& index() const { return *index_; }

private:
    explicit RecordStore(RecordRepository repository);

    RecordRepository repository_;
    // Held by pointer: the index owns a mutex and must not move.
    std::unique_ptr<RecordIndex> index_;
};

} // namespace microdns
