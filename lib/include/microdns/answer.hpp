#pragma once

#include <cstdint>
#include <vector>

#include "microdns/dns_header.hpp"
#include "microdns/dns_message.hpp"
#include "microdns/record_index.hpp"
#include "microdns/wire_name.hpp"

namespace microdns {

// The answer section and RCODE for one question.
struct Answer {
    Rcode rcode = Rcode::noerror;
    std::vector<ResourceRecord> records;

    friend bool operator==(const Answer&, const Answer&) = default;
};

// Answers a question from the index (spec §4.3), as a pure function of the
// index contents:
//
// - An exact match uses the records at the name; an empty non-terminal is
//   NODATA; otherwise only `*.<closest encloser>` can match (RFC 4592), and
//   its records are named after the query name. No match is NXDOMAIN.
// - A CNAME at the matched name (unless `qtype` is CNAME or ANY) is added to
//   the answer and its target is answered in turn, for at most 8 CNAMEs. A
//   loop or a longer chain is SERVFAIL with the chain built so far. The
//   RCODE of a chain is that of its final target.
// - Otherwise the record set of `qtype` is returned (every record for ANY);
//   no such set, including types microdns does not store, is NODATA.
// - Each record set is shaped: records with equal data (under different
//   owners) appear once, all with the lowest TTL in the set.
//
// Records at the query name itself are named exactly as `qname` is spelled;
// records further along a CNAME chain are named after the CNAME targets.
Answer answer_question(const RecordIndex::Reader& index, const WireName& qname, std::uint16_t qtype);

// The most CNAME records followed in one answer.
inline constexpr std::size_t max_cname_chain = 8;

} // namespace microdns
