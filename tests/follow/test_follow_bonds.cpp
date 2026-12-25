// Who follows whom, through whole slots: rule order, pools, eligibility, caps,
// chains and loops.
//
// Hosts are usually sent to a venue of their own, so where a follower ends up
// says whose bond moved them. Those venues are extra one-person households.

#include <algorithm>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "doctest.h"
#include "follow/follow_fixtures.h"
#include "test_utils.h"

using namespace june;
using namespace june::follow_fixtures;

using Bonds = std::map<PersonId, PersonId>;

// Everyone matching the rule's criteria hosts and follows for the whole run.
static FollowConfig stochasticStandingRule(double probability) {
  FollowConfig fc = venueRule(FollowPool::VenueChoice::All);
  fc.establishment = FollowConfig::Establishment::Stochastic;
  fc.span = FollowConfig::Span::Standing;
  fc.probability = probability;
  return fc;
}

// A standing criteria rule in which anyone may follow and host.
static FollowConfig everyoneRule() { return criteriaRule(200, 0); }

static SelectionCriterion sexCrit(const std::string& sex) {
  SelectionCriterion c;
  c.property_path = "sex";
  c.operator_type = "==";
  c.value = sex;
  return c;
}

static std::vector<PersonId> sortedTriedHosts(const FollowSlots& slots) {
  const std::vector<FollowRuleSnapshot> saved = sortedSnapshot(slots);
  REQUIRE(saved.size() == 1);
  return saved[0].tried_hosts;
}

// ===========================================================================
// Rule order
// ===========================================================================

TEST_CASE("the first of two rules that want a follower keeps them") {
  // Child 2 lives with both hosts: 0 for the "old" rule, 1 for "young".
  const FollowConfig old_host = ageBandRule("old", {0, 10}, {60, 200});
  const FollowConfig young_host = ageBandRule("young", {0, 10}, {18, 60});
  for (const bool old_first : {true, false}) {
    CAPTURE(old_first);
    WorldState world = buildHouseholds({{70.f, 40.f, 5.f}, {30.f}, {30.f}});
    FollowSlots slots(
        world, old_first ? std::vector<FollowConfig>{old_host, young_host}
                         : std::vector<FollowConfig>{young_host, old_host});
    slots.setOwnPlace(0, 1);
    slots.setOwnPlace(1, 2);
    const FollowSlotResult result = slots.run(0.25);

    CHECK(slots.venueOf(2) == (old_first ? 1 : 2));
    REQUIRE(result.new_follows.size() == 1);
    CHECK(result.new_follows[0].rule_id == 0);
    CHECK(result.new_follows[0].host == (old_first ? 0 : 1));
    CHECK(result.placements.size() == 1);
  }
}

TEST_CASE("a later rule still binds the followers an earlier rule left") {
  WorldState world = buildHouseholds({{40.f, 3.f}, {35.f, 2.f}});
  FollowSlots slots(world, {ageBandRule("forties", {0, 5}, {40, 50}),
                            ageBandRule("adults", {0, 5}, {18, 200})});
  const FollowSlotResult result = slots.run(0.25);

  CHECK(result.new_follows.size() == 2);  // child 1 is bound once, not twice
  CHECK(newBonds(result) == Bonds{{1, 0}, {3, 2}});
  for (const NewFollow& bond : result.new_follows)
    CHECK(bond.rule_id == (bond.follower == 1 ? 0 : 1));
}

