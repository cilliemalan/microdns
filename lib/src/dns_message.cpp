#include "microdns/dns_message.hpp"

#include <string>
#include <utility>

#include "microdns/dns_record.hpp"

namespace microdns {

namespace {

struct RawRecord {
    WireName name;
    std::uint16_t type = 0;
    std::uint16_t rrclass = 0;
    std::uint32_t ttl = 0;
};

// Reads one resource record, skipping its RDATA.
std::expected<RawRecord, std::string> read_record(ByteReader& reader) {
    auto name = decode_name(reader);
    if (!name) {
        return std::unexpected(std::move(name.error()));
    }
    auto type = reader.u16();
    auto rrclass = reader.u16();
    auto ttl = reader.u32();
    auto rdlength = reader.u16();
    if (!type || !rrclass || !ttl || !rdlength || !reader.skip(*rdlength)) {
        return std::unexpected("resource record is truncated");
    }
    return RawRecord{std::move(*name), *type, *rrclass, *ttl};
}

std::vector<std::uint8_t> encode(const Response& response, bool truncated) {
    const bool with_opt = response.edns || static_cast<std::uint16_t>(response.rcode) > 0x0f;
    const auto answers = truncated ? std::size_t{0} : response.answers.size();
    const auto authority = truncated ? std::size_t{0} : response.authority.size();

    Header header;
    header.id = response.id;
    header.qr = true;
    header.opcode = response.opcode;
    header.aa = response.aa;
    header.tc = truncated;
    header.rd = response.rd;
    header.ra = response.ra;
    header.rcode = static_cast<std::uint8_t>(static_cast<std::uint16_t>(response.rcode) & 0x0f);
    header.qdcount = response.question ? 1 : 0;
    header.ancount = static_cast<std::uint16_t>(answers);
    header.nscount = static_cast<std::uint16_t>(authority);
    header.arcount = with_opt ? 1 : 0;

    ByteWriter writer;
    NameCompressor compressor;
    encode_header(writer, header);
    if (response.question) {
        encode_question(writer, compressor, *response.question);
    }
    for (std::size_t i = 0; i < answers; ++i) {
        const ResourceRecord& record = response.answers[i];
        encode_resource_record(writer, compressor, record.name, record.ttl, record.data);
    }
    for (std::size_t i = 0; i < authority; ++i) {
        const ResourceRecord& record = response.authority[i];
        encode_resource_record(writer, compressor, record.name, record.ttl, record.data);
    }
    if (with_opt) {
        encode_opt(writer, response.rcode);
    }
    return writer.take();
}

} // namespace

ParsedQuery parse_query(std::span<const std::uint8_t> packet) {
    ByteReader reader(packet);
    auto header = decode_header(reader);
    if (!header || header->qr) {
        return DropPacket{};
    }
    auto formerr = [&](std::optional<Question> question, std::string reason) {
        return FormatError{*header, std::move(question), std::move(reason)};
    };

    if (header->qdcount != 1) {
        return formerr(std::nullopt, "QDCOUNT is " + std::to_string(header->qdcount) + ", not 1");
    }
    auto question = decode_question(reader);
    if (!question) {
        return formerr(std::nullopt, "question: " + question.error());
    }

    const unsigned skipped = unsigned{header->ancount} + header->nscount;
    for (unsigned i = 0; i < skipped; ++i) {
        auto record = read_record(reader);
        if (!record) {
            return formerr(std::move(*question), record.error());
        }
    }

    std::optional<Edns> edns;
    for (unsigned i = 0; i < header->arcount; ++i) {
        auto record = read_record(reader);
        if (!record) {
            return formerr(std::move(*question), record.error());
        }
        if (record->type != type_opt) {
            continue;
        }
        if (edns) {
            return formerr(std::move(*question), "more than one OPT record");
        }
        if (!record->name.is_root()) {
            return formerr(std::move(*question), "OPT record owner is not the root");
        }
        edns = Edns::from_fields(record->rrclass, record->ttl);
    }

    return Query{*header, std::move(*question), edns};
}

std::vector<std::uint8_t> encode_response(const Response& response, std::size_t size_limit) {
    auto message = encode(response, false);
    if (message.size() > size_limit) {
        message = encode(response, true);
    }
    return message;
}

} // namespace microdns
