#include "microdns/cache_json.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <span>
#include <string>
#include <utility>
#include <variant>

#include "microdns/dns_question.hpp"
#include "microdns/dns_record.hpp"
#include "microdns/query_log.hpp"
#include "microdns/query_log_buffer.hpp"
#include "microdns/record_json.hpp"
#include "microdns/wire_bytes.hpp"
#include "microdns/wire_name.hpp"

namespace microdns {

namespace {

using nlohmann::json;

// A name in RDATA that `/records` can hold as a target: valid and not a
// wildcard.
std::optional<DomainName> target_name(const WireName& name) {
    auto domain = name.to_domain_name();
    if (!domain || domain->is_wildcard()) {
        return std::nullopt;
    }
    return std::move(*domain);
}

// Like target_name, but the root stands for "none" (null MX, SRV ".").
std::optional<NullableName> nullable_name(const WireName& name) {
    if (name.is_root()) {
        return NullableName::null();
    }
    auto domain = target_name(name);
    if (!domain) {
        return std::nullopt;
    }
    return NullableName(std::move(*domain));
}

// A name that must fill the rest of the RDATA.
std::optional<WireName> trailing_name(ByteReader& reader) {
    auto name = decode_name(reader);
    if (!name || !reader.at_end()) {
        return std::nullopt;
    }
    return std::move(*name);
}

std::optional<RecordData> data_from_rdata(RecordType type, std::span<const std::uint8_t> rdata) {
    ByteReader reader(rdata);
    switch (type) {
    case RecordType::A: {
        if (rdata.size() != 4) {
            return std::nullopt;
        }
        std::array<std::uint8_t, 4> bytes{};
        std::copy(rdata.begin(), rdata.end(), bytes.begin());
        return RecordData(Ipv4Address(bytes));
    }
    case RecordType::AAAA: {
        if (rdata.size() != 16) {
            return std::nullopt;
        }
        std::array<std::uint8_t, 16> bytes{};
        std::copy(rdata.begin(), rdata.end(), bytes.begin());
        return RecordData(Ipv6Address(bytes));
    }
    case RecordType::CNAME:
    case RecordType::PTR: {
        auto wire = trailing_name(reader);
        auto target = wire ? target_name(*wire) : std::nullopt;
        if (!target) {
            return std::nullopt;
        }
        if (type == RecordType::CNAME) {
            return RecordData(CnameData{std::move(*target)});
        }
        return RecordData(PtrData{std::move(*target)});
    }
    case RecordType::MX: {
        auto preference = reader.u16();
        auto wire = preference ? trailing_name(reader) : std::nullopt;
        auto exchange = wire ? nullable_name(*wire) : std::nullopt;
        if (!exchange) {
            return std::nullopt;
        }
        return RecordData(MxData{*preference, std::move(*exchange)});
    }
    case RecordType::SRV: {
        auto priority = reader.u16();
        auto weight = reader.u16();
        auto port = reader.u16();
        if (!priority || !weight || !port) {
            return std::nullopt;
        }
        auto wire = trailing_name(reader);
        auto target = wire ? nullable_name(*wire) : std::nullopt;
        if (!target) {
            return std::nullopt;
        }
        return RecordData(SrvData{*priority, *weight, *port, std::move(*target)});
    }
    case RecordType::TLSA: {
        auto usage = reader.u8();
        auto selector = reader.u8();
        auto matching_type = reader.u8();
        if (!usage || !selector || !matching_type) {
            return std::nullopt;
        }
        auto data = TlsaAssociation::from_bytes(rdata.subspan(3));
        if (!data) {
            return std::nullopt;
        }
        return RecordData(TlsaData{*usage, *selector, *matching_type, std::move(*data)});
    }
    case RecordType::TXT: {
        if (rdata.empty()) {
            return std::nullopt;
        }
        std::string text;
        while (!reader.at_end()) {
            auto length = reader.u8();
            auto bytes = reader.bytes(*length);
            if (!bytes) {
                return std::nullopt;
            }
            text.append(bytes->begin(), bytes->end());
        }
        auto txt = TxtData::parse(text);
        if (!txt) {
            return std::nullopt;
        }
        return RecordData(std::move(*txt));
    }
    }
    return std::nullopt;
}

// The type code and RDATA of a relayed record, encoding stored data when
// the record holds a stored or synthesized type.
std::pair<std::uint16_t, std::vector<std::uint8_t>> type_and_rdata(const ResourceRecord& record) {
    if (const auto* opaque = std::get_if<OpaqueData>(&record.data)) {
        return {opaque->type, opaque->rdata};
    }
    ByteWriter writer;
    NameCompressor compressor; // nothing earlier in this buffer, so nothing compresses
    std::uint16_t type = type_soa;
    if (const auto* data = std::get_if<RecordData>(&record.data)) {
        type = type_code(record_type_of(*data));
        encode_rdata(writer, compressor, *data);
    } else {
        encode_rdata(writer, compressor, std::get<SoaData>(record.data));
    }
    return {type, writer.take()};
}

} // namespace

std::optional<Record> record_from_relayed(const ResourceRecord& record) {
    auto name = record.name.to_domain_name();
    if (!name) {
        return std::nullopt;
    }
    std::optional<RecordData> data;
    if (const auto* stored = std::get_if<RecordData>(&record.data)) {
        data = *stored;
    } else if (const auto* opaque = std::get_if<OpaqueData>(&record.data)) {
        auto type = record_type_from_code(opaque->type);
        if (opaque->rrclass != class_in || !type) {
            return std::nullopt;
        }
        data = data_from_rdata(*type, opaque->rdata);
    }
    if (!data) {
        return std::nullopt;
    }
    return Record{.id = {}, .name = std::move(*name), .ttl = record.ttl, .owner = std::nullopt,
                  .data = std::move(*data)};
}

std::string rfc3597_text(std::span<const std::uint8_t> rdata) {
    std::string text = std::format("\\# {}", rdata.size());
    if (!rdata.empty()) {
        text += ' ';
        for (std::uint8_t byte : rdata) {
            text += std::format("{:02X}", byte);
        }
    }
    return text;
}

json cached_record_to_json(const ResourceRecord& record) {
    if (auto stored = record_from_relayed(record)) {
        json out = record_to_json(*stored);
        out.erase("id");
        return out;
    }
    auto [type, rdata] = type_and_rdata(record);
    return json{
        {"name", query_log_name(record.name)},
        {"type", qtype_name(type)},
        {"ttl", record.ttl},
        {"data", rfc3597_text(rdata)},
    };
}

json cached_answer_to_json(const CachedAnswer& answer) {
    json records = json::array();
    for (const auto& record : answer.answers) {
        records.push_back(cached_record_to_json(record));
    }
    return json{
        {"name", answer.key.name},
        {"type", qtype_name(answer.key.type)},
        {"rcode", rcode_name(answer.rcode)},
        {"records", std::move(records)},
        {"ttl", answer.ttl},
        {"remaining", answer.remaining},
        {"cached", format_utc_millis(answer.cached)},
    };
}

} // namespace microdns