TEST_CASE("an earlier rule that binds later takes the follower over") {
  // Child 2 follows adult 1 every day, until adult 0 goes on a trip.
  FollowConfig trip = ageBandRule("trip", {0, 10}, {60, 200});
  trip.establishment = FollowConfig::Establishment::Stochastic;
  trip.span = FollowConfig::Span::Hop;
  const FollowConfig daily = ageBandRule("daily", {0, 10}, {18, 60});
  WorldState world = buildHouseholds({{70.f, 40.f, 5.f}, {30.f}, {30.f}});
  FollowSlots slots(world, {trip, daily});
  slots.setOwnPlace(0, 1);
  slots.setOwnPlace(1, 2);

  slots.run(0.25);
  CHECK(slots.venueOf(2) == 2);

  slots.startTrip(0);
  const FollowSlotResult taken = slots.run(0.5);
  CHECK(newBonds(taken) == Bonds{{2, 0}});
  CHECK(taken.placements.size() == 1);
  CHECK(slots.venueOf(2) == 1);

  // The daily bond was dropped, not hidden: it is not back when the trip ends,
  // only at the next daily rebuild.
  slots.finishTrip(0);
  CHECK(placedRoots(slots.run(0.75)) == Bonds{{2, 0}});
  CHECK(slots.run(0.875).placements.empty());
  CHECK(slots.venueOf(2) == 0);
  CHECK(newBonds(slots.run(1.25)) == Bonds{{2, 1}});
  CHECK(slots.venueOf(2) == 2);
}

// ===========================================================================
// Who may follow and host
// ===========================================================================

TEST_CASE("eligibility reads any person attribute, not just age") {
  // A female follows the lowest-id male in the household.
  WorldState world = buildHouseholds({{40.f, 41.f, 42.f, 43.f}, {30.f}});
  world.people[0].sex = Sex::FEMALE;
  world.people[1].sex = Sex::MALE;
  world.people[2].sex = Sex::FEMALE;
  world.people[3].sex = Sex::MALE;
  FollowConfig rule = everyoneRule();
  rule.follower = {sexCrit("female")};
  rule.host = {sexCrit("male")};
  FollowSlots slots(world, {rule});
  slots.setOwnPlace(1, 1);

  CHECK(newBonds(slots.run(0.25)) == Bonds{{0, 1}, {2, 1}});
  CHECK(slots.venueOf(0) == 1);
  CHECK(slots.venueOf(2) == 1);
  CHECK(slots.venueOf(3) == 0);
}

TEST_CASE("several criteria on one side are ANDed") {
  // A follower must be under 5 and female.
  WorldState world = buildHouseholds({{40.f, 3.f, 4.f}});
  world.people[0].sex = Sex::FEMALE;
  world.people[1].sex = Sex::MALE;
  world.people[2].sex = Sex::FEMALE;
  FollowConfig rule = criteriaRule(5, 18);
  rule.follower.push_back(sexCrit("female"));
  FollowSlots slots(world, {rule});
  CHECK(newBonds(slots.run(0.25)) == Bonds{{2, 0}});
}

TEST_CASE("a criteria follower takes the lowest-id host in their own venue") {
  // Child 2 has two adults to choose from, child 4 one, and children 5 and 6
  // live with no adult.
  WorldState world =
      buildHouseholds({{40.f, 41.f, 3.f}, {35.f, 2.f}, {3.f, 4.f}});
  FollowSlots slots(world, {criteriaRule(5, 18)});
  CHECK(newBonds(slots.run(0.25)) == Bonds{{2, 0}, {4, 3}});
}

TEST_CASE("a criteria follower takes the lowest eligible host across venues") {
  // Child 0 shares venue 0 with adult 5, 1 with adult 2 and 2 with adult 4, so
  // the lowest id is in neither the first venue nor the last.
  WorldState world = buildSharedVenues({5.f, 5.f, 40.f, 5.f, 40.f, 40.f},
                                       {{0, 5}, {0, 2}, {0, 4}});
  FollowSlots slots(world, {criteriaRule(18, 18)});
  CHECK(newBonds(slots.run(0.25)) == Bonds{{0, 2}});
}

TEST_CASE("a person who may follow and host never follows themselves") {
  // Each picks the lowest-id other person. 0 and 1 pick each other, a loop
  // that is cut by refusing 0's bond.
  WorldState world = buildHouseholds({{30.f, 30.f, 30.f}, {30.f}});
  FollowSlots slots(world, {everyoneRule()});
  slots.setOwnPlace(0, 1);
  const FollowSlotResult result = slots.run(0.25);
  CHECK(newBonds(result) == Bonds{{0, 1}, {1, 0}, {2, 0}});
  CHECK(result.loops_refused == 1);
  CHECK(placedRoots(result) == Bonds{{1, 0}, {2, 0}});
}

