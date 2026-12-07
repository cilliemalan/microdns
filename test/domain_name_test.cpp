#include <gtest/gtest.h>

#include <string>

#include "microdns/domain_name.hpp"

using microdns::DomainName;
using microdns::MxExchange;

namespace {

DomainName name(std::string_view text) {
    auto parsed = DomainName::parse(text);
    EXPECT_TRUE(parsed.has_value()) << text << ": " << parsed.error();
    return *parsed;
}

std::string error_of(std::string_view text,
                     DomainName::Wildcard wildcard = DomainName::Wildcard::allowed) {
    auto parsed = DomainName::parse(text, wildcard);
    EXPECT_FALSE(parsed.has_value()) << text << " unexpectedly parsed as " << parsed->str();
    return parsed ? std::string() : parsed.error();
}

} // namespace

TEST(DomainName, NormalisesCaseAndTrailingDot) {
    EXPECT_EQ(name("api.test").str(), "api.test");
    EXPECT_EQ(name("api.test.").str(), "api.test");
    EXPECT_EQ(name("API.Test.").str(), "api.test");
    EXPECT_EQ(name("localhost").str(), "localhost");
}

TEST(DomainName, AcceptsAllowedCharacters) {
    EXPECT_EQ(name("_acme-challenge.x").str(), "_acme-challenge.x");
    EXPECT_EQ(name("a-0.b_9.c").str(), "a-0.b_9.c");
}

TEST(DomainName, RejectsRootName) {
    EXPECT_NE(error_of("").find("root"), std::string::npos);
    EXPECT_NE(error_of(".").find("root"), std::string::npos);
}

TEST(DomainName, RejectsEmptyLabels) {
    EXPECT_NE(error_of("a..b").find("empty label"), std::string::npos);
    EXPECT_NE(error_of(".a").find("empty label"), std::string::npos);
    EXPECT_NE(error_of("a..").find("empty label"), std::string::npos);
}

TEST(DomainName, RejectsInvalidCharacters) {
    EXPECT_NE(error_of("a b.test").find("invalid character ' '"), std::string::npos);
    error_of("a/b.test");
    error_of("ex\xc3\xa4mple.test");
    EXPECT_NE(error_of(std::string("a\0b", 3)).find("\\x00"), std::string::npos);
}

TEST(DomainName, EnforcesLabelLength) {
    std::string label63(63, 'a');
    EXPECT_EQ(name(label63 + ".test").str(), label63 + ".test");
    EXPECT_NE(error_of(std::string(64, 'a') + ".test").find("63"), std::string::npos);
}

TEST(DomainName, EnforcesTotalLength) {
    // 4 labels of 61 characters plus 3 dots = 247, then ".abcde" = 253.
    std::string base = std::string(61, 'a') + "." + std::string(61, 'b') + "." +
                       std::string(61, 'c') + "." + std::string(61, 'd');
    std::string at_limit = base + ".abcde";
    ASSERT_EQ(at_limit.size(), 253u);
    EXPECT_EQ(name(at_limit).str(), at_limit);
    EXPECT_EQ(name(at_limit + ".").str(), at_limit);
    EXPECT_NE(error_of(base + ".abcdef").find("253"), std::string::npos);
}

TEST(DomainName, ComparesByNormalisedText) {
    EXPECT_EQ(name("A.Test"), name("a.test."));
    EXPECT_NE(name("a.test"), name("b.test"));
    EXPECT_LT(name("a.test"), name("b.test"));
}

TEST(DomainNameWildcard, AcceptsLeftmostStar) {
    DomainName wildcard = name("*.Preview.Test.");
    EXPECT_EQ(wildcard.str(), "*.preview.test");
    EXPECT_TRUE(wildcard.is_wildcard());
    EXPECT_FALSE(name("preview.test").is_wildcard());
}

TEST(DomainNameWildcard, RejectsMisplacedStar) {
    error_of("a.*.test");
    error_of("*a.test");
    error_of("a*.test");
    error_of("**.test");
    error_of("*.*.test");
    error_of("*");
    error_of("*.");
}

TEST(DomainNameWildcard, ForbiddenModeRejectsWildcard) {
    EXPECT_NE(error_of("*.test", DomainName::Wildcard::forbidden).find("wildcard"),
              std::string::npos);
    auto plain = DomainName::parse("a.test", DomainName::Wildcard::forbidden);
    ASSERT_TRUE(plain.has_value());
    EXPECT_EQ(plain->str(), "a.test");
}

TEST(MxExchange, AcceptsNullMx) {
    auto exchange = MxExchange::parse(".");
    ASSERT_TRUE(exchange.has_value()) << exchange.error();
    EXPECT_TRUE(exchange->is_null());
    EXPECT_EQ(exchange->str(), ".");
    EXPECT_EQ(*exchange, MxExchange::null());
}

TEST(MxExchange, AcceptsNormalName) {
    auto exchange = MxExchange::parse("Mail.Test.");
    ASSERT_TRUE(exchange.has_value()) << exchange.error();
    EXPECT_FALSE(exchange->is_null());
    EXPECT_EQ(exchange->name().str(), "mail.test");
    EXPECT_EQ(exchange->str(), "mail.test");
}

TEST(MxExchange, RejectsWildcardAndEmpty) {
    EXPECT_FALSE(MxExchange::parse("*.test").has_value());
    EXPECT_FALSE(MxExchange::parse("").has_value());
    EXPECT_FALSE(MxExchange::parse("..").has_value());
}

TEST(DomainNameAncestry, IteratesLabels) {
    EXPECT_EQ(name("a.b.c").labels(), (std::vector<std::string_view>{"a", "b", "c"}));
    EXPECT_EQ(name("*.x").labels(), (std::vector<std::string_view>{"*", "x"}));
    EXPECT_EQ(name("test").labels(), (std::vector<std::string_view>{"test"}));
    EXPECT_EQ(name("a.b.c").label_count(), 3u);
    EXPECT_EQ(name("test").label_count(), 1u);
}

TEST(DomainNameAncestry, Parent) {
    auto parent = name("a.b.c").parent();
    ASSERT_TRUE(parent.has_value());
    EXPECT_EQ(parent->str(), "b.c");
    EXPECT_EQ(parent->parent()->str(), "c");
    EXPECT_FALSE(parent->parent()->parent().has_value());
    EXPECT_EQ(name("*.preview.test").parent()->str(), "preview.test");
}

TEST(DomainNameAncestry, IsDescendantOf) {
    EXPECT_TRUE(name("a.b.c").is_descendant_of(name("b.c")));
    EXPECT_TRUE(name("a.b.c").is_descendant_of(name("c")));
    EXPECT_TRUE(name("*.b.c").is_descendant_of(name("b.c")));
    EXPECT_FALSE(name("a.b.c").is_descendant_of(name("a.b.c")));
    EXPECT_FALSE(name("b.c").is_descendant_of(name("a.b.c")));
    EXPECT_FALSE(name("ab.c").is_descendant_of(name("b.c")));
    EXPECT_FALSE(name("a.bc").is_descendant_of(name("c")));
}
