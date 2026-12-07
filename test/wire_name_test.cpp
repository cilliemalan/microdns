#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "microdns/wire_name.hpp"

using microdns::ByteReader;
using microdns::ByteWriter;
using microdns::DomainName;
using microdns::NameCompressor;
using microdns::WireName;

namespace {

using Bytes = std::vector<std::uint8_t>;

// Appends the uncompressed wire form of a dotted name ("" is the root).
void append_name(Bytes& out, const std::string& dotted) {
    std::size_t start = 0;
    while (start < dotted.size()) {
        std::size_t dot = dotted.find('.', start);
        if (dot == std::string::npos) {
            dot = dotted.size();
        }
        out.push_back(static_cast<std::uint8_t>(dot - start));
        out.insert(out.end(), dotted.begin() + static_cast<std::ptrdiff_t>(start),
                   dotted.begin() + static_cast<std::ptrdiff_t>(dot));
        start = dot + 1;
    }
    out.push_back(0);
}

WireName name_of(std::vector<std::string> labels) { return WireName{std::move(labels)}; }

} // namespace

TEST(WireNameDecode, ReadsAnUncompressedName) {
    Bytes data;
    append_name(data, "www.Example.test");
    data.push_back(0xff); // trailing byte after the name
    ByteReader reader(data);
    auto name = microdns::decode_name(reader);
    ASSERT_TRUE(name.has_value()) << name.error();
    EXPECT_EQ(*name, name_of({"www", "Example", "test"}));
    EXPECT_EQ(reader.position(), data.size() - 1);
}

TEST(WireNameDecode, ReadsTheRoot) {
    const Bytes data{0};
    ByteReader reader(data);
    auto name = microdns::decode_name(reader);
    ASSERT_TRUE(name.has_value());
    EXPECT_TRUE(name->is_root());
    EXPECT_TRUE(reader.at_end());
}

TEST(WireNameDecode, FollowsCompressionPointers) {
    Bytes data(12, 0); // pretend header
    append_name(data, "example.test");      // offset 12
    const std::size_t second = data.size(); // "www" + pointer to 12
    data.insert(data.end(), {3, 'w', 'w', 'w', 0xc0, 12});
    const std::size_t third = data.size(); // "a" + pointer to "www..."
    data.insert(data.end(), {1, 'a', 0xc0, static_cast<std::uint8_t>(second)});
    data.push_back(0x42);

    ByteReader reader(data);
    ASSERT_TRUE(reader.seek(third));
    auto name = microdns::decode_name(reader);
    ASSERT_TRUE(name.has_value()) << name.error();
    EXPECT_EQ(*name, name_of({"a", "www", "example", "test"}));
    // Resumes after the first pointer, not after the target name.
    EXPECT_EQ(reader.position(), data.size() - 1);
}

TEST(WireNameDecode, RejectsAPointerToItself) {
    const Bytes data{0xc0, 0x00};
    ByteReader reader(data);
    EXPECT_FALSE(microdns::decode_name(reader).has_value());
}

TEST(WireNameDecode, RejectsForwardPointers) {
    Bytes data{0xc0, 0x02};
    append_name(data, "test");
    ByteReader reader(data);
    EXPECT_FALSE(microdns::decode_name(reader).has_value());
}

TEST(WireNameDecode, RejectsALoopThroughEarlierLabels) {
    // offset 0: "a" then pointer back to 0 -- the pointer is after its target
    // but inside the same run of labels, so following it would loop.
    const Bytes data{1, 'a', 0xc0, 0x00};
    ByteReader reader(data);
    EXPECT_FALSE(microdns::decode_name(reader).has_value());
}

TEST(WireNameDecode, RejectsATwoPointerLoop) {
    // offset 0: "a" + pointer to 4; offset 4: "b" + pointer to 0.
    const Bytes data{1, 'a', 0xc0, 0x04, 1, 'b', 0xc0, 0x00};
    ByteReader reader(data);
    ASSERT_TRUE(reader.seek(4));
    EXPECT_FALSE(microdns::decode_name(reader).has_value());
}

TEST(WireNameDecode, RejectsTruncatedNames) {
    for (const Bytes& data : {Bytes{}, Bytes{3, 'w', 'w'}, Bytes{3, 'w', 'w', 'w'}, Bytes{0xc0}}) {
        ByteReader reader(data);
        EXPECT_FALSE(microdns::decode_name(reader).has_value());
    }
}

TEST(WireNameDecode, RejectsReservedLabelTypes) {
    for (std::uint8_t tag : {std::uint8_t{0x40}, std::uint8_t{0x80}}) {
        const Bytes data{tag, 0};
        ByteReader reader(data);
        EXPECT_FALSE(microdns::decode_name(reader).has_value());
    }
}

