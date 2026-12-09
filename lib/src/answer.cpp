#include "microdns/answer.hpp"

#include <algorithm>
#include <optional>
#include <set>
#include <string>

#include "microdns/dns_question.hpp"
#include "microdns/dns_record.hpp"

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

// True if the name is a zone's own name.
bool is_zone(const ZoneSet& zones, const WireName& name) {
    if (zones.empty() || name.is_root()) {
        return false;
    }
    auto domain = name.to_domain_name();
    return domain && zones.find(*domain).has_value();
}

// The closest zone at or above the name, or nullopt outside every zone.
std::optional<DomainName> enclosing_zone(const ZoneSet& zones, const WireName& name) {
    if (zones.empty()) {
        return std::nullopt;
    }
    for (std::size_t first = 0; first < name.labels.size(); ++first) {
        auto domain = suffix(name, first).to_domain_name();
        if (domain && zones.find(*domain)) {
            return std::move(*domain);
        }
    }
    return std::nullopt;
}

// `<label>.<zone>`, or the zone itself when that would be too long.
WireName prefixed(const std::string& label, const DomainName& zone) {
    WireName name = WireName::from(zone);
    if (name.wire_length() + 1 + label.size() > WireName::max_wire_length) {
        return name;
    }
    name.labels.insert(name.labels.begin(), label);
    return name;
}

Match lookup(const RecordIndex::Reader& index, const ZoneSet& zones, const WireName& name) {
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
        if (index.has_descendants(*exact) || (!zones.empty() && zones.find(*exact))) {
            return {Match::Kind::nodata, nullptr};
        }
    }
    for (std::size_t first = 1; first < name.labels.size(); ++first) {
        auto encloser = suffix(name, first).to_domain_name();
        if (!encloser || (!exists(index, *encloser) && (zones.empty() || !zones.find(*encloser)))) {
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

// Appends one record set at `name`: equal data once, lowest TTL for all.
void append_set(std::vector<ResourceRecord>& out, const WireName& name, const RecordIndex::RecordSet& set) {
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
                                      [&](const ResourceRecord& rr) {
                                          const auto* data = std::get_if<RecordData>(&rr.data);
                                          return data && *data == record->data;
                                      });
        if (!seen) {
            out.push_back(ResourceRecord{name, ttl, record->data});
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

SoaData zone_soa(const DomainName& zone) {
    return SoaData{.mname = prefixed("ns", zone),
                   .rname = prefixed("hostmaster", zone),
                   .serial = 1,
                   .refresh = 3600,
                   .retry = 600,
                   .expire = 86400,
                   .minimum = 0};
}

Answer answer_question(const RecordIndex::Reader& index, const ZoneSet& zones, const WireName& qname,
                       std::uint16_t qtype) {
    return decide_question(index, zones, qname, qtype, false).answer;
}

Decision decide_question(const RecordIndex::Reader& index, const ZoneSet& zones, const WireName& qname,
                         std::uint16_t qtype, bool forwarding) {
    Decision decision;
    Answer& answer = decision.answer;
    const bool follow_cnames = qtype != type_code(RecordType::CNAME) && qtype != qtype_any;

    WireName current = qname;
    std::set<std::string> visited{loop_key(current)};
    std::size_t cnames = 0;

    // A negative answer at `current`: the enclosing zone's SOA, if any.
    auto negative = [&] {
        if (auto zone = enclosing_zone(zones, current)) {
            answer.authority.push_back(ResourceRecord{WireName::from(*zone), soa_ttl, zone_soa(*zone)});
        }
    };
    // The zone's SOA in the answer, named as `current` is spelled.
    auto apex_soa = [&] {
        answer.records.push_back(ResourceRecord{current, soa_ttl, zone_soa(*current.to_domain_name())});
    };

    while (true) {
        const Match match = lookup(index, zones, current);
        // An empty non-terminal outside every zone (the root included) is
        // forwarded like a missing name, so a local record never hides the
        // real name above it, such as `com DS` or `. DNSKEY` (v4 spec §4).
        const bool outside = forwarding && !enclosing_zone(zones, current);
        if (match.kind == Match::Kind::nxdomain || (outside && match.kind == Match::Kind::nodata)) {
            if (outside) {
                decision.kind = cnames == 0 ? Decision::Kind::forward : Decision::Kind::forward_target;
                decision.target = std::move(current);
                return decision;
            }
            answer.rcode = Rcode::nxdomain;
            negative();
            return decision;
        }
        const bool apex = is_zone(zones, current);
        if (apex && qtype == type_soa) {
            apex_soa();
            return decision;
        }
        if (match.kind == Match::Kind::nodata) {
            if (apex && qtype == qtype_any) {
                apex_soa();
                return decision;
            }
            negative();
            return decision;
        }

        const auto& types = *match.types;
        if (follow_cnames) {
            if (auto it = types.find(RecordType::CNAME); it != types.end() && !it->second.empty()) {
                if (cnames == max_cname_chain) {
                    answer.rcode = Rcode::servfail;
                    return decision;
                }
                append_set(answer.records, current, it->second);
                ++cnames;
                // CNAME rules (spec §3.3) give every CNAME at a name the same target.
                current = WireName::from(std::get<CnameData>(it->second.front()->data).target);
                if (!visited.insert(loop_key(current)).second) {
                    answer.rcode = Rcode::servfail;
                    return decision;
                }
                continue;
            }
        }

        const std::size_t before = answer.records.size();
        if (qtype == qtype_any) {
            for (const auto& [type, set] : types) {
                append_set(answer.records, current, set);
            }
            if (apex) {
                apex_soa();
            }
        } else if (auto type = record_type_from_code(qtype)) {
            if (auto it = types.find(*type); it != types.end()) {
                append_set(answer.records, current, it->second);
            }
        }
        if (answer.records.size() == before) {
            negative();
        }
        return decision;
    }
}

} // namespace microdns