TEST_CASE("a pool venue that no rank owns is refused, not skipped") {
  // Person 1 is also assigned to venue 7, which exists in the venue registry
  // but is listed by no rank.
  WorldState world = buildHouseholds({{40.f, 3.f}});
  world.activity_venues.push_back({7, 0});
  world.activity_meta[world.people[1].activity_meta_start].venue_count = 2;
  world.setGlobalVenueType(7, 0);
  FollowSlots slots(world, {criteriaRule(5, 18)});
  CHECK_THROWS_WITH(slots.run(0.25), doctest::Contains("no owning rank"));
}

TEST_CASE("a network partner who is not host eligible is never the host") {
  // Child 0 has a child partner (1) and an adult partner (2). Child 1's only
  // partner is a child.
  WorldState world = buildHouseholds({{5.f, 8.f, 40.f}});
  TestWorldFactory::addNetwork(world, "friends", {{0, 1}, {0, 2}});
  FollowSlots slots(world, {networkRule(world, 10)});
  CHECK(newBonds(slots.run(0.25)) == Bonds{{0, 2}});
}

TEST_CASE("under a stochastic rule everyone eligible hosts, followers too") {
  // Probability 1, so everyone's roll succeeds. All pick 0 except 0, whose
  // lowest-id host is 1.
  WorldState world = buildHouseholds({{30.f, 31.f, 32.f}});
  FollowSlots slots(world, {stochasticStandingRule(1.0)});
  CHECK(newBonds(slots.run(0.25)) == Bonds{{0, 1}, {1, 0}, {2, 0}});
  CHECK(sortedTriedHosts(slots) == std::vector<PersonId>{0, 1, 2});
}

TEST_CASE("a stochastic rule binds only people who meet eligibility") {
  // 2,000 households of two adults and two children; only adults may follow or
  // host.
  WorldState world = buildHouseholds(
      std::vector<std::vector<float>>(2000, {40.f, 38.f, 9.f, 5.f}));
  FollowConfig rule = stochasticStandingRule(0.3);
  rule.follower = {ageCrit(">=", 18)};
  rule.host = {ageCrit(">=", 18)};
  FollowSlots slots(world, {rule});
  const Bonds bonds = newBonds(slots.run(0.25));

  auto isAdult = [&](PersonId p) {
    return world.people[world.person_index.at(p)].age >= 18.f;
  };
  CHECK(!bonds.empty());
  for (const auto& [follower, host] : bonds) {
    CHECK(isAdult(follower));
    CHECK(isAdult(host));
  }
  const std::vector<PersonId> tried = sortedTriedHosts(slots);
  CHECK(tried.size() == 4000);
  CHECK(std::all_of(tried.begin(), tried.end(), isAdult));
}

// ===========================================================================
// Caps
// ===========================================================================

TEST_CASE("a cap keeps the same followers whatever order people are stored") {
  // One adult and six children; the rule caps the adult at two followers.
  auto bind = [](bool reversed) {
    WorldState world = buildHouseholds({{40.f, 3.f, 4.f, 5.f, 6.f, 7.f, 8.f}});
    if (reversed) reversePeople(world);
    FollowConfig rule = criteriaRule(18, 18);
    rule.max_followers = 2;
    FollowSlots slots(world, {rule});
    return newBonds(slots.run(0.25));
  };
  const Bonds forward = bind(false);
  CHECK(forward.size() == 2);
  CHECK(forward == bind(true));
}

