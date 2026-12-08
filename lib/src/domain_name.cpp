#include "microdns/domain_name.hpp"

#include <format>

namespace microdns {

namespace {

constexpr std::size_t max_label_length = 63;
constexpr std::size_t max_name_length = 253;

bool is_label_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}

char to_lower_ascii(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

std::string printable(std::string_view text) {
    std::string out;
    for (unsigned char c : text) {
        if (c >= 0x20 && c < 0x7f) {
            out += static_cast<char>(c);
        } else {
            out += std::format("\\x{:02x}", c);
        }
    }
    return out;
}

} // namespace

std::expected<DomainName, std::string> DomainName::parse(std::string_view text, Wildcard wildcard) {
    const std::string original = printable(text);
    if (text.ends_with('.')) {
        text.remove_suffix(1);
    }
    if (text.empty()) {
        return std::unexpected("the root name is not a valid name");
    }
    if (text.size() > max_name_length) {
        return std::unexpected(std::format("name '{}' is {} characters long; the maximum is {}",
                                           original, text.size(), max_name_length));
    }

    std::string normalised;
    normalised.reserve(text.size());
    std::size_t start = 0;
    bool first = true;
    while (start <= text.size()) {
        std::size_t end = text.find('.', start);
        if (end == std::string_view::npos) {
            end = text.size();
        }
        std::string_view label = text.substr(start, end - start);
        if (label.empty()) {
            return std::unexpected(std::format("name '{}' contains an empty label", original));
        }
        if (label.size() > max_label_length) {
            return std::unexpected(std::format("name '{}' has a label of {} characters; the maximum is {}",
                                               original, label.size(), max_label_length));
        }
        if (label == "*") {
            if (wildcard == Wildcard::forbidden) {
                return std::unexpected(std::format("name '{}' must not be a wildcard", original));
            }
            if (!first) {
                return std::unexpected(
                    std::format("name '{}' has '*' outside the leftmost label", original));
            }
            if (end == text.size()) {
                return std::unexpected(
                    std::format("wildcard name '{}' needs at least one label after '*'", original));
            }
            normalised += '*';
        } else {
            for (char c : label) {
                char lower = to_lower_ascii(c);
                if (!is_label_char(lower)) {
                    if (c == '*') {
                        return std::unexpected(std::format(
                            "name '{}' has '*' that is not an entire leftmost label", original));
                    }
                    return std::unexpected(std::format(
                        "name '{}' contains invalid character '{}'; allowed are a-z, 0-9, '-' and '_'",
                        original, printable(std::string_view(&c, 1))));
                }
                normalised += lower;
            }
        }
        if (end < text.size()) {
            normalised += '.';
        }
        start = end + 1;
        first = false;
    }
    return DomainName(std::move(normalised));
}

std::vector<std::string_view> DomainName::labels() const {
    std::vector<std::string_view> result;
    std::string_view rest = text_;
    while (true) {
        std::size_t dot = rest.find('.');
        if (dot == std::string_view::npos) {
            result.push_back(rest);
            return result;
        }
        result.push_back(rest.substr(0, dot));
        rest.remove_prefix(dot + 1);
    }
}

std::size_t DomainName::label_count() const {
    std::size_t count = 1;
    for (char c : text_) {
        if (c == '.') {
            ++count;
        }
    }
    return count;
}

std::optional<DomainName> DomainName::parent() const {
    std::size_t dot = text_.find('.');
    if (dot == std::string::npos) {
        return std::nullopt;
    }
    return DomainName(text_.substr(dot + 1));
}

bool DomainName::is_descendant_of(const DomainName& ancestor) const {
    const std::string& a = ancestor.text_;
    return text_.size() > a.size() + 1 && text_.ends_with(a) &&
           text_[text_.size() - a.size() - 1] == '.';
}

std::expected<NullableName, std::string> NullableName::parse(std::string_view text) {
    if (text == ".") {
        return NullableName::null();
    }
    auto name = DomainName::parse(text, DomainName::Wildcard::forbidden);
    if (!name) {
        return std::unexpected(std::move(name.error()));
    }
    return NullableName(std::move(*name));
}

} // namespace microdns
