#include <gtest/gtest.h>

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "microdns/dns_question.hpp"
#include "microdns/fault_json.hpp"
#include "microdns/fault_set.hpp"

using namespace microdns;
using nlohmann::json;

namespace {

constexpr std::uint16_t A = 1;
constexpr std::uint16_t MX = 15;

Fault fault(std::string name, std::optional<std::uint16_t> type, FaultAction action,
            std::optional<std::string> owner = std::nullopt) {
    return Fault{.id = {},
                 .name = *DomainName::parse(name),
                 .type = type,
                 .action = action,
                 .owner = owner ? std::optional(*Owner::parse(*owner)) : std::nullopt};
}

} // namespace

TEST(FaultAction, RoundTrips) {
    EXPECT_EQ(to_string(FaultAction::servfail), "servfail");
    EXPECT_EQ(to_string(FaultAction::drop), "drop");
    EXPECT_EQ(parse_fault_action("servfail"), FaultAction::servfail);
    EXPECT_EQ(parse_fault_action("drop"), FaultAction::drop);
    EXPECT_FALSE(parse_fault_action("SERVFAIL"));
    EXPECT_FALSE(parse_fault_action(""));
}

TEST(FaultSet, MatchesTheExactNameCaseInsensitively) {
    FaultSet faults;
    faults.add(fault("mail.test", std::nullopt, FaultAction::servfail));
    EXPECT_EQ(faults.match(WireName{{"MAIL", "Test"}}, A), FaultAction::servfail);
    EXPECT_EQ(faults.match(WireName{{"mail", "test"}}, qtype_any), FaultAction::servfail);
    EXPECT_FALSE(faults.match(WireName{{"x", "mail", "test"}}, A));
    EXPECT_FALSE(faults.match(WireName{{"test"}}, A));
    EXPECT_FALSE(faults.match(WireName{}, A));
}

TEST(FaultSet, ATypedFaultMatchesOnlyItsTypeAndWinsOverAnUntypedOne) {
    FaultSet faults;
    faults.add(fault("mail.test", MX, FaultAction::servfail));
    EXPECT_EQ(faults.match(WireName{{"mail", "test"}}, MX), FaultAction::servfail);
    EXPECT_FALSE(faults.match(WireName{{"mail", "test"}}, A));

    faults.add(fault("mail.test", std::nullopt, FaultAction::drop));
    EXPECT_EQ(faults.match(WireName{{"mail", "test"}}, MX), FaultAction::servfail);
    EXPECT_EQ(faults.match(WireName{{"mail", "test"}}, A), FaultAction::drop);
}

TEST(FaultSet, AddAssignsNewIdsAndReplacesTheSameNameAndType) {
    FaultSet faults;
    const Fault first = faults.add(fault("mail.test", MX, FaultAction::servfail, "a"));
    const Fault second = faults.add(fault("mail.test", MX, FaultAction::drop, "b"));
    EXPECT_EQ(first.id, "1");
    EXPECT_EQ(second.id, "2");
    ASSERT_EQ(faults.size(), 1u);
    EXPECT_EQ(faults.list().front(), second);
    EXPECT_FALSE(faults.remove(first.id));
    EXPECT_TRUE(faults.remove(second.id));
    EXPECT_EQ(faults.size(), 0u);
    // Ids are not reused.
    EXPECT_EQ(faults.add(fault("mail.test", MX, FaultAction::drop)).id, "3");
}

TEST(FaultSet, UpdateKeepsTheIdAndMovesTheFault) {
    FaultSet faults;
    const Fault first = faults.add(fault("a.test", MX, FaultAction::servfail, "a"));
    auto updated = faults.update(first.id, fault("b.test", std::nullopt, FaultAction::drop));
    ASSERT_TRUE(updated);
    EXPECT_EQ(updated->id, first.id);
    EXPECT_EQ(faults.list(), std::vector{*updated});
    EXPECT_FALSE(faults.match(WireName{{"a", "test"}}, MX));
    EXPECT_EQ(faults.match(WireName{{"b", "test"}}, A), FaultAction::drop);
    // The same name and type is no conflict with itself.
    auto again = faults.update(first.id, fault("b.test", std::nullopt, FaultAction::servfail));
    ASSERT_TRUE(again);
    EXPECT_EQ(again->action, FaultAction::servfail);
}

TEST(FaultSet, UpdateRefusesAnUnknownIdAndAnotherFaultsNameAndType) {
    FaultSet faults;
    const Fault a = faults.add(fault("a.test", MX, FaultAction::servfail));
    const Fault b = faults.add(fault("b.test", MX, FaultAction::drop));
    EXPECT_EQ(faults.update("9", fault("c.test", MX, FaultAction::drop)).error(), FaultUpdateError::not_found);
    EXPECT_EQ(faults.update(b.id, fault("A.test", MX, FaultAction::drop)).error(), FaultUpdateError::conflict);
    EXPECT_EQ(faults.list(), (std::vector{a, b}));
}