TEST_CASE("a stochastic cap holds per host and survives a reordered world") {
  // 50 households of two adults and six children.
  auto bind = [](bool reversed) {
    WorldState world = buildHouseholds(std::vector<std::vector<float>>(
        50, {40.f, 41.f, 3.f, 4.f, 5.f, 6.f, 7.f, 8.f}));
    if (reversed) reversePeople(world);
    FollowConfig rule = stochasticStandingRule(0.5);
    rule.follower = {ageCrit("<", 18)};
    rule.host = {ageCrit(">=", 18)};
    rule.max_followers = 2;
    FollowSlots slots(world, {rule});
    return newBonds(slots.run(0.25));
  };
  const Bonds forward = bind(false);
  std::map<PersonId, int> followers_of;
  for (const auto& [follower, host] : forward) ++followers_of[host];
  CHECK(!followers_of.empty());
  for (const auto& [host, count] : followers_of) CHECK(count <= 2);
  CHECK(forward == bind(true));
}

TEST_CASE("a cap limits a network host's followers") {
  WorldState world = buildHouseholds({{40.f, 3.f, 4.f, 5.f, 6.f, 7.f, 8.f}});
  TestWorldFactory::addNetwork(
      world, "friends", {{0, 1}, {0, 2}, {0, 3}, {0, 4}, {0, 5}, {0, 6}});
  FollowConfig rule = networkRule(world, 10);
  rule.max_followers = 2;
  FollowSlots slots(world, {rule});
  const Bonds bonds = newBonds(slots.run(0.25));
  CHECK(bonds.size() == 2);
  for (const auto& [follower, host] : bonds) CHECK(host == 0);
}

// ===========================================================================
// Chains and loops
// ===========================================================================

TEST_CASE("a follower of a follower is placed with the Chain Root") {
  // Child 2 follows adult 1 under one rule; 1 follows 0 under another.
  const FollowConfig child = ageBandRule("child", {0, 10}, {18, 40});
  const FollowConfig adult = ageBandRule("adult", {18, 40}, {40, 200});
  for (const bool child_first : {true, false}) {
    CAPTURE(child_first);
    WorldState world = buildHouseholds({{50.f, 30.f, 5.f}, {45.f}, {45.f}});
    FollowSlots slots(world, child_first
                                 ? std::vector<FollowConfig>{child, adult}
                                 : std::vector<FollowConfig>{adult, child});
    slots.setOwnPlace(0, 1);
    slots.setOwnPlace(1, 2);
    const FollowSlotResult result = slots.run(0.25);

    CHECK(newBonds(result) == Bonds{{1, 0}, {2, 1}});
    CHECK(placedRoots(result) == Bonds{{1, 0}, {2, 0}});
    CHECK(slots.venueOf(1) == 1);
    CHECK(slots.venueOf(2) == 1);
    CHECK(result.loops_refused == 0);
  }
}

TEST_CASE("a middle host kept back by an exception is still passed over") {
  // As above, but the adult's own rule excepts what the root is doing, so only
  // the child moves: to the root, not to the adult they are bound to.
  const FollowConfig child = ageBandRule("child", {0, 10}, {18, 40});
  FollowConfig adult = ageBandRule("adult", {18, 40}, {40, 200});
  adult.activity_exception_ids = {0};
  WorldState world = buildHouseholds({{50.f, 30.f, 5.f}, {45.f}, {45.f}});
  FollowSlots slots(world, {child, adult});
  slots.setOwnPlace(0, 1);
  slots.setOwnPlace(1, 2);
  const FollowSlotResult result = slots.run(0.25);

  CHECK(slots.venueOf(1) == 2);
  CHECK(slots.venueOf(2) == 1);
  CHECK(placedRoots(result) == Bonds{{2, 0}});
}

TEST_CASE("a loop within a rule is cut at the same bond in any world order") {
  // 0 and 1 pick each other. Bonds are taken by host id, so 1's comes first
  // and 0's is refused.
  for (const bool reversed : {false, true}) {
    CAPTURE(reversed);
    WorldState world = buildHouseholds({{30.f, 31.f}, {30.f}});
    if (reversed) reversePeople(world);
    FollowSlots slots(world, {everyoneRule()});
    slots.setOwnPlace(0, 1);
    const FollowSlotResult result = slots.run(0.25);

    CHECK(result.loops_refused == 1);
    CHECK(placedRoots(result) == Bonds{{1, 0}});
    CHECK(slots.venueOf(0) == 1);
    CHECK(slots.venueOf(1) == 1);
  }
}

