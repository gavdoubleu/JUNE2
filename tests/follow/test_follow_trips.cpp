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
#include "simulation/follow_rules/bindings.h"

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

TEST_CASE("a trip's follower stays through its last slot, then is released") {
  WorldState world = buildHouseholds({{40.f, 5.f}, {30.f}});
  FollowSlots slots(world, {stochasticRule(FollowConfig::Span::Hop)});
  slots.setOwnPlace(0, 1);
  CHECK(slots.run(0.25).new_follows.empty());

  // The second trip starts the slot after the first ends, and rolls again.
  for (const double start : {1.0, 1.75}) {
    CAPTURE(start);
    slots.startTrip(0);
    CHECK(newBonds(slots.run(start)) == Bonds{{1, 0}});
    CHECK(slots.venueOf(1) == 1);
    // Bound for the trip, not again each slot.
    CHECK(slots.run(start + 0.25).new_follows.empty());
    CHECK(slots.venueOf(1) == 1);

    slots.finishTrip(0);
    const FollowSlotResult last = slots.run(start + 0.5);
    CHECK(last.new_follows.empty());
    CHECK(placedRoots(last) == Bonds{{1, 0}});
    CHECK(slots.venueOf(1) == 1);
    // A checkpoint taken now holds nothing of the trip.
    CHECK(saved(slots).bonds.empty());
    CHECK(saved(slots).tried_hosts.empty());
  }

  CHECK(slots.run(2.5).placements.empty());
  CHECK(slots.venueOf(1) == 0);
}

TEST_CASE("a trip of one slot gathers followers for that slot") {
  WorldState world = buildHouseholds({{40.f, 5.f}, {30.f}});
  FollowSlots slots(world, {stochasticRule(FollowConfig::Span::Hop)});
  slots.setOwnPlace(0, 1);
  slots.finishTrip(0);
  CHECK(newBonds(slots.run(1.0)) == Bonds{{1, 0}});
  CHECK(slots.venueOf(1) == 1);
  CHECK(saved(slots).bonds.empty());
  CHECK(saved(slots).tried_hosts.empty());
}

TEST_CASE("a visit starting as a trip ends is a trip of its own") {
  WorldState world = buildHouseholds({{40.f, 5.f}, {30.f}});
  FollowSlots slots(world, {stochasticRule(FollowConfig::Span::Hop)});
  slots.setOwnPlace(0, 1);
  slots.startTrip(0);
  slots.run(1.0);

  slots.finishTrip(0);
  slots.startTrip(0);
  const FollowSlotResult last = slots.run(1.25);
  CHECK(last.new_follows.empty());
  CHECK(placedRoots(last) == Bonds{{1, 0}});
  CHECK(saved(slots).bonds.empty());
  CHECK(saved(slots).tried_hosts.empty());

  // The host is away throughout, but rolls again for the visit.
  CHECK(newBonds(slots.run(1.5)) == Bonds{{1, 0}});
  CHECK(slots.venueOf(1) == 1);
}

TEST_CASE("someone in the last slot of their own trip is not gathered") {
  WorldState world = buildHouseholds({{40.f, 5.f, 6.f}, {30.f}});
  FollowSlots slots(world, {stochasticRule(FollowConfig::Span::Hop)});
  slots.setOwnPlace(0, 1);
  slots.startTrip(1);
  slots.run(0.25);

  slots.finishTrip(1);
  slots.startTrip(0);
  CHECK(newBonds(slots.run(0.5)) == Bonds{{2, 0}});
  CHECK(slots.venueOf(1) == 0);
  // Their parent looks once a trip, so does not pick them up later.
  CHECK(slots.run(0.75).new_follows.empty());
  CHECK(slots.venueOf(1) == 0);
}

TEST_CASE("a standing host keeps their followers when a trip ends") {
  WorldState world = buildHouseholds({{40.f, 5.f}, {30.f}});
  FollowSlots slots(world, {stochasticRule(FollowConfig::Span::Standing)});
  slots.setOwnPlace(0, 1);
  slots.startTrip(0);
  CHECK(newBonds(slots.run(0.25)) == Bonds{{1, 0}});
  slots.finishTrip(0);
  for (const double time : {0.5, 0.75}) {
    CAPTURE(time);
    CHECK(placedRoots(slots.run(time)) == Bonds{{1, 0}});
    CHECK(saved(slots).bonds == BondList{{1, 0}});
  }
}

