#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace microdns {

// Bounds-checked big-endian reader over a DNS message. A read that would run
// past the end returns nullopt and leaves the position unchanged.
class ByteReader {
public:
    explicit ByteReader(std::span<const std::uint8_t> data) : data_(data) {}

    std::optional<std::uint8_t> u8();
    std::optional<std::uint16_t> u16();
    std::optional<std::uint32_t> u32();

    // The next `count` bytes as a view into the message.
    std::optional<std::span<const std::uint8_t>> bytes(std::size_t count);

    // Advances past `count` bytes; false (position unchanged) if too few remain.
    bool skip(std::size_t count);

    std::size_t position() const { return pos_; }
    std::size_t remaining() const { return data_.size() - pos_; }
    bool at_end() const { return pos_ == data_.size(); }

    // Moves to an absolute offset; false (position unchanged) if past the end.
    bool seek(std::size_t offset);

    // The whole message, e.g. for following compression pointers.
    std::span<const std::uint8_t> message() const { return data_; }

private:
    std::span<const std::uint8_t> data_;
    std::size_t pos_ = 0;
};

// Big-endian writer that appends to a growing buffer.
class ByteWriter {
public:
    void u8(std::uint8_t value);
    void u16(std::uint16_t value);
    void u32(std::uint32_t value);
    void bytes(std::span<const std::uint8_t> data);

    // Overwrites two bytes already written at `offset` (e.g. a length or count
    // filled in after the fact). `offset + 2` must not exceed size().
    void patch_u16(std::size_t offset, std::uint16_t value);

    std::size_t size() const { return buffer_.size(); }
    const std::vector<std::uint8_t>& data() const { return buffer_; }
    std::vector<std::uint8_t> take() { return std::move(buffer_); }

private:
    std::vector<std::uint8_t> buffer_;
};

} // namespace microdns
