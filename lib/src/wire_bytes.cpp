#include "microdns/wire_bytes.hpp"

#include <cassert>
#include <utility>

namespace microdns {

std::optional<std::uint8_t> ByteReader::u8() {
    if (remaining() < 1) {
        return std::nullopt;
    }
    return data_[pos_++];
}

std::optional<std::uint16_t> ByteReader::u16() {
    if (remaining() < 2) {
        return std::nullopt;
    }
    auto value = static_cast<std::uint16_t>((data_[pos_] << 8) | data_[pos_ + 1]);
    pos_ += 2;
    return value;
}

std::optional<std::uint32_t> ByteReader::u32() {
    if (remaining() < 4) {
        return std::nullopt;
    }
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        value = (value << 8) | data_[pos_ + i];
    }
    pos_ += 4;
    return value;
}

std::optional<std::span<const std::uint8_t>> ByteReader::bytes(std::size_t count) {
    if (remaining() < count) {
        return std::nullopt;
    }
    auto view = data_.subspan(pos_, count);
    pos_ += count;
    return view;
}

bool ByteReader::skip(std::size_t count) {
    if (remaining() < count) {
        return false;
    }
    pos_ += count;
    return true;
}

bool ByteReader::seek(std::size_t offset) {
    if (offset > data_.size()) {
        return false;
    }
    pos_ = offset;
    return true;
}

void ByteWriter::u8(std::uint8_t value) { buffer_.push_back(value); }

void ByteWriter::u16(std::uint16_t value) {
    buffer_.push_back(static_cast<std::uint8_t>(value >> 8));
    buffer_.push_back(static_cast<std::uint8_t>(value));
}

void ByteWriter::u32(std::uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) {
        buffer_.push_back(static_cast<std::uint8_t>(value >> shift));
    }
}

void ByteWriter::bytes(std::span<const std::uint8_t> data) {
    buffer_.insert(buffer_.end(), data.begin(), data.end());
}

void ByteWriter::patch_u16(std::size_t offset, std::uint16_t value) {
    assert(offset + 2 <= buffer_.size());
    buffer_[offset] = static_cast<std::uint8_t>(value >> 8);
    buffer_[offset + 1] = static_cast<std::uint8_t>(value);
}

} // namespace microdns
