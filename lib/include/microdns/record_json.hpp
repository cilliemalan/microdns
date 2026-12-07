#pragma once

#include <expected>
#include <string>

#include <nlohmann/json.hpp>

#include "microdns/record.hpp"

namespace microdns {

// Validates an API record object (spec §3.1) and builds a Record from it.
// Exactly the fields for the record's type must be present, alongside `name`,
// `type` and the optional `ttl` and `owner`; `id` is accepted and ignored. A
// `null` owner means no owner. On failure returns a human-readable message.
std::expected<Record, std::string> record_from_json(const nlohmann::json& json);

// The API representation of a record: lowercase names, uppercase type,
// canonical IPv6, joined TXT, and no `owner` field when there is no owner.
nlohmann::json record_to_json(const Record& record);

} // namespace microdns
