#include "microdns/dns_record.hpp"

#include <algorithm>
#include <span>
#include <string>
#include <type_traits>
#include <variant>

#include "microdns/dns_question.hpp"

namespace microdns {

namespace {

struct RdataEncoder {
    ByteWriter& writer;
    NameCompressor& compressor;

    void operator()(const Ipv4Address& address) const { writer.bytes(address.bytes()); }

    void operator()(const Ipv6Address& address) const { writer.bytes(address.bytes()); }

    void operator()(const CnameData& cname) const { compressor.encode(writer, cname.target); }

    void operator()(const MxData& mx) const {
        writer.u16(mx.preference);
        if (mx.exchange.is_null()) {
            compressor.encode(writer, WireName{});
        } else {
            compressor.encode(writer, mx.exchange.name());
        }
    }

    // RFC 2782: the target is never compressed.
    void operator()(const SrvData& srv) const {
        writer.u16(srv.priority);
        writer.u16(srv.weight);
        writer.u16(srv.port);
        encode_uncompressed(writer, srv.target.is_null() ? WireName{} : WireName::from(srv.target.name()));
    }

    void operator()(const PtrData& ptr) const { compressor.encode(writer, ptr.target); }

    // RFC 6698 §2.1: three one-byte fields, then the association data.
    void operator()(const TlsaData& tlsa) const {
        writer.u8(tlsa.usage);
        writer.u8(tlsa.selector);
        writer.u8(tlsa.matching_type);
        writer.bytes(tlsa.data.bytes());
    }

    void operator()(const TxtData& txt) const {
        const std::string& text = txt.text();
        std::size_t pos = 0;
        do {
            const std::size_t length = std::min(max_character_string, text.size() - pos);
            writer.u8(static_cast<std::uint8_t>(length));
            writer.bytes(std::span(reinterpret_cast<const std::uint8_t*>(text.data() + pos), length));
            pos += length;
        } while (pos < text.size());
    }
};

} // namespace

void encode_rdata(ByteWriter& writer, NameCompressor& compressor, const RecordData& data) {
    std::visit(RdataEncoder{writer, compressor}, data);
}

void encode_rdata(ByteWriter& writer, NameCompressor& compressor, const SoaData& data) {
    compressor.encode(writer, data.mname);
    compressor.encode(writer, data.rname);
    writer.u32(data.serial);
    writer.u32(data.refresh);
    writer.u32(data.retry);
    writer.u32(data.expire);
    writer.u32(data.minimum);
}

void encode_rdata(ByteWriter& writer, NameCompressor&, const OpaqueData& data) {
    writer.bytes(data.rdata);
}

void encode_resource_record(ByteWriter& writer, NameCompressor& compressor, const WireName& name,
                            std::uint32_t ttl, const ResponseData& data) {
    compressor.encode(writer, name);
    std::uint16_t type = 0;
    std::uint16_t rrclass = class_in;
    std::visit(
        [&](const auto& d) {
            using T = std::decay_t<decltype(d)>;
            if constexpr (std::is_same_v<T, SoaData>) {
                type = type_soa;
            } else if constexpr (std::is_same_v<T, OpaqueData>) {
                type = d.type;
                rrclass = d.rrclass;
            } else {
                type = type_code(record_type_of(d));
            }
        },
        data);
    writer.u16(type);
    writer.u16(rrclass);
    writer.u32(ttl);
    const std::size_t length_offset = writer.size();
    writer.u16(0);
    std::visit([&](const auto& d) { encode_rdata(writer, compressor, d); }, data);
    writer.patch_u16(length_offset, static_cast<std::uint16_t>(writer.size() - length_offset - 2));
}

} // namespace microdns
