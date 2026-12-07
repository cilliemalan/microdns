#include "microdns/answer.hpp"

#include <algorithm>
#include <optional>
#include <set>
#include <string>

#include "microdns/dns_question.hpp"

namespace microdns {

namespace {

// The outcome of looking a name up under steps 1-2 of spec §4.3.
struct Match {
    enum class Kind { found, nodata, nxdomain };
    Kind kind = Kind::nxdomain;
    const RecordIndex::TypeMap* types = nullptr; // set when found
};

// The proper suffix of `name` starting at label `first`.
WireName suffix(const WireName& name, std::size_t first) {
    return WireName{{name.labels.begin() + static_cast<std::ptrdiff_t>(first), name.labels.end()}};
}

// True if the name has records or descendants with records.
bool exists(const RecordIndex::Reader& index, const DomainName& name) {
    return index.records_at(name) != nullptr || index.has_descendants(name);
}

Match lookup(const RecordIndex::Reader& index, const WireName& name) {
    if (name.is_root()) {
        // Every stored name lies below the root.
        return {index.size() > 0 ? Match::Kind::nodata : Match::Kind::nxdomain, nullptr};
    }
    // A name that is not a valid API name cannot hold records or have
    // descendants, but one of its ancestors may still lead to a wildcard.
    if (auto exact = name.to_domain_name()) {
        if (const auto* types = index.records_at(*exact)) {
            return {Match::Kind::found, types};
        }
        if (index.has_descendants(*exact)) {
            return {Match::Kind::nodata, nullptr};
        }
    }
    for (std::size_t first = 1; first < name.labels.size(); ++first) {
        auto encloser = suffix(name, first).to_domain_name();
        if (!encloser || !exists(index, *encloser)) {
            continue;
        }
        // The closest encloser: only its own wildcard can apply.
        auto wildcard = DomainName::parse("*." + encloser->str());
        if (wildcard) {
            if (const auto* types = index.records_at(*wildcard)) {
                return {Match::Kind::found, types};
            }
        }
        return {Match::Kind::nxdomain, nullptr};
    }
    return {Match::Kind::nxdomain, nullptr};
}

// Appends one record set named `owner`: equal data once, lowest TTL for all.
void append_set(std::vector<ResourceRecord>& out, const WireName& owner, const RecordIndex::RecordSet& set) {
    if (set.empty()) {
        return;
    }
    std::uint32_t ttl = set.front()->ttl;
    for (const Record* record : set) {
        ttl = std::min(ttl, record->ttl);
    }
    const std::size_t start = out.size();
    for (const Record* record : set) {
        const bool seen = std::any_of(out.begin() + static_cast<std::ptrdiff_t>(start), out.end(),
                                      [&](const ResourceRecord& rr) { return rr.data == record->data; });
        if (!seen) {
            out.push_back(ResourceRecord{owner, ttl, record->data});
        }
    }
}

// The lowercased text of a name, for detecting CNAME loops.
std::string loop_key(const WireName& name) {
    std::string key;
    for (const std::string& label : name.labels) {
        for (char c : label) {
            key += (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
        }
        key += '\0';
    }
    return key;
}

} // namespace

Answer answer_question(const RecordIndex::Reader& index, const WireName& qname, std::uint16_t qtype) {
    Answer answer;
    const bool follow_cnames = qtype != type_code(RecordType::CNAME) && qtype != qtype_any;

    WireName current = qname;
    std::set<std::string> visited{loop_key(current)};
    std::size_t cnames = 0;

    while (true) {
        const Match match = lookup(index, current);
        if (match.kind == Match::Kind::nxdomain) {
            answer.rcode = Rcode::nxdomain;
            return answer;
        }
        if (match.kind == Match::Kind::nodata) {
            return answer;
        }

        const auto& types = *match.types;
        if (follow_cnames) {
            if (auto it = types.find(RecordType::CNAME); it != types.end() && !it->second.empty()) {
                if (cnames == max_cname_chain) {
                    answer.rcode = Rcode::servfail;
                    return answer;
                }
                append_set(answer.records, current, it->second);
                ++cnames;
                // CNAME rules (spec §3.3) give every CNAME at a name the same target.
                current = WireName::from(std::get<CnameData>(it->second.front()->data).target);
                if (!visited.insert(loop_key(current)).second) {
                    answer.rcode = Rcode::servfail;
                    return answer;
                }
                continue;
            }
        }

        if (qtype == qtype_any) {
            for (const auto& [type, set] : types) {
                append_set(answer.records, current, set);
            }
        } else if (auto type = record_type_from_code(qtype)) {
            if (auto it = types.find(*type); it != types.end()) {
                append_set(answer.records, current, it->second);
            }
        }
        return answer;
    }
}

} // namespace microdns
