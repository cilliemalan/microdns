#include "microdns/record_json.hpp"

#include <array>
#include <cstdint>
#include <format>
#include <span>
#include <string_view>

namespace microdns {

namespace {

using nlohmann::json;

std::string_view type_name(const json& value) {
    if (value.is_number_integer()) {
        return "an integer";
    }
    if (value.is_number_float()) {
        return "a non-integer number";
    }
    if (value.is_string()) {
        return "a string";
    }
    if (value.is_boolean()) {
        return "a boolean";
    }
    if (value.is_null()) {
        return "null";
    }
    if (value.is_array()) {
        return "an array";
    }
    return "an object";
}

std::string wrong_type(std::string_view field, std::string_view expected, const json& value) {
    return std::format("field '{}' must be {}, not {}", field, expected, type_name(value));
}

std::expected<std::string, std::string> get_string(const json& object, std::string_view field) {
    auto it = object.find(field);
    if (it == object.end()) {
        return std::unexpected(std::format("missing field '{}'", field));
    }
    if (!it->is_string()) {
        return std::unexpected(wrong_type(field, "a string", *it));
    }
    return it->get<std::string>();
}

// Reads an integer field and checks it lies within [min, max].
std::expected<std::int64_t, std::string> get_integer(const json& value, std::string_view field,
                                                     std::int64_t min, std::int64_t max) {
    if (!value.is_number_integer()) {
        return std::unexpected(wrong_type(field, "an integer", value));
    }
    bool in_range = false;
    std::int64_t number = 0;
    if (value.is_number_unsigned()) {
        auto unsigned_number = value.get<std::uint64_t>();
        in_range = unsigned_number <= static_cast<std::uint64_t>(max);
        number = in_range ? static_cast<std::int64_t>(unsigned_number) : 0;
    } else {
        number = value.get<std::int64_t>();
        in_range = number >= min && number <= max;
    }
    if (!in_range) {
        return std::unexpected(std::format("field '{}' is out of range; it must be between {} and {}",
                                           field, min, max));
    }
    return number;
}

std::span<const std::string_view> type_fields(RecordType type) {
    static constexpr std::array<std::string_view, 1> address{"address"};
    static constexpr std::array<std::string_view, 1> target{"target"};
    static constexpr std::array<std::string_view, 2> mx{"preference", "exchange"};
    static constexpr std::array<std::string_view, 1> text{"text"};
    static constexpr std::array<std::string_view, 4> srv{"priority", "weight", "port", "target"};
    static constexpr std::array<std::string_view, 4> tlsa{"usage", "selector", "matching_type", "data"};
    switch (type) {
    case RecordType::A:
    case RecordType::AAAA:
        return address;
    case RecordType::CNAME:
    case RecordType::PTR:
        return target;
    case RecordType::SRV:
        return srv;
    case RecordType::TLSA:
        return tlsa;
    case RecordType::MX:
        return mx;
    case RecordType::TXT:
        return text;
    }
    return {};
}

bool is_common_field(std::string_view key) {
    return key == "id" || key == "name" || key == "type" || key == "ttl" || key == "owner";
}

template <typename T>
std::expected<RecordData, std::string> to_data(std::expected<T, std::string> parsed) {
    if (!parsed) {
        return std::unexpected(std::move(parsed.error()));
    }
    return RecordData(std::move(*parsed));
}

// Reads a required 16-bit unsigned integer field.
std::expected<std::uint16_t, std::string> get_u16(const json& object, std::string_view field) {
    auto it = object.find(field);
    if (it == object.end()) {
        return std::unexpected(std::format("missing field '{}'", field));
    }
    auto value = get_integer(*it, field, 0, 65535);
    if (!value) {
        return std::unexpected(value.error());
    }
    return static_cast<std::uint16_t>(*value);
}

// Reads a required 8-bit unsigned integer field.
std::expected<std::uint8_t, std::string> get_u8(const json& object, std::string_view field) {
    auto it = object.find(field);
    if (it == object.end()) {
        return std::unexpected(std::format("missing field '{}'", field));
    }
    auto value = get_integer(*it, field, 0, 255);
    if (!value) {
        return std::unexpected(value.error());
    }
    return static_cast<std::uint8_t>(*value);
}

// Reads the required 'target' field as a non-wildcard name.
std::expected<DomainName, std::string> get_target(const json& object) {
    auto text = get_string(object, "target");
    if (!text) {
        return std::unexpected(text.error());
    }
    auto target = DomainName::parse(*text, DomainName::Wildcard::forbidden);
    if (!target) {
        return std::unexpected(std::format("target: {}", target.error()));
    }
    return std::move(*target);
}

std::expected<RecordData, std::string> parse_data(const json& object, RecordType type) {
    switch (type) {
    case RecordType::A: {
        auto text = get_string(object, "address");
        if (!text) {
            return std::unexpected(text.error());
        }
        return to_data(Ipv4Address::parse(*text));
    }
    case RecordType::AAAA: {
        auto text = get_string(object, "address");
        if (!text) {
            return std::unexpected(text.error());
        }
        return to_data(Ipv6Address::parse(*text));
    }
    case RecordType::CNAME: {
        auto target = get_target(object);
        if (!target) {
            return std::unexpected(target.error());
        }
        return RecordData(CnameData{std::move(*target)});
    }
    case RecordType::PTR: {
        auto target = get_target(object);
        if (!target) {
            return std::unexpected(target.error());
        }
        return RecordData(PtrData{std::move(*target)});
    }
    case RecordType::SRV: {
        auto priority = get_u16(object, "priority");
        if (!priority) {
            return std::unexpected(priority.error());
        }
        auto weight = get_u16(object, "weight");
        if (!weight) {
            return std::unexpected(weight.error());
        }
        auto port = get_u16(object, "port");
        if (!port) {
            return std::unexpected(port.error());
        }
        auto text = get_string(object, "target");
        if (!text) {
            return std::unexpected(text.error());
        }
        auto target = SrvTarget::parse(*text);
        if (!target) {
            return std::unexpected(std::format("target: {}", target.error()));
        }
        return RecordData(SrvData{*priority, *weight, *port, std::move(*target)});
    }
    case RecordType::TLSA: {
        auto usage = get_u8(object, "usage");
        if (!usage) {
            return std::unexpected(usage.error());
        }
        auto selector = get_u8(object, "selector");
        if (!selector) {
            return std::unexpected(selector.error());
        }
        auto matching_type = get_u8(object, "matching_type");
        if (!matching_type) {
            return std::unexpected(matching_type.error());
        }
        auto text = get_string(object, "data");
        if (!text) {
            return std::unexpected(text.error());
        }
        auto data = TlsaAssociation::parse_hex(*text);
        if (!data) {
            return std::unexpected(std::move(data.error()));
        }
        return RecordData(TlsaData{*usage, *selector, *matching_type, std::move(*data)});
    }
    case RecordType::MX: {
        auto preference = get_u16(object, "preference");
        if (!preference) {
            return std::unexpected(preference.error());
        }
        auto text = get_string(object, "exchange");
        if (!text) {
            return std::unexpected(text.error());
        }
        auto exchange = MxExchange::parse(*text);
        if (!exchange) {
            return std::unexpected(std::format("exchange: {}", exchange.error()));
        }
        return RecordData(MxData{*preference, std::move(*exchange)});
    }
    case RecordType::TXT: {
        auto text = get_string(object, "text");
        if (!text) {
            return std::unexpected(text.error());
        }
        return to_data(TxtData::parse(*text));
    }
    }
    return std::unexpected("unsupported record type");
}

} // namespace

std::expected<Record, std::string> record_from_json(const json& object) {
    if (!object.is_object()) {
        return std::unexpected(std::format("a record must be a JSON object, not {}", type_name(object)));
    }

    auto type_text = get_string(object, "type");
    if (!type_text) {
        return std::unexpected(type_text.error());
    }
    auto type = parse_record_type(*type_text);
    if (!type) {
        return std::unexpected(type.error());
    }

    auto fields = type_fields(*type);
    for (const auto& [key, value] : object.items()) {
        if (is_common_field(key)) {
            continue;
        }
        bool known = false;
        for (auto field : fields) {
            known = known || field == key;
        }
        if (!known) {
            return std::unexpected(
                std::format("unexpected field '{}' for a {} record", key, to_string(*type)));
        }
    }

    auto name_text = get_string(object, "name");
    if (!name_text) {
        return std::unexpected(name_text.error());
    }
    auto name = DomainName::parse(*name_text);
    if (!name) {
        return std::unexpected(std::format("name: {}", name.error()));
    }

    std::uint32_t ttl = 0;
    if (auto it = object.find("ttl"); it != object.end()) {
        auto value = get_integer(*it, "ttl", 0, max_ttl);
        if (!value) {
            return std::unexpected(value.error());
        }
        ttl = static_cast<std::uint32_t>(*value);
    }

    std::optional<Owner> owner;
    if (auto it = object.find("owner"); it != object.end() && !it->is_null()) {
        if (!it->is_string()) {
            return std::unexpected(wrong_type("owner", "a string or null", *it));
        }
        auto parsed = Owner::parse(it->get<std::string>());
        if (!parsed) {
            return std::unexpected(parsed.error());
        }
        owner = std::move(*parsed);
    }

    auto data = parse_data(object, *type);
    if (!data) {
        return std::unexpected(data.error());
    }

    return Record{.id = {}, .name = std::move(*name), .ttl = ttl, .owner = std::move(owner),
                  .data = std::move(*data)};
}

json record_to_json(const Record& record) {
    json out = {
        {"id", record.id},
        {"name", record.name.str()},
        {"type", to_string(record.type())},
        {"ttl", record.ttl},
    };
    if (record.owner) {
        out["owner"] = record.owner->str();
    }
    struct Visitor {
        json& out;
        void operator()(const Ipv4Address& a) const { out["address"] = a.str(); }
        void operator()(const Ipv6Address& a) const { out["address"] = a.str(); }
        void operator()(const CnameData& c) const { out["target"] = c.target.str(); }
        void operator()(const MxData& mx) const {
            out["preference"] = mx.preference;
            out["exchange"] = mx.exchange.str();
        }
        void operator()(const TxtData& t) const { out["text"] = t.text(); }
        void operator()(const SrvData& srv) const {
            out["priority"] = srv.priority;
            out["weight"] = srv.weight;
            out["port"] = srv.port;
            out["target"] = srv.target.str();
        }
        void operator()(const PtrData& p) const { out["target"] = p.target.str(); }
        void operator()(const TlsaData& t) const {
            out["usage"] = t.usage;
            out["selector"] = t.selector;
            out["matching_type"] = t.matching_type;
            out["data"] = t.data.hex();
        }
    };
    std::visit(Visitor{out}, record.data);
    return out;
}

} // namespace microdns
