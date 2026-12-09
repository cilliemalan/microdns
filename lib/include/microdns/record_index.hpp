#pragma once

#include <cstddef>
#include <expected>
#include <map>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "microdns/domain_name.hpp"
#include "microdns/record.hpp"
#include "microdns/record_type.hpp"

namespace microdns {

// Filters for listing and deleting records (spec §5.2). A record matches when
// it matches every filter that is set; an empty filter matches everything.
// `name` matches exactly (a wildcard name only matches itself) and `owner`
// never matches a record without an owner.
struct RecordFilter {
    std::optional<DomainName> name;
    std::optional<RecordType> type;
    std::optional<Owner> owner;

    bool empty() const { return !name && !type && !owner; }
    bool matches(const Record& record) const;
};

// The in-memory record index the DNS thread answers from (ADR 0001). Records
// are held by id, and looked up by name and type. The index also tracks, per
// name, how many records lie strictly below it, which identifies empty
// non-terminals and closest enclosers (spec §4.3).
//
// Thread safety: mutations take the lock exclusively. Reads go through a
// Reader, which holds the lock shared for its lifetime; do not mutate the
// index from a thread that holds a Reader.
class RecordIndex {
public:
    // Records at one name, grouped by type, each set in insertion order. The
    // pointers stay valid while the Reader that produced them is alive.
    using RecordSet = std::vector<const Record*>;
    using TypeMap = std::map<RecordType, RecordSet>;

    class Reader {
    public:
        // The record with this id, or nullptr.
        const Record* find(std::string_view id) const;

        // The records at exactly this name, or nullptr if it has none.
        const TypeMap* records_at(const DomainName& name) const;

        // The record set of one type at this name; empty if there is none.
        std::span<const Record* const> records_at(const DomainName& name, RecordType type) const;

        // True if some record's name lies strictly below this name.
        bool has_descendants(const DomainName& name) const;

        // Copies of every record matching the filter, ordered by id
        // (numerically for decimal ids).
        std::vector<Record> list(const RecordFilter& filter = {}) const;

        std::size_t size() const;

        // An existing record that duplicates `record` (spec §3.2), or nullptr.
        const Record* find_duplicate(const Record& record) const;

        // Checks the CNAME rules (spec §3.3) for adding `batch`, against the
        // index and within the batch itself. On a conflict returns a
        // human-readable message.
        std::expected<void, std::string> check_cname_conflicts(std::span<const Record> batch) const;

        // Checks the CNAME rules for replacing the record set at `name` and
        // `type` with `records` (v2 spec §3.2): the existing set is left out
        // and `records` checked against what else is at the name.
        std::expected<void, std::string> check_cname_conflicts(const DomainName& name, RecordType type,
                                                               std::span<const Record> records) const;

    private:
        friend class RecordIndex;
        explicit Reader(const RecordIndex& index) : index_(&index), lock_(index.mutex_) {}

        const RecordIndex* index_;
        std::shared_lock<std::shared_mutex> lock_;
    };

    RecordIndex() = default;
    RecordIndex(const RecordIndex&) = delete;
    RecordIndex& operator=(const RecordIndex&) = delete;

    // Takes the lock shared until the Reader is destroyed.
    Reader read() const { return Reader(*this); }

    // Adds records that already carry their store-assigned, unique ids.
    // Returns false (and adds nothing) if an id is empty or already present.
    bool insert(Record record);
    bool insert(std::vector<Record> records);

    // Swaps the record set at `name` and `type` for `records` under one
    // exclusive lock, so no reader sees the name with neither set. Returns
    // false (and changes nothing) if a record has another name or type, or
    // an id that is empty, repeated, or held by a record outside the set.
    bool replace(const DomainName& name, RecordType type, std::vector<Record> records);

    // Swaps the record with `record.id` for `record` under one exclusive lock,
    // keeping its place in its record set, so no reader sees the set without
    // it. Returns false (and changes nothing) if the id is unknown or the
    // stored record has another name or type.
    bool update(Record record);

    // Removes the record with this id and returns it, or nullopt if unknown.
    std::optional<Record> remove(std::string_view id);

    // Removes every record matching the filter and returns them.
    std::vector<Record> remove_matching(const RecordFilter& filter);

    // Removes every record and returns how many there were.
    std::size_t remove_all();

private:
    // Orders decimal ids numerically: shorter first, then lexicographically.
    struct IdLess {
        using is_transparent = void;
        bool operator()(std::string_view a, std::string_view b) const {
            return a.size() != b.size() ? a.size() < b.size() : a < b;
        }
    };

    bool can_insert(const Record& record) const;
    std::expected<void, std::string> check_cname_conflicts_unlocked(
        std::span<const Record> batch, const DomainName* replaced_name, RecordType replaced_type) const;
    void insert_unlocked(Record record);
    void erase_unlocked(std::map<std::string, Record, IdLess>::iterator it);

    mutable std::shared_mutex mutex_;
    // Map nodes are stable, so the pointers held in by_name_ stay valid.
    std::map<std::string, Record, IdLess> by_id_;
    std::map<DomainName, TypeMap> by_name_;
    // Number of records strictly below each name; names with none are absent.
    std::map<DomainName, std::size_t> descendant_counts_;
};

} // namespace microdns
