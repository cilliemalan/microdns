#include "microdns/zone_set.hpp"

#include <mutex>

namespace microdns {

std::string_view to_string(ZoneSource source) {
    switch (source) {
    case ZoneSource::api:
        return "api";
    case ZoneSource::config:
        return "config";
    }
    return "api";
}

bool ZoneSet::add(const DomainName& name, ZoneSource source) {
    std::unique_lock lock(mutex_);
    return zones_.try_emplace(name, source).second;
}

bool ZoneSet::remove(const DomainName& name) {
    std::unique_lock lock(mutex_);
    return zones_.erase(name) > 0;
}

std::optional<ZoneSource> ZoneSet::find(const DomainName& name) const {
    std::shared_lock lock(mutex_);
    auto it = zones_.find(name);
    if (it == zones_.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::optional<DomainName> ZoneSet::enclosing(const DomainName& name) const {
    std::shared_lock lock(mutex_);
    if (zones_.empty()) {
        return std::nullopt;
    }
    std::optional<DomainName> candidate = name;
    while (candidate) {
        if (zones_.contains(*candidate)) {
            return candidate;
        }
        candidate = candidate->parent();
    }
    return std::nullopt;
}

std::vector<Zone> ZoneSet::list() const {
    std::shared_lock lock(mutex_);
    std::vector<Zone> result;
    result.reserve(zones_.size());
    for (const auto& [name, source] : zones_) {
        result.push_back(Zone{name, source});
    }
    return result;
}

bool ZoneSet::empty() const {
    std::shared_lock lock(mutex_);
    return zones_.empty();
}

} // namespace microdns
