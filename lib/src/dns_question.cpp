#include "microdns/dns_question.hpp"

namespace microdns {

std::expected<Question, std::string> decode_question(ByteReader& reader) {
    auto name = decode_name(reader);
    if (!name) {
        return std::unexpected(std::move(name.error()));
    }
    auto type = reader.u16();
    auto qclass = reader.u16();
    if (!type || !qclass) {
        return std::unexpected("question is truncated");
    }
    return Question{std::move(*name), *type, *qclass};
}

void encode_question(ByteWriter& writer, NameCompressor& compressor, const Question& question) {
    compressor.encode(writer, question.name);
    writer.u16(question.type);
    writer.u16(question.qclass);
}

} // namespace microdns
