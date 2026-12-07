#pragma once

#include <compare>
#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace microdns {

// A validated, normalised DNS name as used by the API (spec §2): lowercase
// ASCII, no trailing dot, labels of 1-63 bytes drawn from a-z, 0-9, '-' and
// '_', at most 253 characters in total. The root name is not representable.
// A wildcard name has '*' as its entire leftmost label (e.g. "*.preview.test").
class DomainName {
public:
    enum class Wildcard { allowed, forbidden };

    // Parses API text. Case-insensitive; one trailing dot is optional. On
    // failure returns a human-readable message.
    static std::expected<DomainName, std::string> parse(
        std::string_view text, Wildcard wildcard = Wildcard::allowed);

    // The normalised text, e.g. "api.test".
    const std::string& str() const { return text_; }

    bool is_wildcard() const { return text_.starts_with("*."); }

    // Labels from leftmost to rightmost ("a.b.c" -> {"a", "b", "c"}). The
    // views point into this object.
    std::vector<std::string_view> labels() const;
    std::size_t label_count() const;

    // The name with the leftmost label removed, or nullopt for a single-label
    // name (whose parent would be the root).
    std::optional<DomainName> parent() const;

    // True if this name lies strictly below `ancestor` ("a.b.c" is a
    // descendant of "b.c" and "c", but not of itself or of "bc").
    bool is_descendant_of(const DomainName& ancestor) const;

    friend bool operator==(const DomainName&, const DomainName&) = default;
    friend std::strong_ordering operator<=>(const DomainName&, const DomainName&) = default;

private:
    explicit DomainName(std::string text) : text_(std::move(text)) {}

    std::string text_;
};

// The exchange of an MX record: a non-wildcard name, or the null MX "."
// (RFC 7505). The null form is only accepted through this parse path.
class MxExchange {
public:
    static std::expected<MxExchange, std::string> parse(std::string_view text);

    static MxExchange null() { return MxExchange(std::nullopt); }
    explicit MxExchange(DomainName name) : name_(std::move(name)) {}

    bool is_null() const { return !name_.has_value(); }

    // The exchange name; must not be called on a null MX.
    const DomainName& name() const { return *name_; }

    // "." for a null MX, otherwise the normalised name.
    std::string str() const { return is_null() ? std::string(".") : name_->str(); }

    friend bool operator==(const MxExchange&, const MxExchange&) = default;

private:
    explicit MxExchange(std::optional<DomainName> name) : name_(std::move(name)) {}

    std::optional<DomainName> name_;
};

} // namespace microdns
