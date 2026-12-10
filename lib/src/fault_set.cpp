#include "microdns/fault_set.hpp"

#include <algorithm>
#include <mutex>

namespace microdns {

std::string_view to_string(FaultAction action) {
    switch (action) {
    case FaultAction::drop:
        return "drop";
    case FaultAction::servfail:
        break;
    }
    return "servfail";
}

std::optional<FaultAction> parse_fault_action(std::string_view text) {
    if (text == "servfail") {
        return FaultAction::servfail;
    }
    if (text == "drop") {
        return FaultAction::drop;
    }
    return std::nullopt;
}

Fault FaultSet::add(Fault fault) {
    std::unique_lock lock(mutex_);
    fault.id = std::to_string(next_id_++);
    Key key{fault.name, fault.type ? std::int32_t{*fault.type} : -1};
    faults_.insert_or_assign(std::move(key), fault);
    return fault;
}

std::expected<Fault, FaultUpdateError> FaultSet::update(std::string_view id, Fault fault) {
    std::unique_lock lock(mutex_);
    auto it = std::ranges::find_if(faults_, [&](const auto& item) { return item.second.id == id; });
    if (it == faults_.end()) {
        return std::unexpected(FaultUpdateError::not_found);
    }
    Key key{fault.name, fault.type ? std::int32_t{*fault.type} : -1};
    if (auto other = faults_.find(key); other != faults_.end() && other != it) {
        return std::unexpected(FaultUpdateError::conflict);
    }
    fault.id = it->second.id;
    faults_.erase(it);
    faults_.emplace(std::move(key), fault);
    return fault;
}

bool FaultSet::remove(std::string_view id) {
    std::unique_lock lock(mutex_);
    for (auto it = faults_.begin(); it != faults_.end(); ++it) {
        if (it->second.id == id) {
            faults_.erase(it);
            return true;
        }
    }
    return false;
}

std::size_t FaultSet::remove_matching(const std::optional<Owner>& owner) {
    std::unique_lock lock(mutex_);
    if (!owner) {
        const std::size_t count = faults_.size();
        faults_.clear();
        return count;
    }
    return std::erase_if(faults_, [&](const auto& item) { return item.second.owner == owner; });
}

std::vector<Fault> FaultSet::list(const std::optional<Owner>& owner) const {
    std::shared_lock lock(mutex_);
    std::vector<Fault> result;
    for (const auto& [key, fault] : faults_) {
        if (!owner || fault.owner == owner) {
            result.push_back(fault);
        }
    }
    return result;
}

std::optional<FaultAction> FaultSet::match(const WireName& qname, std::uint16_t qtype) const {
    std::shared_lock lock(mutex_);
    if (faults_.empty()) {
        return std::nullopt;
    }
    auto name = qname.to_domain_name();
    if (!name) {
        return std::nullopt;
    }
    Key key{std::move(*name), std::int32_t{qtype}};
    if (auto it = faults_.find(key); it != faults_.end()) {
        return it->second.action;
    }
    key.second = -1;
    if (auto it = faults_.find(key); it != faults_.end()) {
        return it->second.action;
    }
    return std::nullopt;
}

std::size_t FaultSet::size() const {
    std::shared_lock lock(mutex_);
    return faults_.size();
}

} // namespace microdns
