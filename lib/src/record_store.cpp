#include "microdns/record_store.hpp"

#include <cstdlib>
#include <format>
#include <iostream>
#include <utility>

namespace microdns {

RecordStore::RecordStore(RecordRepository repository)
    : repository_(std::move(repository)),
      index_(std::make_unique<RecordIndex>()),
      zones_(std::make_unique<ZoneSet>()) {}

std::expected<RecordStore, std::string> RecordStore::open(const std::string& path,
                                                          std::span<const DomainName> config_zones) {
    auto repository = RecordRepository::open(path);
    if (!repository) {
        return std::unexpected(std::move(repository.error()));
    }
    return load(std::move(*repository), config_zones);
}

std::expected<RecordStore, std::string> RecordStore::load(RecordRepository repository,
                                                          std::span<const DomainName> config_zones) {
    auto records = repository.load_all();
    if (!records) {
        return std::unexpected(std::move(records.error()));
    }
    auto api_zones = repository.load_zones();
    if (!api_zones) {
        return std::unexpected(std::move(api_zones.error()));
    }
    RecordStore store(std::move(repository));
    if (!store.index_->insert(std::move(*records))) {
        return std::unexpected(std::string("stored records have empty or repeated ids"));
    }
    // Config zones first, so a name that is both stays a config zone.
    for (const DomainName& zone : config_zones) {
        if (zone.is_wildcard()) {
            return std::unexpected(std::format("zone {} is a wildcard name", zone.str()));
        }
        store.zones_->add(zone, ZoneSource::config);
    }
    for (const DomainName& zone : *api_zones) {
        store.zones_->add(zone, ZoneSource::api);
    }
    return store;
}

void RecordStore::purge_cache(std::span<const DomainName> names) const {
    if (cache_ == nullptr) {
        return;
    }
    CachePurge purge;
    {
        auto reader = index_->read();
        for (const DomainName& name : names) {
            // A CNAME at the name changes every type there.
            purge.names.push_back(name);
            if (name.is_wildcard()) {
                // The wildcard may now answer any name below its parent.
                purge.below.push_back(*name.parent());
            }
            // Ancestors without records of their own are empty non-terminals
            // now. The first one with records existed before, and so did
            // everything above it.
            for (auto ancestor = name.parent(); ancestor && reader.records_at(*ancestor) == nullptr;
                 ancestor = ancestor->parent()) {
                purge.names.push_back(*ancestor);
            }
        }
    }
    cache_->purge(purge);
}

std::expected<std::vector<Record>, StoreError> RecordStore::add(std::span<const Record> records,
                                                                std::size_t* stored) {
    // Where each input record's result comes from: an existing record, or an
    // entry of `fresh` (the records to store).
    std::vector<std::optional<Record>> existing(records.size());
    std::vector<std::size_t> fresh_slot(records.size());
    std::vector<Record> fresh;
    {
        auto reader = index_->read();
        for (std::size_t i = 0; i < records.size(); ++i) {
            if (const Record* duplicate = reader.find_duplicate(records[i])) {
                existing[i] = *duplicate;
                continue;
            }
            std::size_t slot = 0;
            while (slot < fresh.size() && !is_duplicate(fresh[slot], records[i])) {
                ++slot;
            }
            if (slot == fresh.size()) {
                fresh.push_back(records[i]);
                fresh.back().id.clear();
            }
            fresh_slot[i] = slot;
        }
        if (auto checked = reader.check_cname_conflicts(fresh); !checked) {
            return std::unexpected(StoreError{StoreError::Kind::conflict, std::move(checked.error())});
        }
        // The read lock is released here: inserting into the index below
        // takes it exclusively.
    }

    if (!fresh.empty()) {
        auto ids = repository_.insert(fresh);
        if (!ids) {
            return std::unexpected(StoreError{StoreError::Kind::storage, std::move(ids.error())});
        }
        for (std::size_t i = 0; i < fresh.size(); ++i) {
            fresh[i].id = std::move((*ids)[i]);
        }
        if (!index_->insert(fresh)) {
            // SQLite has committed records the index cannot hold, so the two
            // disagree and no later answer could be trusted. Restarting
            // rebuilds the index from SQLite.
            std::cerr << "fatal: committed records have empty or repeated ids; "
                         "the index no longer matches the database\n";
            std::abort();
        }
    }

    std::vector<DomainName> names;
    for (const Record& record : records) {
        names.push_back(record.name);
    }
    purge_cache(names);

    if (stored) {
        *stored = fresh.size();
    }
    std::vector<Record> result;
    result.reserve(records.size());
    for (std::size_t i = 0; i < records.size(); ++i) {
        result.push_back(existing[i] ? std::move(*existing[i]) : fresh[fresh_slot[i]]);
    }
    return result;
}

std::expected<std::vector<Record>, StoreError> RecordStore::replace(const DomainName& name,
                                                                    RecordType type,
                                                                    std::span<const Record> records) {
    std::vector<Record> fresh;
    for (const Record& record : records) {
        if (record.name != name || record.type() != type) {
            return std::unexpected(StoreError{
                StoreError::Kind::invalid,
                std::format("record {} {} does not belong to the record set {} {}", record.name.str(),
                            to_string(record.type()), name.str(), to_string(type))});
        }
        bool repeated = false;
        for (const Record& kept : fresh) {
            repeated = repeated || is_duplicate(kept, record);
        }
        if (!repeated) {
            fresh.push_back(record);
            fresh.back().id.clear();
        }
    }
    {
        auto reader = index_->read();
        if (auto checked = reader.check_cname_conflicts(name, type, fresh); !checked) {
            return std::unexpected(StoreError{StoreError::Kind::conflict, std::move(checked.error())});
        }
    }

    auto replaced = repository_.replace(name, type, fresh);
    if (!replaced) {
        return std::unexpected(StoreError{StoreError::Kind::storage, std::move(replaced.error())});
    }
    for (std::size_t i = 0; i < fresh.size(); ++i) {
        fresh[i].id = std::move(replaced->ids[i]);
    }
    if (!index_->replace(name, type, fresh)) {
        std::cerr << "fatal: a committed record set replacement does not fit the index; "
                     "the index no longer matches the database\n";
        std::abort();
    }
    purge_cache(std::span(&name, 1));
    return fresh;
}

std::expected<Record, StoreError> RecordStore::update(std::string_view id, const Record& record) {
    Record updated = record;
    {
        auto reader = index_->read();
        const Record* stored = reader.find(id);
        if (stored == nullptr) {
            return std::unexpected(StoreError{StoreError::Kind::not_found, "record not found"});
        }
        if (stored->name != record.name || stored->type() != record.type()) {
            return std::unexpected(StoreError{
                StoreError::Kind::invalid,
                std::format("record {} is {} {}; its name and type cannot change", stored->id,
                            stored->name.str(), to_string(stored->type()))});
        }
        updated.id = stored->id;

        // The record set as it would be after the update.
        std::vector<Record> result;
        for (const Record* other : reader.records_at(record.name, record.type())) {
            if (other->id == updated.id) {
                result.push_back(updated);
                continue;
            }
            if (is_duplicate(*other, updated)) {
                return std::unexpected(StoreError{
                    StoreError::Kind::conflict,
                    std::format("record {} already holds this data", other->id)});
            }
            result.push_back(*other);
        }
        if (auto checked = reader.check_cname_conflicts(record.name, record.type(), result); !checked) {
            return std::unexpected(StoreError{StoreError::Kind::conflict, std::move(checked.error())});
        }
        // The read lock is released here: updating the index below takes it
        // exclusively.
    }

    auto stored = repository_.update(updated.id, updated);
    if (!stored) {
        return std::unexpected(StoreError{StoreError::Kind::storage, std::move(stored.error())});
    }
    if (!*stored || !index_->update(updated)) {
        std::cerr << "fatal: a committed record update does not match the index; "
                     "the index no longer matches the database\n";
        std::abort();
    }
    purge_cache(std::span(&updated.name, 1));
    return updated;
}

std::optional<Record> RecordStore::get(std::string_view id) const {
    auto reader = index_->read();
    if (const Record* record = reader.find(id)) {
        return *record;
    }
    return std::nullopt;
}

std::vector<Record> RecordStore::list(const RecordFilter& filter) const {
    return index_->read().list(filter);
}

std::expected<bool, StoreError> RecordStore::remove(std::string_view id) {
    auto removed = repository_.remove(id);
    if (!removed) {
        return std::unexpected(StoreError{StoreError::Kind::storage, std::move(removed.error())});
    }
    if (*removed) {
        index_->remove(id);
    }
    return *removed;
}

std::expected<std::size_t, StoreError> RecordStore::remove_matching(const RecordFilter& filter) {
    auto removed = repository_.remove_matching(filter);
    if (!removed) {
        return std::unexpected(StoreError{StoreError::Kind::storage, std::move(removed.error())});
    }
    index_->remove_matching(filter);
    return *removed;
}

std::expected<std::size_t, StoreError> RecordStore::remove_all() {
    auto removed = repository_.remove_all();
    if (!removed) {
        return std::unexpected(StoreError{StoreError::Kind::storage, std::move(removed.error())});
    }
    index_->remove_all();
    return *removed;
}

std::expected<RecordStore::AddedZone, StoreError> RecordStore::add_zone(const DomainName& name) {
    if (name.is_wildcard()) {
        return std::unexpected(
            StoreError{StoreError::Kind::invalid, std::format("zone {} is a wildcard name", name.str())});
    }
    // Every zone add purges, even when the zone already exists (v3 spec §3.6).
    const auto purge_zone = [&] {
        if (cache_ != nullptr) {
            CachePurge purge;
            purge.subtrees.push_back(name);
            cache_->purge(purge);
        }
    };
    if (auto source = zones_->find(name)) {
        purge_zone();
        return AddedZone{Zone{name, *source}, false};
    }
    auto added = repository_.add_zone(name);
    if (!added) {
        return std::unexpected(StoreError{StoreError::Kind::storage, std::move(added.error())});
    }
    zones_->add(name, ZoneSource::api);
    purge_zone();
    return AddedZone{Zone{name, ZoneSource::api}, true};
}

std::expected<bool, StoreError> RecordStore::remove_zone(const DomainName& name) {
    auto source = zones_->find(name);
    if (!source) {
        return false;
    }
    if (*source == ZoneSource::config) {
        return std::unexpected(StoreError{
            StoreError::Kind::conflict,
            std::format("zone {} comes from MICRODNS_ZONES and cannot be deleted", name.str())});
    }
    auto removed = repository_.remove_zone(name);
    if (!removed) {
        return std::unexpected(StoreError{StoreError::Kind::storage, std::move(removed.error())});
    }
    zones_->remove(name);
    return true;
}

} // namespace microdns