TEST(WireNameDecode, EnforcesTheTotalLength) {
    // Four 63-byte labels: 4 * 64 + 1 = 257 bytes, over the 255 limit.
    Bytes data;
    for (int i = 0; i < 4; ++i) {
        data.push_back(63);
        data.insert(data.end(), 63, 'a');
    }
    data.push_back(0);
    ByteReader reader(data);
    EXPECT_FALSE(microdns::decode_name(reader).has_value());

    // Three 63-byte labels and one 61-byte label: exactly 255 bytes.
    Bytes ok;
    for (int i = 0; i < 3; ++i) {
        ok.push_back(63);
        ok.insert(ok.end(), 63, 'a');
    }
    ok.push_back(61);
    ok.insert(ok.end(), 61, 'b');
    ok.push_back(0);
    ASSERT_EQ(ok.size(), 255u);
    ByteReader ok_reader(ok);
    auto name = microdns::decode_name(ok_reader);
    ASSERT_TRUE(name.has_value()) << name.error();
    EXPECT_EQ(name->wire_length(), 255u);
}

TEST(WireNameDecode, EnforcesTheTotalLengthAcrossPointers) {
    // 200 bytes of labels at offset 0, then a 60-byte label pointing to them.
    Bytes data;
    for (int i = 0; i < 4; ++i) {
        data.push_back(49);
        data.insert(data.end(), 49, 'a');
    }
    data.push_back(0);
    const std::size_t start = data.size();
    data.push_back(60);
    data.insert(data.end(), 60, 'b');
    data.insert(data.end(), {0xc0, 0x00});
    ByteReader reader(data);
    ASSERT_TRUE(reader.seek(start));
    EXPECT_FALSE(microdns::decode_name(reader).has_value());
}

TEST(WireName, ConvertsToText) {
    EXPECT_EQ(name_of({}).to_text(), ".");
    EXPECT_EQ(name_of({"Www", "test"}).to_text(), "Www.test");
    EXPECT_EQ(name_of({"a.b", "c\\", std::string("\x01 ", 2)}).to_text(), "a\\.b.c\\\\.\\001\\032");
}

TEST(WireName, ConvertsToDomainName) {
    auto name = name_of({"WWW", "Example", "test"}).to_domain_name();
    ASSERT_TRUE(name.has_value());
    EXPECT_EQ(name->str(), "www.example.test");

    EXPECT_FALSE(name_of({}).to_domain_name().has_value());
    EXPECT_FALSE(name_of({"a.b", "test"}).to_domain_name().has_value());
    EXPECT_FALSE(name_of({"bad name", "test"}).to_domain_name().has_value());
}

TEST(WireName, ConvertsFromDomainName) {
    auto domain = DomainName::parse("*.Preview.test");
    ASSERT_TRUE(domain.has_value());
    EXPECT_EQ(WireName::from(*domain), name_of({"*", "preview", "test"}));
}

TEST(NameCompressor, WritesTheFirstNameUncompressed) {
    ByteWriter writer;
    NameCompressor compressor;
    compressor.encode(writer, name_of({"www", "test"}));
    Bytes expected;
    append_name(expected, "www.test");
    EXPECT_EQ(writer.data(), expected);
}

TEST(NameCompressor, WritesTheRootAsASingleZero) {
    ByteWriter writer;
    NameCompressor compressor;
    compressor.encode(writer, name_of({}));
    EXPECT_EQ(writer.data(), Bytes{0});
}

TEST(NameCompressor, CompressesRepeatedSuffixesCaseInsensitively) {
    ByteWriter writer;
    writer.bytes(Bytes(12, 0)); // pretend header
    NameCompressor compressor;
    compressor.encode(writer, name_of({"www", "Example", "test"})); // offset 12
    compressor.encode(writer, name_of({"www", "example", "TEST"})); // whole name
    compressor.encode(writer, name_of({"mail", "example", "test"})); // suffix at 16
    compressor.encode(writer, name_of({"other"}));                  // nothing shared

    Bytes expected(12, 0);
    append_name(expected, "www.Example.test");
    expected.insert(expected.end(), {0xc0, 12});
    expected.insert(expected.end(), {4, 'm', 'a', 'i', 'l', 0xc0, 16});
    append_name(expected, "other");
    EXPECT_EQ(writer.data(), expected);
}

TEST(NameCompressor, RoundTripsThroughTheDecoder) {
    ByteWriter writer;
    NameCompressor compressor;
    const std::vector<WireName> names{
        name_of({"a", "example", "test"}),
        name_of({"b", "a", "example", "test"}),
        name_of({"example", "test"}),
        name_of({"c", "test"}),
    };
    for (const auto& name : names) {
        compressor.encode(writer, name);
    }
    ByteReader reader(writer.data());
    for (const auto& name : names) {
        auto decoded = microdns::decode_name(reader);
        ASSERT_TRUE(decoded.has_value()) << decoded.error();
        EXPECT_EQ(*decoded, name);
    }
    EXPECT_TRUE(reader.at_end());
}

TEST(NameCompressor, DoesNotPointBeyondTheFourteenBitRange) {
    ByteWriter writer;
    writer.bytes(Bytes(0x4000, 0));
    NameCompressor compressor;
    compressor.encode(writer, name_of({"far", "test"}));
    compressor.encode(writer, name_of({"far", "test"}));
    Bytes expected(0x4000, 0);
    append_name(expected, "far.test");
    append_name(expected, "far.test");
    EXPECT_EQ(writer.data(), expected);
}
