#include "microdns/record_index.hpp"

#include <algorithm>
#include <format>
#include <iterator>
#include <set>

namespace microdns {

bool RecordFilter::matches(const Record& record) const {
    return (!name || record.name == *name) && (!type || record.type() == *type) &&
           (!owner || record.owner == *owner);
}

// --- Reader ---------------------------------------------------------------

const Record* RecordIndex::Reader::find(std::string_view id) const {
    auto it = index_->by_id_.find(id);
    return it == index_->by_id_.end() ? nullptr : &it->second;
}

const RecordIndex::TypeMap* RecordIndex::Reader::records_at(const DomainName& name) const {
    auto it = index_->by_name_.find(name);
    return it == index_->by_name_.end() ? nullptr : &it->second;
}

std::span<const Record* const> RecordIndex::Reader::records_at(const DomainName& name,
                                                               RecordType type) const {
    const TypeMap* types = records_at(name);
    if (types == nullptr) {
        return {};
    }
    auto it = types->find(type);
    return it == types->end() ? std::span<const Record* const>{} : std::span(it->second);
}

bool RecordIndex::Reader::has_descendants(const DomainName& name) const {
    return index_->descendant_counts_.contains(name);
}

std::vector<Record> RecordIndex::Reader::list(const RecordFilter& filter) const {
    std::vector<Record> result;
    for (const auto& [id, record] : index_->by_id_) {
        if (filter.matches(record)) {
            result.push_back(record);
        }
    }
    return result;
}

std::size_t RecordIndex::Reader::size() const { return index_->by_id_.size(); }

const Record* RecordIndex::Reader::find_duplicate(const Record& record) const {
    for (const Record* existing : records_at(record.name, record.type())) {
        if (is_duplicate(*existing, record)) {
            return existing;
        }
    }
    return nullptr;
}

std::expected<void, std::string> RecordIndex::Reader::check_cname_conflicts(
    std::span<const Record> batch) const {
    return index_->check_cname_conflicts_unlocked(batch, nullptr, RecordType::A);
}

std::expected<void, std::string> RecordIndex::Reader::check_cname_conflicts(
    const DomainName& name, RecordType type, std::span<const Record> records) const {
    return index_->check_cname_conflicts_unlocked(records, &name, type);
}

std::expected<void, std::string> RecordIndex::check_cname_conflicts_unlocked(
    std::span<const Record> batch, const DomainName* replaced_name, RecordType replaced_type) const {
    // The CNAME target and the non-CNAME types at each name the batch touches,
    // seeded from the index and then extended record by record.
    struct NameState {
        std::optional<DomainName> cname_target;
        std::set<RecordType> other_types;
    };
    std::map<DomainName, NameState> states;

    for (const Record& record : batch) {
        auto [it, inserted] = states.try_emplace(record.name);
        NameState& state = it->second;
        if (inserted) {
            const bool replacing = replaced_name != nullptr && *replaced_name == record.name;
            if (auto found = by_name_.find(record.name); found != by_name_.end()) {
                for (const auto& [type, set] : found->second) {
                    if (set.empty() || (replacing && type == replaced_type)) {
                        continue;
                    }
                    if (type == RecordType::CNAME) {
                        state.cname_target = std::get<CnameData>(set.front()->data).target;
                    } else {
                        state.other_types.insert(type);
                    }
                }
            }
        }

        const std::string& name = record.name.str();
        if (record.type() == RecordType::CNAME) {
            const DomainName& target = std::get<CnameData>(record.data).target;
            if (!state.other_types.empty()) {
                return std::unexpected(std::format(
                    "a CNAME at {} cannot coexist with the {} record there", name,
                    to_string(*state.other_types.begin())));
            }
            if (state.cname_target && *state.cname_target != target) {
                return std::unexpected(
                    std::format("{} already has a CNAME to {}; a CNAME to {} conflicts with it",
                                name, state.cname_target->str(), target.str()));
            }
            state.cname_target = target;
        } else {
            if (state.cname_target) {
                return std::unexpected(std::format(
                    "{} has a CNAME, so it cannot also have a {} record", name,
                    to_string(record.type())));
            }
            state.other_types.insert(record.type());
        }
    }
    return {};
}

// --- Mutations ------------------------------------------------------------

bool RecordIndex::can_insert(const Record& record) const {
    return !record.id.empty() && !by_id_.contains(record.id);
}

void RecordIndex::insert_unlocked(Record record) {
    std::string id = record.id;
    auto [it, inserted] = by_id_.emplace(std::move(id), std::move(record));
    const Record& stored = it->second;
    by_name_[stored.name][stored.type()].push_back(&stored);
    for (auto ancestor = stored.name.parent(); ancestor; ancestor = ancestor->parent()) {
        ++descendant_counts_[*ancestor];
    }
}

void RecordIndex::erase_unlocked(std::map<std::string, Record, IdLess>::iterator it) {
    const Record& stored = it->second;

    auto name_it = by_name_.find(stored.name);
    TypeMap& types = name_it->second;
    auto type_it = types.find(stored.type());
    std::erase(type_it->second, &stored);
    if (type_it->second.empty()) {
        types.erase(type_it);
    }
    if (types.empty()) {
        by_name_.erase(name_it);
    }

    for (auto ancestor = stored.name.parent(); ancestor; ancestor = ancestor->parent()) {
        auto count_it = descendant_counts_.find(*ancestor);
        if (--count_it->second == 0) {
            descendant_counts_.erase(count_it);
        }
    }

    by_id_.erase(it);
}

bool RecordIndex::insert(Record record) {
    std::unique_lock lock(mutex_);
    if (!can_insert(record)) {
        return false;
    }
    insert_unlocked(std::move(record));
    return true;
}

bool RecordIndex::insert(std::vector<Record> records) {
    std::unique_lock lock(mutex_);
    std::set<std::string_view> ids;
    for (const Record& record : records) {
        if (!can_insert(record) || !ids.insert(record.id).second) {
            return false;
        }
    }
    for (Record& record : records) {
        insert_unlocked(std::move(record));
    }
    return true;
}

bool RecordIndex::replace(const DomainName& name, RecordType type, std::vector<Record> records) {
    std::unique_lock lock(mutex_);
    std::set<std::string_view> ids;
    for (const Record& record : records) {
        if (record.name != name || record.type() != type || record.id.empty() ||
            !ids.insert(record.id).second) {
            return false;
        }
        if (auto it = by_id_.find(record.id);
            it != by_id_.end() && (it->second.name != name || it->second.type() != type)) {
            return false;
        }
    }

    std::vector<std::string> old_ids;
    if (auto name_it = by_name_.find(name); name_it != by_name_.end()) {
        if (auto type_it = name_it->second.find(type); type_it != name_it->second.end()) {
            for (const Record* record : type_it->second) {
                old_ids.push_back(record->id);
            }
        }
    }
    for (const std::string& id : old_ids) {
        erase_unlocked(by_id_.find(id));
    }
    for (Record& record : records) {
        insert_unlocked(std::move(record));
    }
    return true;
}

bool RecordIndex::update(Record record) {
    std::unique_lock lock(mutex_);
    auto it = by_id_.find(record.id);
    if (it == by_id_.end() || it->second.name != record.name || it->second.type() != record.type()) {
        return false;
    }
    // The map node stays put, so the pointer in by_name_ keeps its place.
    it->second = std::move(record);
    return true;
}

std::optional<Record> RecordIndex::remove(std::string_view id) {
    std::unique_lock lock(mutex_);
    auto it = by_id_.find(id);
    if (it == by_id_.end()) {
        return std::nullopt;
    }
    Record removed = it->second;
    erase_unlocked(it);
    return removed;
}

std::vector<Record> RecordIndex::remove_matching(const RecordFilter& filter) {
    std::unique_lock lock(mutex_);
    std::vector<Record> removed;
    for (auto it = by_id_.begin(); it != by_id_.end();) {
        auto next = std::next(it);
        if (filter.matches(it->second)) {
            removed.push_back(it->second);
            erase_unlocked(it);
        }
        it = next;
    }
    return removed;
}

std::size_t RecordIndex::remove_all() {
    std::unique_lock lock(mutex_);
    std::size_t count = by_id_.size();
    by_name_.clear();
    descendant_counts_.clear();
    by_id_.clear();
    return count;
}

} // namespace microdns
