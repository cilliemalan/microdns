#pragma once

#include <expected>
#include <string>

#include <nlohmann/json.hpp>

#include "microdns/fault_set.hpp"

namespace microdns {

// Validates an API fault object (v4 spec §2.1, §2.3) and builds a Fault from
// it: a non-wildcard `name`, an `action` of "servfail" or "drop", and the
// optional `type` (a query log type name other than ANY; null means every
// type) and `owner` (null means none). `id` is accepted and ignored; any other
// field is an error. On failure returns a human-readable message.
std::expected<Fault, std::string> fault_from_json(const nlohmann::json& json);

// The API form of a fault, without `type` or `owner` when absent.
nlohmann::json fault_to_json(const Fault& fault);

} // namespace microdns