TEST_CASE("a trip's roll is keyed on the day the host enrols") {
  // 200 households of an adult and a child.
  const PersonId people = 400;
  WorldState world =
      buildHouseholds(std::vector<std::vector<float>>(200, {40.f, 5.f}));
  FollowConfig rule = stochasticRule(FollowConfig::Span::Hop);
  rule.probability = 0.5;

  // Who is gathered in a slot by hosts all slots_done into a trip.
  auto gathered = [&](FollowSlots& slots, double time, int16_t slots_done) {
    for (PersonId host = 0; host < people; host += 2)
      slots.startTrip(host, slots_done);
    return newBonds(slots.run(time));
  };
  // Who a roll under this day would gather.
  auto rolledUnder = [&](int day) {
    Bonds bonds;
    for (PersonId host = 0; host < people; host += 2)
      if (follow_detail::hostRollsFollow(rule, kFollowSeed, host, day))
        bonds[host + 1] = host;
    return bonds;
  };
  REQUIRE(rolledUnder(3).size() > 50);
  REQUIRE(rolledUnder(3).size() < 150);
  REQUIRE(rolledUnder(3) != rolledUnder(5));

  SUBCASE("each trip rolls afresh") {
    FollowSlots slots(world, {rule});
    CHECK(gathered(slots, 3.0, 1) == rolledUnder(3));
    for (PersonId host = 0; host < people; host += 2) slots.finishTrip(host);
    slots.run(4.0);
    CHECK(gathered(slots, 5.0, 1) == rolledUnder(5));
  }
  SUBCASE("a trip of one slot a day rolls once, under its first day") {
    // The first slot has run by the time follows are settled, so a trip start
    // worked out from slots done would come out a day early.
    FollowSlots slots(world, {rule});
    CHECK(gathered(slots, 3.0, 1) == rolledUnder(3));
    CHECK(gathered(slots, 4.0, 2).empty());
    CHECK(gathered(slots, 5.0, 3).empty());
    CHECK(saved(slots).bonds.size() == rolledUnder(3).size());
  }
  SUBCASE("a trip first seen part way through rolls under that day") {
    FollowSlots slots(world, {rule});
    CHECK(gathered(slots, 5.25, 9) == rolledUnder(5));
  }
}

TEST_CASE("a trip's random pool venue is drawn under the day the host enrols") {
  // Host 3h is in two venues, each shared with one child.
  const PersonId hosts = 100;
  std::vector<float> ages;
  std::vector<std::vector<PersonId>> venues;
  for (PersonId h = 0; h < hosts; ++h) {
    ages.insert(ages.end(), {40.f, 5.f, 5.f});
    venues.push_back({3 * h, 3 * h + 1});
    venues.push_back({3 * h, 3 * h + 2});
  }
  WorldState world = buildSharedVenues(ages, venues);
  FollowConfig rule = stochasticRule(FollowConfig::Span::Hop);
  rule.pool.venue_choice = FollowPool::VenueChoice::Random;

  auto drawnUnder = [&](int day) {
    Bonds bonds;
    for (PersonId h = 0; h < hosts; ++h) {
      const std::vector<VenueId> drawn = follow_detail::poolVenues(
          world, rule, kFollowSeed, world.people[3 * h], day);
      REQUIRE(drawn.size() == 1);
      bonds[drawn[0] == 2 * h ? 3 * h + 1 : 3 * h + 2] = 3 * h;
    }
    return bonds;
  };
  REQUIRE(drawnUnder(3) != drawnUnder(2));

  FollowSlots slots(world, {rule});
  for (PersonId h = 0; h < hosts; ++h) slots.startTrip(3 * h, 1);
  CHECK(newBonds(slots.run(3.0)) == drawnUnder(3));
}

TEST_CASE("a standing host rolls once, so never gathers someone freed later") {
  // Child 2 is on a trip of their own when their parent rolls.
  WorldState world = buildHouseholds({{40.f, 5.f, 6.f}, {30.f}});
  FollowSlots slots(world, {stochasticRule(FollowConfig::Span::Standing)});
  slots.setOwnPlace(0, 1);
  slots.startTrip(2);
  CHECK(newBonds(slots.run(0.25)) == Bonds{{1, 0}});

  slots.finishTrip(2);
  for (const double time : {0.5, 1.25}) {
    CAPTURE(time);
    CHECK(slots.run(time).new_follows.empty());
    CHECK(slots.venueOf(1) == 1);
    CHECK(slots.venueOf(2) == 0);
  }
}

