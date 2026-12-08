#include "microdns/wire_name.hpp"

#include <format>
#include <optional>
#include <span>

namespace microdns {

namespace {

constexpr std::uint8_t pointer_tag = 0xc0;
constexpr std::uint16_t max_pointer_offset = 0x3fff;

char to_lower_ascii(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

// Lowercased uncompressed wire form of labels[first..].
std::string suffix_key(const std::vector<std::string>& labels, std::size_t first) {
    std::string key;
    for (std::size_t i = first; i < labels.size(); ++i) {
        key += static_cast<char>(labels[i].size());
        for (char c : labels[i]) {
            key += to_lower_ascii(c);
        }
    }
    return key;
}

} // namespace

WireName WireName::from(const DomainName& name) {
    WireName result;
    for (std::string_view label : name.labels()) {
        result.labels.emplace_back(label);
    }
    return result;
}

std::size_t WireName::wire_length() const {
    std::size_t length = 1;
    for (const auto& label : labels) {
        length += 1 + label.size();
    }
    return length;
}

std::string WireName::to_text() const {
    if (labels.empty()) {
        return ".";
    }
    std::string out;
    for (std::size_t i = 0; i < labels.size(); ++i) {
        if (i > 0) {
            out += '.';
        }
        for (unsigned char c : labels[i]) {
            if (c == '.' || c == '\\') {
                out += '\\';
                out += static_cast<char>(c);
            } else if (c > 0x20 && c < 0x7f) {
                out += static_cast<char>(c);
            } else {
                out += std::format("\\{:03}", c);
            }
        }
    }
    return out;
}

std::expected<DomainName, std::string> WireName::to_domain_name() const {
    if (labels.empty()) {
        return std::unexpected("the root name is not a valid name");
    }
    std::string text;
    for (std::size_t i = 0; i < labels.size(); ++i) {
        if (labels[i].find('.') != std::string::npos) {
            return std::unexpected(std::format("name '{}' has a label containing '.'", to_text()));
        }
        if (i > 0) {
            text += '.';
        }
        text += labels[i];
    }
    return DomainName::parse(text);
}

std::expected<WireName, std::string> decode_name(ByteReader& reader) {
    const std::span<const std::uint8_t> message = reader.message();
    WireName name;
    std::size_t wire_length = 1;
    std::size_t pos = reader.position();
    // Start of the run of labels being read. Each pointer must target an
    // offset before it, so runs start ever earlier and loops are impossible.
    std::size_t segment_start = pos;
    // Where the reader resumes once the name is done; set at the first pointer.
    std::optional<std::size_t> resume;

    while (true) {
        if (pos >= message.size()) {
            return std::unexpected("name runs past the end of the message");
        }
        const std::uint8_t length = message[pos];
        if (length == 0) {
            ++pos;
            break;
        }
        const std::uint8_t tag = length & pointer_tag;
        if (tag == pointer_tag) {
            if (pos + 1 >= message.size()) {
                return std::unexpected("compression pointer runs past the end of the message");
            }
            const std::size_t target = (static_cast<std::size_t>(length & 0x3f) << 8) | message[pos + 1];
            if (target >= segment_start) {
                return std::unexpected(
                    std::format("compression pointer at offset {} does not point backwards", pos));
            }
            if (!resume) {
                resume = pos + 2;
            }
            pos = target;
            segment_start = target;
            continue;
        }
        if (tag != 0) {
            return std::unexpected(std::format("unsupported label type 0x{:02x}", length));
        }
        // tag == 0 ensures length <= 63.
        wire_length += 1 + length;
        if (wire_length > WireName::max_wire_length) {
            return std::unexpected(
                std::format("name is longer than {} bytes", WireName::max_wire_length));
        }
        if (pos + 1 + length > message.size()) {
            return std::unexpected("label runs past the end of the message");
        }
        name.labels.emplace_back(reinterpret_cast<const char*>(message.data() + pos + 1), length);
        pos += 1 + length;
    }

    reader.seek(resume.value_or(pos));
    return name;
}

void encode_uncompressed(ByteWriter& writer, const WireName& name) {
    for (const std::string& label : name.labels) {
        writer.u8(static_cast<std::uint8_t>(label.size()));
        writer.bytes(std::span(reinterpret_cast<const std::uint8_t*>(label.data()), label.size()));
    }
    writer.u8(0);
}

void NameCompressor::encode(ByteWriter& writer, const WireName& name) {
    for (std::size_t i = 0; i < name.labels.size(); ++i) {
        std::string key = suffix_key(name.labels, i);
        if (auto found = offsets_.find(key); found != offsets_.end()) {
            writer.u16(static_cast<std::uint16_t>(0xc000 | found->second));
            return;
        }
        if (writer.size() <= max_pointer_offset) {
            offsets_.emplace(std::move(key), static_cast<std::uint16_t>(writer.size()));
        }
        const std::string& label = name.labels[i];
        writer.u8(static_cast<std::uint8_t>(label.size()));
        writer.bytes(std::span(reinterpret_cast<const std::uint8_t*>(label.data()), label.size()));
    }
    writer.u8(0);
}

} // namespace microdns
