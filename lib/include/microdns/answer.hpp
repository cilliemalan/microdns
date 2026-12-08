#pragma once

#include <cstdint>
#include <vector>

#include "microdns/dns_header.hpp"
#include "microdns/dns_message.hpp"
#include "microdns/record_index.hpp"
#include "microdns/wire_name.hpp"
#include "microdns/zone_set.hpp"

namespace microdns {

// The answer and authority sections and RCODE for one question.
struct Answer {
    Rcode rcode = Rcode::noerror;
    std::vector<ResourceRecord> records;
    std::vector<ResourceRecord> authority;

    friend bool operator==(const Answer&, const Answer&) = default;
};

// Answers a question from the index and the zones (spec §4.3, v2 spec §4.4
// and §5), as a pure function of their contents:
//
// - An exact match uses the records at the name; an empty non-terminal or a
//   zone's own name without records is NODATA; otherwise only
//   `*.<closest encloser>` can match (RFC 4592), where a zone's own name
//   counts as existing, and its records are named after the query name. No
//   match is NXDOMAIN.
// - A CNAME at the matched name (unless `qtype` is CNAME or ANY) is added to
//   the answer and its target is answered in turn, for at most 8 CNAMEs. A
//   loop or a longer chain is SERVFAIL with the chain built so far. The
//   RCODE of a chain is that of its final target.
// - Otherwise the record set of `qtype` is returned (every record for ANY);
//   no such set, including types microdns does not store, is NODATA.
// - Each record set is shaped: records with equal data (under different
//   owners) appear once, all with the lowest TTL in the set.
//
// - At a zone's own name, an SOA query is answered with the zone's
//   synthesized SOA (without following a CNAME there), and an ANY query
//   includes it after the stored records.
// - A negative answer (NXDOMAIN, or NODATA: nothing matched at the final
//   name) for a name inside a zone carries the enclosing zone's SOA in the
//   authority section. After a CNAME chain that is the zone of the final
//   target. Outside every zone the authority section stays empty, as in v1.
//
// Records at the query name itself are named exactly as `qname` is spelled;
// records further along a CNAME chain are named after the CNAME targets. An
// authority SOA is named after its zone.
Answer answer_question(const RecordIndex::Reader& index, const ZoneSet& zones, const WireName& qname,
                       std::uint16_t qtype);

// The synthesized SOA of a zone (v2 spec §4.4): MNAME `ns.<zone>`, RNAME
// `hostmaster.<zone>`, SERIAL 1, REFRESH 3600, RETRY 600, EXPIRE 86400,
// MINIMUM 0. When prefixing a label would make a name longer than 255 wire
// bytes, the zone name itself is used instead.
SoaData zone_soa(const DomainName& zone);

// The TTL of a synthesized SOA.
inline constexpr std::uint32_t soa_ttl = 0;

// The most CNAME records followed in one answer.
inline constexpr std::size_t max_cname_chain = 8;

} // namespace microdns
