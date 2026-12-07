#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <vector>

#include "microdns/wire_bytes.hpp"

using microdns::ByteReader;
using microdns::ByteWriter;

TEST(ByteReader, ReadsBigEndianValues) {
    const std::array<std::uint8_t, 7> data{0xab, 0x12, 0x34, 0xde, 0xad, 0xbe, 0xef};
    ByteReader reader(data);
    EXPECT_EQ(reader.u8(), 0xab);
    EXPECT_EQ(reader.u16(), 0x1234);
    EXPECT_EQ(reader.u32(), 0xdeadbeefu);
    EXPECT_TRUE(reader.at_end());
}

TEST(ByteReader, FailsPastTheEndWithoutMoving) {
    const std::array<std::uint8_t, 3> data{0x01, 0x02, 0x03};
    ByteReader reader(data);
    EXPECT_EQ(reader.u32(), std::nullopt);
    EXPECT_EQ(reader.position(), 0u);
    EXPECT_EQ(reader.u16(), 0x0102);
    EXPECT_EQ(reader.u16(), std::nullopt);
    EXPECT_EQ(reader.bytes(2), std::nullopt);
    EXPECT_FALSE(reader.skip(2));
    EXPECT_EQ(reader.position(), 2u);
    EXPECT_EQ(reader.u8(), 0x03);
    EXPECT_EQ(reader.u8(), std::nullopt);
}

TEST(ByteReader, EmptyInput) {
    ByteReader reader(std::span<const std::uint8_t>{});
    EXPECT_TRUE(reader.at_end());
    EXPECT_EQ(reader.u8(), std::nullopt);
    auto empty = reader.bytes(0);
    ASSERT_TRUE(empty.has_value());
    EXPECT_TRUE(empty->empty());
}

TEST(ByteReader, ReadsByteRangesAndSeeks) {
    const std::array<std::uint8_t, 5> data{1, 2, 3, 4, 5};
    ByteReader reader(data);
    ASSERT_TRUE(reader.skip(1));
    auto view = reader.bytes(3);
    ASSERT_TRUE(view.has_value());
    EXPECT_EQ(std::vector<std::uint8_t>(view->begin(), view->end()),
              (std::vector<std::uint8_t>{2, 3, 4}));
    EXPECT_EQ(reader.remaining(), 1u);

    EXPECT_TRUE(reader.seek(0));
    EXPECT_EQ(reader.u8(), 1);
    EXPECT_TRUE(reader.seek(5));
    EXPECT_TRUE(reader.at_end());
    EXPECT_FALSE(reader.seek(6));
    EXPECT_EQ(reader.position(), 5u);
    EXPECT_EQ(reader.message().size(), 5u);
}

TEST(ByteWriter, WritesBigEndianValues) {
    ByteWriter writer;
    writer.u8(0xab);
    writer.u16(0x1234);
    writer.u32(0xdeadbeef);
    const std::array<std::uint8_t, 2> tail{0x01, 0x02};
    writer.bytes(tail);
    EXPECT_EQ(writer.size(), 9u);
    EXPECT_EQ(writer.data(), (std::vector<std::uint8_t>{0xab, 0x12, 0x34, 0xde, 0xad, 0xbe,
                                                        0xef, 0x01, 0x02}));
}

TEST(ByteWriter, PatchesEarlierBytes) {
    ByteWriter writer;
    writer.u16(0);
    writer.u8(0xff);
    writer.patch_u16(0, 0xbeef);
    EXPECT_EQ(writer.take(), (std::vector<std::uint8_t>{0xbe, 0xef, 0xff}));
}

TEST(ByteWriter, RoundTripsThroughReader) {
    ByteWriter writer;
    writer.u16(65535);
    writer.u32(2147483647);
    writer.u8(0);
    auto bytes = writer.take();
    ByteReader reader(bytes);
    EXPECT_EQ(reader.u16(), 65535);
    EXPECT_EQ(reader.u32(), 2147483647u);
    EXPECT_EQ(reader.u8(), 0);
    EXPECT_TRUE(reader.at_end());
}
