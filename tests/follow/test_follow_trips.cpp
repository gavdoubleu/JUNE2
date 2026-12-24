// Follow bonds over time, through whole slots: trips, deaths, and saving and
// restoring bonds.
//
// Children follow adults they live with. Hosts are sent to a venue of their
// own, so where a child ends up says whose bond moved them.

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "doctest.h"
#include "follow/follow_fixtures.h"

using namespace june;
using namespace june::follow_fixtures;

using Bonds = std::map<PersonId, PersonId>;
using BondList = std::vector<std::pair<PersonId, PersonId>>;
using People = std::vector<PersonId>;

// Every adult hosts, once per trip or once for the run, and gathers the
// children they live with.
static FollowConfig stochasticRule(FollowConfig::Span span) {
  FollowConfig fc = criteriaRule(18, 18);
  fc.name = "rolled";
  fc.establishment = FollowConfig::Establishment::Stochastic;
  fc.span = span;
  return fc;
}

// The one stochastic rule's bonds and Tried Hosts, sorted.
static FollowRuleSnapshot saved(const FollowSlots& slots) {
  const std::vector<FollowRuleSnapshot> rules = sortedSnapshot(slots);
  REQUIRE(rules.size() == 1);
  return rules[0];
}

// ===========================================================================
// Deaths
// ===========================================================================

TEST_CASE("a criteria follower whose host dies is rebound the next day") {
  WorldState world = buildHouseholds({{40.f, 41.f, 5.f}, {30.f}, {30.f}});
  FollowSlots slots(world, {criteriaRule(18, 18)});
  slots.setOwnPlace(0, 1);
  slots.setOwnPlace(1, 2);
  slots.run(0.25);
  CHECK(slots.venueOf(2) == 1);

  // For the rest of the day the child keeps their own schedule.
  slots.kill(0);
  for (const double time : {0.5, 0.75}) {
    CAPTURE(time);
    const FollowSlotResult result = slots.run(time);
    CHECK(result.new_follows.empty());
    CHECK(result.placements.empty());
    CHECK(slots.venueOf(2) == 0);
  }

  CHECK(newBonds(slots.run(1.25)) == Bonds{{2, 1}});
  CHECK(slots.venueOf(2) == 2);
}

TEST_CASE("a stochastic standing host who dies leaves no bond and no trace") {
  WorldState world = buildHouseholds({{40.f, 41.f, 5.f}, {30.f}});
  FollowSlots slots(world, {stochasticRule(FollowConfig::Span::Standing)});
  slots.setOwnPlace(0, 1);
  slots.run(0.25);
  CHECK(slots.venueOf(2) == 1);
  CHECK(saved(slots).bonds == BondList{{2, 0}});
  CHECK(saved(slots).tried_hosts == People{0, 1, 3});

  slots.kill(0);
  CHECK(slots.run(0.5).placements.empty());
  CHECK(slots.venueOf(2) == 0);
  CHECK(saved(slots).bonds.empty());
  CHECK(saved(slots).tried_hosts == People{1, 3});
}

TEST_CASE("when a Chain Root dies the follower goes to the middle host") {
  // Child 2 follows adult 1, who follows 0.
  for (const auto establishment : {FollowConfig::Establishment::Criteria,
                                   FollowConfig::Establishment::Stochastic}) {
    CAPTURE(static_cast<int>(establishment));
    FollowConfig child = ageBandRule("child", {0, 10}, {18, 40});
    FollowConfig adult = ageBandRule("adult", {18, 40}, {40, 200});
    child.establishment = adult.establishment = establishment;
    WorldState world = buildHouseholds({{50.f, 30.f, 5.f}, {45.f}, {45.f}});
    FollowSlots slots(world, {child, adult});
    slots.setOwnPlace(0, 1);
    slots.setOwnPlace(1, 2);
    CHECK(placedRoots(slots.run(0.25)) == Bonds{{1, 0}, {2, 0}});
    CHECK(slots.venueOf(2) == 1);

    slots.kill(0);
    CHECK(placedRoots(slots.run(0.5)) == Bonds{{2, 1}});
    CHECK(slots.venueOf(1) == 2);
    CHECK(slots.venueOf(2) == 2);
  }
}

// ===========================================================================
// Trips
// ===========================================================================

