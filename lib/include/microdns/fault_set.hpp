#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "microdns/domain_name.hpp"
#include "microdns/record.hpp"
#include "microdns/wire_name.hpp"

namespace microdns {

// What a fault does to a matching query (v4 spec §2.2).
enum class FaultAction {
    servfail, // answer SERVFAIL
    drop,     // send no response
};

// "servfail" or "drop".
std::string_view to_string(FaultAction action);

// The inverse of to_string, exact; nullopt for any other text.
std::optional<FaultAction> parse_fault_action(std::string_view text);

// A rule that makes queries for one name, and optionally one type, fail
// (v4 spec §2.1, ADR 0005).
struct Fault {
    std::string id; // assigned by FaultSet::add
    DomainName name;
    std::optional<std::uint16_t> type; // absent: every type
    FaultAction action = FaultAction::servfail;
    std::optional<Owner> owner;

    friend bool operator==(const Fault&, const Fault&) = default;
};

// Why FaultSet::update failed.
enum class FaultUpdateError {
    not_found, // no fault has the id
    conflict,  // another fault has the new name and type
};

// The faults (v4 spec §2), in memory only, shared between the HTTP thread,
// which changes them, and the DNS thread, which matches every query against
// them.
//
// Thread safety: every method locks internally; mutations take the lock
// exclusively and reads take it shared.
class FaultSet {
public:
    FaultSet() = default;
    FaultSet(const FaultSet&) = delete;
    FaultSet& operator=(const FaultSet&) = delete;

    // Adds a fault with a new id (the input id is ignored), replacing the
    // fault for the same name and type. The caller validates the name (not a
    // wildcard) and the type (not ANY). Returns the stored fault.
    Fault add(Fault fault);

    // Replaces the fault with this id by `fault`, keeping the id (v4 spec
    // §2.3). Unlike add, it never replaces another fault: conflict when one
    // has the new name and type. The caller validates as for add.
    std::expected<Fault, FaultUpdateError> update(std::string_view id, Fault fault);

    // Removes the fault with this id. Returns false if there was none.
    bool remove(std::string_view id);

    // Removes every fault of `owner`, or every fault when it is absent, and
    // returns how many.
    std::size_t remove_matching(const std::optional<Owner>& owner);

    // The faults of `owner`, or all of them, ordered by name, then the fault
    // without a type, then by type code.
    std::vector<Fault> list(const std::optional<Owner>& owner = std::nullopt) const;

    // The action of the fault matching a query (v4 spec §2.2): one at
    // exactly this name (case-insensitive) with exactly this type, or
    // otherwise one at the name without a type. nullopt when none matches.
    std::optional<FaultAction> match(const WireName& qname, std::uint16_t qtype) const;

    std::size_t size() const;

private:
    // The name and the type, with -1 for "every type" so it sorts first.
    using Key = std::pair<DomainName, std::int32_t>;

    mutable std::shared_mutex mutex_;
    std::map<Key, Fault> faults_;
    std::uint64_t next_id_ = 1;
};

} // namespace microdns
