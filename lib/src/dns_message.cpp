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

// Copies RDATA of `type` from `reader` (positioned at its start, `length`
// bytes long) with any compressible names expanded.
std::expected<std::vector<std::uint8_t>, std::string> expand_rdata(ByteReader& reader, std::uint16_t type,
                                                                   std::uint16_t length) {
    // Each entry: a name, or a run of fixed bytes.
    enum class Part { name, u16, fixed20 };
    std::vector<Part> layout;
    switch (type) {
    case 2: case 3: case 4: case 5: case 7: case 8: case 9: case 12: // NS MD MF CNAME MB MG MR PTR
        layout = {Part::name};
        break;
    case 6: // SOA
        layout = {Part::name, Part::name, Part::fixed20};
        break;
    case 14: // MINFO
        layout = {Part::name, Part::name};
        break;
    case 15: // MX
        layout = {Part::u16, Part::name};
        break;
    default: {
        auto bytes = reader.bytes(length);
        if (!bytes) {
            return std::unexpected("resource record is truncated");
        }
        return std::vector<std::uint8_t>(bytes->begin(), bytes->end());
    }
    }
    const std::size_t end = reader.position() + length;
    if (length > reader.remaining()) {
        return std::unexpected("resource record is truncated");
    }
    ByteWriter writer;
    for (const Part part : layout) {
        if (part == Part::name) {
            auto name = decode_name(reader);
            if (!name) {
                return std::unexpected("RDATA: " + name.error());
            }
            encode_uncompressed(writer, *name);
            continue;
        }
        auto bytes = reader.bytes(part == Part::u16 ? 2 : 20);
        if (!bytes) {
            return std::unexpected("resource record is truncated");
        }
        writer.bytes(*bytes);
    }
    if (reader.position() != end) {
        return std::unexpected("RDATA length does not match its contents");
    }
    return writer.take();
}

} // namespace

std::vector<std::uint8_t> encode_query(std::uint16_t id, const Question& question, bool rd, bool edns) {
    Header header;
    header.id = id;
    header.rd = rd;
    header.qdcount = 1;
    header.arcount = edns ? 1 : 0;
    ByteWriter writer;
    NameCompressor compressor;
    encode_header(writer, header);
    encode_question(writer, compressor, question);
    if (edns) {
        encode_opt(writer, Rcode::noerror);
    }
    return writer.take();
}

namespace {

// Reads one record with its RDATA expanded (see expand_rdata).
std::expected<ResourceRecord, std::string> read_full_record(ByteReader& reader) {
    auto name = decode_name(reader);
    if (!name) {
        return std::unexpected(std::move(name.error()));
    }
    auto type = reader.u16();
    auto rrclass = reader.u16();
    auto ttl = reader.u32();
    auto rdlength = reader.u16();
    if (!type || !rrclass || !ttl || !rdlength) {
        return std::unexpected("resource record is truncated");
    }
    auto rdata = expand_rdata(reader, *type, *rdlength);
    if (!rdata) {
        return std::unexpected(std::move(rdata.error()));
    }
    return ResourceRecord{std::move(*name), *ttl, OpaqueData{*type, *rrclass, std::move(*rdata)}};
}

std::expected<void, std::string> read_records(ByteReader& reader, unsigned count,
                                              std::vector<ResourceRecord>& records) {
    records.reserve(count);
    for (unsigned i = 0; i < count; ++i) {
        auto record = read_full_record(reader);
        if (!record) {
            return std::unexpected(std::move(record.error()));
        }
        records.push_back(std::move(*record));
    }
    return {};
}

std::expected<void, std::string> skip_questions(ByteReader& reader, unsigned count) {
    for (unsigned i = 0; i < count; ++i) {
        if (auto question = decode_question(reader); !question) {
            return std::unexpected("question: " + question.error());
        }
    }
    return {};
}

} // namespace

std::expected<UpstreamAnswer, std::string> decode_answers(std::span<const std::uint8_t> reply) {
    ByteReader reader(reply);
    const auto header = decode_header(reader);
    if (!header) {
        return std::unexpected("header is truncated");
    }
    UpstreamAnswer answer{*header, {}};
    if (auto skipped = skip_questions(reader, header->qdcount); !skipped) {
        return std::unexpected(std::move(skipped.error()));
    }
    if (auto read = read_records(reader, header->ancount, answer.records); !read) {
        return std::unexpected(std::move(read.error()));
    }
    return answer;
}

std::expected<UpstreamReply, std::string> decode_reply(std::span<const std::uint8_t> reply) {
    ByteReader reader(reply);
    const auto header = decode_header(reader);
    if (!header) {
        return std::unexpected("header is truncated");
    }
    UpstreamReply decoded;
    decoded.header = *header;
    if (auto skipped = skip_questions(reader, header->qdcount); !skipped) {
        return std::unexpected(std::move(skipped.error()));
    }
    const std::size_t sections_start = reader.position();
    if (auto read = read_records(reader, header->ancount, decoded.answers); !read) {
        return std::unexpected("answer: " + read.error());
    }
    if (auto read = read_records(reader, header->nscount, decoded.authority); !read) {
        return std::unexpected("authority: " + read.error());
    }
    decoded.sections_size = reader.position() - sections_start;
    std::uint16_t extended = 0;
    bool seen_opt = false;
    for (unsigned i = 0; i < header->arcount; ++i) {
        auto record = read_record(reader);
        if (!record) {
            return std::unexpected("additional: " + record.error());
        }
        if (record->type != type_opt) {
            continue;
        }
        if (seen_opt) {
            return std::unexpected("more than one OPT record");
        }
        seen_opt = true;
        extended = Edns::from_fields(record->rrclass, record->ttl).extended_rcode;
    }
    decoded.rcode = static_cast<Rcode>(static_cast<std::uint16_t>((extended << 4) | header->rcode));
    return decoded;
}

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