TEST_CASE("a trip's follower is released at its end and gathered on the next") {
  WorldState world = buildHouseholds({{40.f, 5.f}, {30.f}});
  FollowSlots slots(world, {stochasticRule(FollowConfig::Span::Hop)});
  slots.setOwnPlace(0, 1);
  CHECK(slots.run(0.25).new_follows.empty());

  for (const int trip : {1, 2}) {
    CAPTURE(trip);
    slots.startTrip(0);
    CHECK(newBonds(slots.run(trip + 0.25)) == Bonds{{1, 0}});
    CHECK(slots.venueOf(1) == 1);
    // Bound for the trip, not again each slot.
    CHECK(slots.run(trip + 0.5).new_follows.empty());
    CHECK(slots.venueOf(1) == 1);

    slots.endTrip(0);
    CHECK(slots.run(trip + 0.75).placements.empty());
    CHECK(slots.venueOf(1) == 0);
    CHECK(saved(slots).bonds.empty());
    CHECK(saved(slots).tried_hosts.empty());
  }
}

TEST_CASE("a trip's roll is keyed on the day the trip started") {
  // 200 households of an adult and a child; trips last four slots a repeat,
  // one day.
  const PersonId people = 400;
  WorldState world =
      buildHouseholds(std::vector<std::vector<float>>(200, {40.f, 5.f}));
  FollowConfig rule = stochasticRule(FollowConfig::Span::Hop);
  rule.probability = 0.5;
  ScheduleConfig schedule;
  schedule.schedule_types.resize(1);
  schedule.schedule_types[0].flat_slots.resize(4);

  // Who is gathered in a slot by hosts all slots_done into a trip.
  auto gathered = [&](FollowSlots& slots, double time, int16_t slots_done) {
    for (PersonId host = 0; host < people; host += 2)
      slots.startTrip(host, slots_done);
    return newBonds(slots.run(time));
  };

  FollowSlots slots(world, {rule}, schedule);
  const Bonds first = gathered(slots, 3.0, 0);
  CHECK(first.size() > 50);
  CHECK(first.size() < 150);
  for (PersonId host = 0; host < people; host += 2) slots.endTrip(host);
  slots.run(4.0);
  const Bonds second = gathered(slots, 5.0, 0);
  CHECK(!second.empty());
  CHECK(first != second);

  // A manager that first sees a trip part way through rolls as it would have
  // on the trip's first day.
  FollowSlots late_first(world, {rule}, schedule);
  CHECK(gathered(late_first, 4.25, 5) == first);
  FollowSlots late_second(world, {rule}, schedule);
  CHECK(gathered(late_second, 7.75, 11) == second);
}

TEST_CASE("a standing host rolls once, so never gathers someone freed later") {
  // Child 2 is on a trip of their own when their parent rolls.
  WorldState world = buildHouseholds({{40.f, 5.f, 6.f}, {30.f}});
  FollowSlots slots(world, {stochasticRule(FollowConfig::Span::Standing)});
  slots.setOwnPlace(0, 1);
  slots.startTrip(2);
  CHECK(newBonds(slots.run(0.25)) == Bonds{{1, 0}});

  slots.endTrip(2);
  for (const double time : {0.5, 1.25}) {
    CAPTURE(time);
    CHECK(slots.run(time).new_follows.empty());
    CHECK(slots.venueOf(1) == 1);
    CHECK(slots.venueOf(2) == 0);
  }
}

TEST_CASE("a follower whose host returns as another leaves is left behind") {
  // Hosts enrol before ended trips are released, so when 1 looks, child 2 is
  // still bound to 0. 1 does not look again.
  WorldState world = buildHouseholds({{40.f, 41.f, 5.f}, {30.f}, {30.f}});
  FollowSlots slots(world, {stochasticRule(FollowConfig::Span::Hop)});
  slots.setOwnPlace(0, 1);
  slots.setOwnPlace(1, 2);
  slots.startTrip(0);
  CHECK(newBonds(slots.run(0.25)) == Bonds{{2, 0}});

  slots.endTrip(0);
  slots.startTrip(1);
  for (const double time : {0.5, 0.75, 1.25}) {
    CAPTURE(time);
    const FollowSlotResult result = slots.run(time);
    CHECK(result.new_follows.empty());
    CHECK(result.placements.empty());
    CHECK(slots.venueOf(2) == 0);
    CHECK(saved(slots).bonds.empty());
    CHECK(saved(slots).tried_hosts == People{1});
  }
}

