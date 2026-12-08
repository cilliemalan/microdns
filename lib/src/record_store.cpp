#include "microdns/record_store.hpp"

#include <utility>

namespace microdns {

RecordStore::RecordStore(RecordRepository repository)
    : write_mutex_(std::make_unique<std::mutex>()),
      repository_(std::move(repository)),
      index_(std::make_unique<RecordIndex>()) {}

std::expected<RecordStore, std::string> RecordStore::open(const std::string& path) {
    auto repository = RecordRepository::open(path);
    if (!repository) {
        return std::unexpected(std::move(repository.error()));
    }
    return load(std::move(*repository));
}

std::expected<RecordStore, std::string> RecordStore::load(RecordRepository repository) {
    auto records = repository.load_all();
    if (!records) {
        return std::unexpected(std::move(records.error()));
    }
    RecordStore store(std::move(repository));
    if (!store.index_->insert(std::move(*records))) {
        return std::unexpected(std::string("stored records have empty or repeated ids"));
    }
    return store;
}

std::expected<std::vector<Record>, StoreError> RecordStore::add(std::span<const Record> records,
                                                                std::size_t* stored) {
    std::lock_guard write_lock(*write_mutex_);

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
            return std::unexpected(
                StoreError{StoreError::Kind::storage, "stored records have empty or repeated ids"});
        }
    }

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
    std::lock_guard write_lock(*write_mutex_);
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
    std::lock_guard write_lock(*write_mutex_);
    auto removed = repository_.remove_matching(filter);
    if (!removed) {
        return std::unexpected(StoreError{StoreError::Kind::storage, std::move(removed.error())});
    }
    index_->remove_matching(filter);
    return *removed;
}

std::expected<std::size_t, StoreError> RecordStore::remove_all() {
    std::lock_guard write_lock(*write_mutex_);
    auto removed = repository_.remove_all();
    if (!removed) {
        return std::unexpected(StoreError{StoreError::Kind::storage, std::move(removed.error())});
    }
    index_->remove_all();
    return *removed;
}

} // namespace microdns
