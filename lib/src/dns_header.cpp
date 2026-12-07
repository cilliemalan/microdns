#include "microdns/dns_header.hpp"

namespace microdns {

namespace {

constexpr std::uint16_t qr_bit = 0x8000;
constexpr std::uint16_t aa_bit = 0x0400;
constexpr std::uint16_t tc_bit = 0x0200;
constexpr std::uint16_t rd_bit = 0x0100;
constexpr std::uint16_t ra_bit = 0x0080;
constexpr std::uint16_t z_bit = 0x0040;
constexpr std::uint16_t ad_bit = 0x0020;
constexpr std::uint16_t cd_bit = 0x0010;

} // namespace

std::optional<Header> decode_header(ByteReader& reader) {
    if (reader.remaining() < Header::size) {
        return std::nullopt;
    }
    Header header;
    header.id = *reader.u16();
    std::uint16_t flags = *reader.u16();
    header.qr = (flags & qr_bit) != 0;
    header.opcode = static_cast<Opcode>((flags >> 11) & 0x0f);
    header.aa = (flags & aa_bit) != 0;
    header.tc = (flags & tc_bit) != 0;
    header.rd = (flags & rd_bit) != 0;
    header.ra = (flags & ra_bit) != 0;
    header.z = (flags & z_bit) != 0;
    header.ad = (flags & ad_bit) != 0;
    header.cd = (flags & cd_bit) != 0;
    header.rcode = static_cast<std::uint8_t>(flags & 0x0f);
    header.qdcount = *reader.u16();
    header.ancount = *reader.u16();
    header.nscount = *reader.u16();
    header.arcount = *reader.u16();
    return header;
}

void encode_header(ByteWriter& writer, const Header& header) {
    std::uint16_t flags = 0;
    if (header.qr) flags |= qr_bit;
    flags |= static_cast<std::uint16_t>((static_cast<std::uint16_t>(header.opcode) & 0x0f) << 11);
    if (header.aa) flags |= aa_bit;
    if (header.tc) flags |= tc_bit;
    if (header.rd) flags |= rd_bit;
    if (header.ra) flags |= ra_bit;
    if (header.z) flags |= z_bit;
    if (header.ad) flags |= ad_bit;
    if (header.cd) flags |= cd_bit;
    flags |= static_cast<std::uint16_t>(header.rcode & 0x0f);

    writer.u16(header.id);
    writer.u16(flags);
    writer.u16(header.qdcount);
    writer.u16(header.ancount);
    writer.u16(header.nscount);
    writer.u16(header.arcount);
}

} // namespace microdns
