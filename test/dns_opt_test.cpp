#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <vector>

#include "microdns/dns_opt.hpp"

using microdns::ByteWriter;
using microdns::Edns;
using microdns::Rcode;

using Bytes = std::vector<std::uint8_t>;

TEST(DnsOpt, SplitsClassAndTtlIntoEdnsFields) {
    const Edns edns = Edns::from_fields(4096, 0x01028000);
    EXPECT_EQ(edns.udp_payload_size, 4096);
    EXPECT_EQ(edns.extended_rcode, 1);
    EXPECT_EQ(edns.version, 2);
    EXPECT_TRUE(edns.dnssec_ok);

    const Edns plain = Edns::from_fields(1232, 0);
    EXPECT_EQ(plain.version, 0);
    EXPECT_FALSE(plain.dnssec_ok);
}

TEST(DnsOpt, UdpLimitIs512WithoutEdns) { EXPECT_EQ(microdns::udp_size_limit(std::nullopt), 512u); }

TEST(DnsOpt, UdpLimitClampsTheAdvertisedSize) {
    EXPECT_EQ(microdns::udp_size_limit(Edns{.udp_payload_size = 100}), 512u);
    EXPECT_EQ(microdns::udp_size_limit(Edns{.udp_payload_size = 1000}), 1000u);
    EXPECT_EQ(microdns::udp_size_limit(Edns{.udp_payload_size = 4096}), 1232u);
}

TEST(DnsOpt, EncodesTheResponseOpt) {
    ByteWriter writer;
    microdns::encode_opt(writer, Rcode::noerror);
    EXPECT_EQ(writer.data(), (Bytes{0, 0x00, 41, 0x04, 0xd0, 0, 0, 0, 0, 0, 0}));
}

TEST(DnsOpt, CarriesTheUpperRcodeBits) {
    ByteWriter writer;
    microdns::encode_opt(writer, Rcode::badvers);
    EXPECT_EQ(writer.data(), (Bytes{0, 0x00, 41, 0x04, 0xd0, 1, 0, 0, 0, 0, 0}));
}