TEST(FaultSet, ListsByNameThenUntypedThenTypeCode) {
    FaultSet faults;
    faults.add(fault("b.test", A, FaultAction::drop));
    faults.add(fault("a.test", MX, FaultAction::drop));
    faults.add(fault("a.test", A, FaultAction::drop));
    faults.add(fault("a.test", std::nullopt, FaultAction::drop));
    const auto listed = faults.list();
    ASSERT_EQ(listed.size(), 4u);
    EXPECT_EQ(listed[0].name.str(), "a.test");
    EXPECT_FALSE(listed[0].type);
    EXPECT_EQ(listed[1].type, A);
    EXPECT_EQ(listed[2].type, MX);
    EXPECT_EQ(listed[3].name.str(), "b.test");
}

TEST(FaultSet, ListsAndRemovesByOwner) {
    FaultSet faults;
    faults.add(fault("a.test", std::nullopt, FaultAction::drop, "remailer"));
    faults.add(fault("b.test", std::nullopt, FaultAction::drop, "other"));
    faults.add(fault("c.test", std::nullopt, FaultAction::drop));
    const auto remailer = Owner::parse("remailer");
    ASSERT_EQ(faults.list(*remailer).size(), 1u);
    EXPECT_EQ(faults.remove_matching(*remailer), 1u);
    EXPECT_EQ(faults.size(), 2u);
    EXPECT_EQ(faults.remove_matching(std::nullopt), 2u);
    EXPECT_EQ(faults.size(), 0u);
}

TEST(FaultJson, ParsesAFullFault) {
    auto parsed = fault_from_json(
        json{{"id", "9"}, {"name", "Mail.Test."}, {"type", "mx"}, {"action", "drop"}, {"owner", "remailer"}});
    ASSERT_TRUE(parsed) << parsed.error();
    EXPECT_EQ(parsed->name.str(), "mail.test");
    EXPECT_EQ(parsed->type, MX);
    EXPECT_EQ(parsed->action, FaultAction::drop);
    EXPECT_EQ(parsed->owner->str(), "remailer");
    EXPECT_TRUE(parsed->id.empty());
}

TEST(FaultJson, TypeAndOwnerAreOptional) {
    auto parsed = fault_from_json(json{{"name", "mail.test"}, {"action", "servfail"}, {"type", nullptr},
                                       {"owner", nullptr}});
    ASSERT_TRUE(parsed) << parsed.error();
    EXPECT_FALSE(parsed->type);
    EXPECT_FALSE(parsed->owner);
}

TEST(FaultJson, AcceptsTypesMicrodnsDoesNotStore) {
    auto tlsa = fault_from_json(json{{"name", "_25._tcp.mx.test"}, {"type", "TYPE52"}, {"action", "servfail"}});
    ASSERT_TRUE(tlsa) << tlsa.error();
    EXPECT_EQ(tlsa->type, 52);
    auto soa = fault_from_json(json{{"name", "mx.test"}, {"type", "SOA"}, {"action", "servfail"}});
    ASSERT_TRUE(soa) << soa.error();
    EXPECT_EQ(soa->type, 6);
}

TEST(FaultJson, RejectsInvalidFaults) {
    const json cases[] = {
        json::array(),
        json{{"action", "drop"}},
        json{{"name", 5}, {"action", "drop"}},
        json{{"name", "*.mail.test"}, {"action", "drop"}},
        json{{"name", "bad..name"}, {"action", "drop"}},
        json{{"name", "mail.test"}},
        json{{"name", "mail.test"}, {"action", "refuse"}},
        json{{"name", "mail.test"}, {"action", "drop"}, {"type", "BOGUS"}},
        json{{"name", "mail.test"}, {"action", "drop"}, {"type", "ANY"}},
        json{{"name", "mail.test"}, {"action", "drop"}, {"type", 15}},
        json{{"name", "mail.test"}, {"action", "drop"}, {"owner", 1}},
        json{{"name", "mail.test"}, {"action", "drop"}, {"owner", ""}},
        json{{"name", "mail.test"}, {"action", "drop"}, {"ttl", 5}},
    };
    for (const auto& body : cases) {
        EXPECT_FALSE(fault_from_json(body)) << body.dump();
    }
}

TEST(FaultJson, LeavesOutAbsentTypeAndOwner) {
    Fault typed = fault("mail.test", MX, FaultAction::servfail, "remailer");
    typed.id = "7";
    EXPECT_EQ(fault_to_json(typed),
              (json{{"id", "7"}, {"name", "mail.test"}, {"type", "MX"}, {"action", "servfail"}, {"owner", "remailer"}}));
    Fault untyped = fault("mail.test", std::nullopt, FaultAction::drop);
    untyped.id = "8";
    EXPECT_EQ(fault_to_json(untyped), (json{{"id", "8"}, {"name", "mail.test"}, {"action", "drop"}}));
}
