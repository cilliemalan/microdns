#pragma once

#include <optional>

#include <nlohmann/json.hpp>

#include "microdns/cache.hpp"
#include "microdns/dns_message.hpp"
#include "microdns/record.hpp"

namespace microdns {

// The stored-type form of a relayed record (v3 spec §3.4): a Record without
// id or owner when the record is class IN, of a type microdns supports, its
// owner name is a valid API name, and `/records` fields can express its
// RDATA exactly (well-formed, names valid and not wildcards, TXT valid
// UTF-8 of at most 4096 bytes). nullopt otherwise.
std::optional<Record> record_from_relayed(const ResourceRecord& record);

// RFC 3597 §5 generic RDATA text: "\# <length> <hex>", e.g. "\# 4 0A000001";
// "\# 0" for empty RDATA.
std::string rfc3597_text(std::span<const std::uint8_t> rdata);

// A record of a cached answer as the cache API lists it (v3 spec §3.4): the
// `/records` fields without `id` and `owner` when record_from_relayed
// succeeds, otherwise {"name", "type", "ttl", "data"} with the RFC 3597
// text. The TTL is the one the upstream sent.
nlohmann::json cached_record_to_json(const ResourceRecord& record);

// A cached answer as GET /cache lists it (v3 spec §3.4).
nlohmann::json cached_answer_to_json(const CachedAnswer& answer);

} // namespace microdns
