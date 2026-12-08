#pragma once

#include <map>
#include <optional>
#include <shared_mutex>
#include <string_view>
#include <vector>

#include "microdns/domain_name.hpp"

namespace microdns {

// Where a zone comes from (v2 spec §4.2).
enum class ZoneSource {
    api,    // Registered through the API and persisted in SQLite.
    config, // From MICRODNS_ZONES; cannot be deleted through the API.
};

// "api" or "config".
std::string_view to_string(ZoneSource source);

struct Zone {
    DomainName name;
    ZoneSource source;

    friend bool operator==(const Zone&, const Zone&) = default;
};

// The zones microdns declares as its own (v2 spec §4), shared between the
// HTTP thread, which changes them, and the DNS thread, which asks for the
// enclosing zone of each query name.
//
// A name is a zone at most once. When it is both a config zone and an API
// zone it counts as a config zone: config zones are added first at startup
// and add() never changes an existing zone's source.
//
// Thread safety: every method locks internally; mutations take the lock
// exclusively and reads take it shared.
class ZoneSet {
public:
    ZoneSet() = default;
    ZoneSet(const ZoneSet&) = delete;
    ZoneSet& operator=(const ZoneSet&) = delete;

    // Adds a zone. Returns false, changing nothing, if the name already is a
    // zone (of either source). The caller validates the name (not a wildcard).
    bool add(const DomainName& name, ZoneSource source);

    // Removes a zone whatever its source. Returns false if there was none.
    bool remove(const DomainName& name);

    // The source of the zone at exactly this name, or nullopt if it is not a
    // zone.
    std::optional<ZoneSource> find(const DomainName& name) const;

    // The enclosing zone of `name` (v2 spec §4.1): the closest zone equal to
    // or above it, or nullopt when the name is outside every zone.
    std::optional<DomainName> enclosing(const DomainName& name) const;

    // Every zone, ordered by name.
    std::vector<Zone> list() const;

    bool empty() const;

private:
    mutable std::shared_mutex mutex_;
    std::map<DomainName, ZoneSource> zones_;
};

} // namespace microdns
