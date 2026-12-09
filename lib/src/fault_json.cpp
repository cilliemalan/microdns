#include "microdns/fault_json.hpp"

#include <format>

#include "microdns/dns_question.hpp"
#include "microdns/query_log.hpp"

namespace microdns {

namespace {

using nlohmann::json;

// The value of an optional string field: absent or null is nullopt.
std::expected<std::optional<std::string>, std::string> optional_string(const json& object,
                                                                       std::string_view field) {
    auto it = object.find(field);
    if (it == object.end() || it->is_null()) {
        return std::nullopt;
    }
    if (!it->is_string()) {
        return std::unexpected(std::format("field '{}' must be a string or null", field));
    }
    return it->get<std::string>();
}

} // namespace

std::expected<Fault, std::string> fault_from_json(const json& object) {
    if (!object.is_object()) {
        return std::unexpected(std::string("a fault must be a JSON object"));
    }
    for (const auto& [key, value] : object.items()) {
        if (key != "id" && key != "name" && key != "type" && key != "action" && key != "owner") {
            return std::unexpected(std::format("unexpected field '{}' for a fault", key));
        }
    }

    auto name_it = object.find("name");
    if (name_it == object.end()) {
        return std::unexpected(std::string("missing field 'name'"));
    }
    if (!name_it->is_string()) {
        return std::unexpected(std::string("field 'name' must be a string"));
    }
    auto name = DomainName::parse(name_it->get<std::string>(), DomainName::Wildcard::forbidden);
    if (!name) {
        return std::unexpected(std::format("name: {}", name.error()));
    }
    Fault fault{.id = {}, .name = std::move(*name), .type = {}, .action = FaultAction::servfail, .owner = {}};

    auto action_it = object.find("action");
    if (action_it == object.end()) {
        return std::unexpected(std::string("missing field 'action'"));
    }
    if (!action_it->is_string()) {
        return std::unexpected(std::string("field 'action' must be a string"));
    }
    auto action = parse_fault_action(action_it->get<std::string>());
    if (!action) {
        return std::unexpected(std::format("action: must be 'servfail' or 'drop', not '{}'",
                                           action_it->get<std::string>()));
    }
    fault.action = *action;

    auto type_text = optional_string(object, "type");
    if (!type_text) {
        return std::unexpected(type_text.error());
    }
    if (*type_text) {
        auto type = qtype_from_name(**type_text);
        if (!type) {
            return std::unexpected(std::format("type: unknown type '{}'", **type_text));
        }
        if (*type == qtype_any) {
            return std::unexpected(std::string("type: ANY is not allowed; leave 'type' out to match every type"));
        }
        fault.type = *type;
    }

    auto owner_text = optional_string(object, "owner");
    if (!owner_text) {
        return std::unexpected(owner_text.error());
    }
    if (*owner_text) {
        auto owner = Owner::parse(**owner_text);
        if (!owner) {
            return std::unexpected(owner.error());
        }
        fault.owner = std::move(*owner);
    }
    return fault;
}

json fault_to_json(const Fault& fault) {
    json out = {{"id", fault.id}, {"name", fault.name.str()}};
    if (fault.type) {
        out["type"] = qtype_name(*fault.type);
    }
    out["action"] = to_string(fault.action);
    if (fault.owner) {
        out["owner"] = fault.owner->str();
    }
    return out;
}

} // namespace microdns