TEST_CASE("a host with a lower id takes a follower from a trip under way") {
  WorldState world = buildHouseholds({{40.f, 41.f, 5.f}, {30.f}, {30.f}});
  FollowSlots slots(world, {stochasticRule(FollowConfig::Span::Hop)});
  slots.setOwnPlace(0, 1);
  slots.setOwnPlace(1, 2);
  slots.startTrip(1);
  CHECK(newBonds(slots.run(0.25)) == Bonds{{2, 1}});
  CHECK(slots.venueOf(2) == 2);

  slots.startTrip(0);
  CHECK(newBonds(slots.run(0.5)) == Bonds{{2, 0}});
  CHECK(slots.venueOf(2) == 1);
  CHECK(saved(slots).bonds == BondList{{2, 0}});
}

TEST_CASE("a criteria hop host is followed only while on a trip") {
  WorldState world = buildHouseholds({{40.f, 5.f}, {30.f}});
  FollowConfig rule = criteriaRule(18, 18);
  rule.span = FollowConfig::Span::Hop;
  FollowSlots slots(world, {rule});
  slots.setOwnPlace(0, 1);

  // The bond is made whether or not the host is away.
  const FollowSlotResult before = slots.run(0.25);
  CHECK(newBonds(before) == Bonds{{1, 0}});
  CHECK(before.placements.empty());
  CHECK(slots.venueOf(1) == 0);

  slots.startTrip(0);
  CHECK(placedRoots(slots.run(0.5)) == Bonds{{1, 0}});
  CHECK(slots.venueOf(1) == 1);

  slots.endTrip(0);
  CHECK(slots.run(0.75).placements.empty());
  CHECK(slots.venueOf(1) == 0);
}

// ===========================================================================
// Saving and restoring
// ===========================================================================

TEST_CASE("a manager restored mid-trip carries on as the saved one would") {
  // Child 2 loses host 1 to host 0, whose trip then ends, so 2 is unbound while
  // 1 is still away. Child 4 follows 3 throughout.
  WorldState world =
      buildHouseholds({{40.f, 41.f, 5.f}, {42.f, 6.f}, {30.f}, {30.f}});
  const FollowConfig rule = stochasticRule(FollowConfig::Span::Hop);
  FollowSlots original(world, {rule});
  FollowSlots resumed(world, {rule});
  for (FollowSlots* slots : {&original, &resumed}) {
    slots->setOwnPlace(1, 2);
    slots->setOwnPlace(3, 3);
  }
  original.startTrip(1);
  original.startTrip(3);
  CHECK(newBonds(original.run(0.25)) == Bonds{{2, 1}, {4, 3}});
  original.startTrip(0);
  CHECK(newBonds(original.run(0.5)) == Bonds{{2, 0}});
  original.endTrip(0);
  original.run(0.75);
  CHECK(saved(original).bonds == BondList{{4, 3}});
  CHECK(saved(original).tried_hosts == People{1, 3});

  // Trips are on the world's people, so both managers see the same ones.
  CHECK(resumed.manager.restore(original.manager.snapshot()).empty());
  for (const double time : {1.25, 1.5}) {
    CAPTURE(time);
    for (FollowSlots* slots : {&original, &resumed}) {
      const FollowSlotResult result = slots->run(time);
      CHECK(result.new_follows.empty());
      CHECK(placedRoots(result) == Bonds{{4, 3}});
      CHECK(slots->venueOf(2) == 0);
      CHECK(slots->venueOf(4) == 3);
      CHECK(saved(*slots).bonds == BondList{{4, 3}});
      CHECK(saved(*slots).tried_hosts == People{1, 3});
    }
  }
}

TEST_CASE("restoring reports saved rules that the config no longer has") {
  WorldState world = buildHouseholds({{40.f, 30.f}, {50.f}});
  FollowConfig derived = criteriaRule(10, 18);
  derived.name = "derived";
  FollowConfig rolled = criteriaRule(200, 18);
  rolled.name = "rolled";
  rolled.establishment = FollowConfig::Establishment::Stochastic;
  FollowSlots slots(world, {derived, rolled});

  // "derived" is in the config, but works its bonds out and restores none.
  const std::vector<std::string> dropped =
      slots.manager.restore({{"gone", {{1, 0}}, {0}},
                             {"rolled", {{1, 0}}, {0}},
                             {"derived", {}, {}}});
  CHECK(dropped == std::vector<std::string>{"gone", "derived"});

  const std::vector<FollowRuleSnapshot> kept = slots.manager.snapshot();
  REQUIRE(kept.size() == 1);
  CHECK(kept[0].rule_name == "rolled");
  CHECK(kept[0].bonds == std::vector<std::pair<PersonId, PersonId>>{{1, 0}});
  CHECK(kept[0].tried_hosts == std::vector<PersonId>{0});
}