TEST_CASE("a shared follower is free for a trip after their host's last slot") {
  WorldState world = buildHouseholds({{40.f, 41.f, 5.f}, {30.f}, {30.f}});
  FollowSlots slots(world, {stochasticRule(FollowConfig::Span::Hop)});
  slots.setOwnPlace(0, 1);
  slots.setOwnPlace(1, 2);
  slots.startTrip(0);
  CHECK(newBonds(slots.run(0.25)) == Bonds{{2, 0}});
  slots.finishTrip(0);

  SUBCASE("starting the next slot, it gathers them") {
    CHECK(placedRoots(slots.run(0.5)) == Bonds{{2, 0}});
    slots.startTrip(1);
    CHECK(newBonds(slots.run(0.75)) == Bonds{{2, 1}});
    CHECK(slots.venueOf(2) == 2);
  }
  SUBCASE("starting in that last slot, it leaves them behind") {
    // Child 2 is still with 0 when 1 looks, and 1 does not look again.
    slots.startTrip(1);
    const FollowSlotResult shared = slots.run(0.5);
    CHECK(shared.new_follows.empty());
    CHECK(placedRoots(shared) == Bonds{{2, 0}});
    CHECK(slots.venueOf(2) == 1);
    for (const double time : {0.75, 1.25}) {
      CAPTURE(time);
      const FollowSlotResult result = slots.run(time);
      CHECK(result.new_follows.empty());
      CHECK(result.placements.empty());
      CHECK(slots.venueOf(2) == 0);
      CHECK(saved(slots).bonds.empty());
      CHECK(saved(slots).tried_hosts == People{1});
    }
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

  // The last slot counts, and the bond outlives the trip.
  slots.finishTrip(0);
  CHECK(placedRoots(slots.run(0.625)) == Bonds{{1, 0}});
  CHECK(slots.venueOf(1) == 1);
  CHECK(slots.run(0.75).placements.empty());
  CHECK(slots.venueOf(1) == 0);

  // A second trip the same day needs no new bond.
  slots.startTrip(0);
  const FollowSlotResult again = slots.run(0.875);
  CHECK(again.new_follows.empty());
  CHECK(placedRoots(again) == Bonds{{1, 0}});
}

TEST_CASE(
    "a hop host off their trip is not followed, whatever other rules do") {
  // Kids follow their parent always, teens only on the parent's trips. Parent 4
  // follows 3, so there is a chain, which kid 5 is part of. Parent 0 is in
  // none.
  WorldState world = buildHouseholds(
      {{45.f, 12.f, 5.f}, {70.f, 30.f, 5.f, 12.f}, {30.f}, {30.f}});
  const FollowConfig kids = ageBandRule("kids", {0, 10}, {18, 60});
  FollowConfig teens = ageBandRule("teens", {10, 18}, {18, 60});
  teens.span = FollowConfig::Span::Hop;
  const FollowConfig parents = ageBandRule("parents", {18, 40}, {60, 200});
  FollowSlots slots(world, {kids, teens, parents});
  slots.setOwnPlace(0, 2);
  slots.setOwnPlace(3, 3);
  const Bonds without_teens{{2, 0}, {4, 3}, {5, 3}};

  CHECK(placedRoots(slots.run(0.25)) == without_teens);
  CHECK(slots.venueOf(1) == 0);
  CHECK(slots.venueOf(6) == 1);

  // On a trip they are followed, to the end of a chain made by another rule.
  slots.startTrip(0);
  slots.startTrip(4);
  CHECK(placedRoots(slots.run(0.5)) ==
        Bonds{{1, 0}, {2, 0}, {4, 3}, {5, 3}, {6, 3}});
  CHECK(slots.venueOf(1) == 2);
  CHECK(slots.venueOf(6) == 3);

  slots.finishTrip(0);
  slots.finishTrip(4);
  slots.run(0.625);
  CHECK(placedRoots(slots.run(0.75)) == without_teens);
  CHECK(slots.venueOf(1) == 0);
  CHECK(slots.venueOf(6) == 1);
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
  original.finishTrip(0);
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