TEST_CASE("a loop across rules is cut at the later rule's bond") {
  // By host id alone 1's bond to 0 would win; the rules' order comes first.
  for (const bool reversed : {false, true}) {
    CAPTURE(reversed);
    WorldState world = buildHouseholds({{5.f, 50.f}, {30.f}});
    if (reversed) reversePeople(world);
    FollowSlots slots(world, {ageBandRule("up", {0, 10}, {18, 200}),
                              ageBandRule("down", {18, 200}, {0, 10})});
    slots.setOwnPlace(1, 1);
    const FollowSlotResult result = slots.run(0.25);

    CHECK(newBonds(result) == Bonds{{0, 1}, {1, 0}});
    CHECK(result.loops_refused == 1);
    CHECK(placedRoots(result) == Bonds{{0, 1}});
    CHECK(slots.venueOf(0) == 1);
  }
}

TEST_CASE("a long loop is cut once and the rest of the chain is kept") {
  // 0 -> 1 -> 2 -> 3 -> 0, one rule per bond; the last closes the loop.
  for (const bool reversed : {false, true}) {
    CAPTURE(reversed);
    WorldState world = buildHouseholds({{10.f, 20.f, 30.f, 40.f}, {50.f}});
    if (reversed) reversePeople(world);
    FollowSlots slots(world, {ageBandRule("a", {10, 20}, {20, 30}),
                              ageBandRule("b", {20, 30}, {30, 40}),
                              ageBandRule("c", {30, 40}, {40, 50}),
                              ageBandRule("d", {40, 50}, {10, 20})});
    slots.setOwnPlace(3, 1);
    const FollowSlotResult result = slots.run(0.25);

    CHECK(result.loops_refused == 1);
    CHECK(placedRoots(result) == Bonds{{0, 3}, {1, 3}, {2, 3}});
    for (PersonId person = 0; person < 4; ++person)
      CHECK(slots.venueOf(person) == 1);
  }
}

TEST_CASE("a stochastic bond refused for a loop is not tried again") {
  WorldState world = buildHouseholds({{30.f, 31.f}});
  FollowSlots slots(world, {stochasticStandingRule(1.0)});
  const FollowSlotResult first = slots.run(0.25);
  CHECK(newBonds(first) == Bonds{{0, 1}, {1, 0}});
  CHECK(first.loops_refused == 1);

  for (const double time : {0.5, 1.25}) {
    CAPTURE(time);
    const FollowSlotResult later = slots.run(time);
    CHECK(later.new_follows.empty());
    CHECK(later.loops_refused == 0);
    CHECK(placedRoots(later) == Bonds{{1, 0}});
  }
  // The refused host stays tried, which is why they never roll again.
  CHECK(sortedTriedHosts(slots) == std::vector<PersonId>{0, 1});
  CHECK(slots.manager.snapshot()[0].bonds ==
        std::vector<std::pair<PersonId, PersonId>>{{1, 0}});
}

TEST_CASE("a criteria bond refused for a loop is made and refused each day") {
  WorldState world = buildHouseholds({{30.f, 31.f}});
  FollowSlots slots(world, {everyoneRule()});
  for (const int day : {0, 1}) {
    CAPTURE(day);
    const FollowSlotResult rebuilt = slots.run(day + 0.25);
    CHECK(newBonds(rebuilt) == Bonds{{0, 1}, {1, 0}});
    CHECK(rebuilt.loops_refused == 1);
    CHECK(placedRoots(rebuilt) == Bonds{{1, 0}});

    // Between rebuilds it stays refused.
    const FollowSlotResult later = slots.run(day + 0.5);
    CHECK(later.new_follows.empty());
    CHECK(later.loops_refused == 0);
    CHECK(placedRoots(later) == Bonds{{1, 0}});
  }
}
