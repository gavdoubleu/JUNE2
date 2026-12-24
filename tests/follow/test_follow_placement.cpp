// Follow placement through whole slots: where each follower ends up.
//
// The first venue is everyone's home and the pool; hosts and followers are then
// sent to places of their own, so where a follower ends up says whether they
// went with their host.

#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "doctest.h"
#include "epidemiology/disease.h"
#include "epidemiology/policy.h"
#include "follow/follow_fixtures.h"
#include "policy_test_helpers.h"
#include "test_utils.h"
#include "transmission_fixtures.h"

using namespace june;
using namespace june::follow_fixtures;

namespace {

constexpr int16_t kResidence = 0;
constexpr int16_t kLeisure = 1;
constexpr int16_t kSchool = 2;
constexpr int16_t kNoActivity = -1;

// Venue ids and venue type ids are the same here.
constexpr VenueId kHome = 0;
constexpr VenueId kPub = 1;
constexpr VenueId kGrocery = 2;
constexpr uint8_t kPubType = 1;
constexpr uint8_t kGroceryType = 2;

// One household of the given ages, plus a pub and a grocery anyone can be sent
// to.
WorldState buildTown(const std::vector<float>& ages) {
  WorldState world = buildHouseholds({ages});
  world.activity_names = {"residence", "leisure", "school"};
  world.venue_type_names = {"household", "pub", "grocery"};
  addPartialPresenceVenue(world, kPubType);
  addPartialPresenceVenue(world, kGroceryType);
  world.buildIndices();
  return world;
}

// The adult (0) is at the pub for leisure unless told otherwise, and their
// child (1) would be at the grocery.
struct HostDay {
  VenueId venue = kPub;
  int16_t activity = kLeisure;
};

// Whether the child goes with the adult under this rule.
bool childFollows(const FollowConfig& rule, HostDay host,
                  int16_t child_activity) {
  WorldState world = buildTown({40.f, 5.f});
  FollowSlots slots(world, {rule});
  slots.setOwnPlace(0, host.venue, host.activity);
  slots.setOwnPlace(1, kGrocery, child_activity);
  const FollowSlotResult result = slots.run(0.25);

  // Bound either way: an exception decides only where they go this slot.
  REQUIRE(newBonds(result) == std::map<PersonId, PersonId>{{1, 0}});
  const bool follows = slots.venueOf(1) == host.venue;
  CHECK(slots.venueOf(1) == (follows ? host.venue : kGrocery));
  CHECK(result.placements.size() == (follows ? 1u : 0u));
  return follows;
}

}  // namespace

TEST_CASE("a slot moves a follower to the venue their host is at") {
  // An adult (0) and child (1) live at venue 0, another adult (2) at venue 1.
  WorldState world = buildHouseholds({{40.f, 5.f}, {50.f}});
  FollowSlots slots(world, {criteriaRule(10, 18)});

  // The first adult visits the second; the child would have stayed at home.
  slots.setOwnPlace(0, 1);
  const FollowSlotResult result = slots.run(0.25);

  CHECK(slots.venueOf(0) == 1);
  CHECK(slots.venueOf(1) == 1);
  CHECK(slots.venueOf(2) == 1);
  REQUIRE(result.new_follows.size() == 1);
  CHECK(result.new_follows[0].rule_id == 0);
  CHECK(result.new_follows[0].follower == 1);
  CHECK(result.new_follows[0].host == 0);
  REQUIRE(result.placements.size() == 1);
  CHECK(result.placements[0].follower == 1);
  CHECK(result.placements[0].root == 0);
  CHECK(result.loops_refused == 0);

  // Next slot the adult is home again and the child would have been out. The
  // bond is not a new one.
  slots.setOwnPlace(0, 0);
  slots.setOwnPlace(1, 1);
  CHECK(slots.run(0.5).new_follows.empty());
  CHECK(slots.venueOf(1) == 0);
}

// ===========================================================================
// Mirroring exceptions
// ===========================================================================

TEST_CASE("with no exceptions a follower always mirrors its host") {
  const FollowConfig rule = criteriaRule(10, 18);
  CHECK(childFollows(rule, {}, kSchool));
  CHECK(childFollows(rule, {kPub, kResidence}, kLeisure));
  CHECK(childFollows(rule, {}, kNoActivity));
}

TEST_CASE("an excepted host activity keeps the follower on its own schedule") {
  FollowConfig rule = criteriaRule(10, 18);
  rule.activity_exception_ids = {kLeisure};
  CHECK_FALSE(childFollows(rule, {kPub, kLeisure}, kNoActivity));
  CHECK(childFollows(rule, {kPub, kResidence}, kNoActivity));
  // It is the host's activity that counts, never the follower's.
  CHECK(childFollows(rule, {kPub, kResidence}, kLeisure));
}

TEST_CASE(
    "an excepted host venue type keeps the follower on its own schedule") {
  FollowConfig rule = criteriaRule(10, 18);
  rule.venue_exception_type_ids = {kPubType};
  CHECK_FALSE(childFollows(rule, {kPub, kLeisure}, kNoActivity));
  CHECK(childFollows(rule, {kHome, kLeisure}, kNoActivity));
  // It is the host's venue that counts, never the follower's.
  rule.venue_exception_type_ids = {kGroceryType};
  CHECK(childFollows(rule, {kPub, kLeisure}, kNoActivity));
}

TEST_CASE("a follower with an excepted activity of its own keeps it") {
  FollowConfig rule = criteriaRule(10, 18);
  rule.follower_activity_exception_ids = {kSchool};
  CHECK_FALSE(childFollows(rule, {}, kSchool));
  // A follower with nothing of its own on has nothing to protect.
  CHECK(childFollows(rule, {}, kNoActivity));
  CHECK(childFollows(rule, {}, kLeisure));
  // It is the follower's activity that counts, never the host's.
  CHECK(childFollows(rule, {kPub, kSchool}, kLeisure));
}

TEST_CASE("the three exceptions are ORed") {
  FollowConfig rule = criteriaRule(10, 18);
  rule.activity_exception_ids = {kLeisure};
  rule.venue_exception_type_ids = {kPubType};
  rule.follower_activity_exception_ids = {kSchool};
  CHECK_FALSE(childFollows(rule, {kHome, kLeisure}, kNoActivity));
  CHECK_FALSE(childFollows(rule, {kPub, kResidence}, kNoActivity));
  CHECK_FALSE(childFollows(rule, {kHome, kResidence}, kSchool));
  CHECK(childFollows(rule, {kHome, kResidence}, kLeisure));
}

TEST_CASE("in a chain a rule's exceptions look at the Chain Root's place") {
  // The child (2) follows the teenager (1), who follows the adult (0). The
  // adult is at the pub; the teenager would have been at the grocery.
  auto childVenue = [](const FollowConfig& child_rule) {
    WorldState world = buildTown({40.f, 15.f, 5.f});
    FollowSlots slots(
        world, {ageBandRule("teenagers", {13, 18}, {18, 200}), child_rule});
    slots.setOwnPlace(0, kPub, kLeisure);
    slots.setOwnPlace(1, kGrocery, kSchool);
    slots.setOwnPlace(2, kHome, kNoActivity);
    slots.run(0.25);
    CHECK(slots.venueOf(1) == kPub);
    return slots.venueOf(2);
  };
  const FollowConfig plain = ageBandRule("children", {0, 10}, {13, 18});

  FollowConfig rule = plain;
  rule.venue_exception_type_ids = {kPubType};
  CHECK(childVenue(rule) == kHome);
  rule.venue_exception_type_ids = {kGroceryType};
  CHECK(childVenue(rule) == kPub);

  rule = plain;
  rule.activity_exception_ids = {kLeisure};
  CHECK(childVenue(rule) == kHome);
  rule.activity_exception_ids = {kSchool};
  CHECK(childVenue(rule) == kPub);
}

TEST_CASE("an unresolvable host venue type is not silently followable") {
  // Every rank types every venue, so a host at an untyped one is at an id that
  // names no venue at all: a defect, whatever the rule excepts.
  constexpr VenueId kNoSuchVenue = 99;
  FollowConfig rule = criteriaRule(10, 18);
  for (const bool with_exception : {false, true}) {
    if (with_exception) rule.venue_exception_type_ids = {kPubType};
    WorldState world = buildTown({40.f, 5.f});
    FollowSlots slots(world, {rule});
    slots.setOwnPlace(0, kNoSuchVenue, kLeisure);
    CHECK_THROWS_AS(slots.run(0.25), std::runtime_error);
  }
}

// ===========================================================================
// The follower's own policies
// ===========================================================================
//
// Following moves the follower to the host's venue, so the policy question is
// about that venue, not the one the follower is scheduled to. A venue-gated
// policy (close_pubs: leisure at pub) asked about the follower's own grocery
// would wave them through, straight into the closed pub.

namespace {

// A policy sending leisure home, gated to the named venue types (empty: any
// venue), that applies to one person only.
void addClosurePolicy(PolicyManager& policies, WorldState& world,
                      const std::vector<std::string>& venue_types,
                      PersonId applies_to) {
  TemporalPolicy policy;
  policy.name = "closure";
  policy.window.start_time = 0.0;
  policy.window.end_time = 10.0;
  policy.action.override_activities = {"leisure"};
  policy.action.override_venue_types.insert(venue_types.begin(),
                                            venue_types.end());
  policy.action.replacement_activity = "residence";
  policy.action.compliance_rate = 1.0;
  policy.resolve(world);
  policies.addTemporalPolicy(policy);
  // Normally set by precomputePolicyApplicability.
  policy_test::importApplicable(policies,
                                world.people[world.person_index.at(applies_to)],
                                PolicyMask{}, 1);
}

// Where the child (1), at the grocery for leisure, ends up when the adult (0)
// is at host_venue and a closure applies to one of them.
VenueId childVenueUnderClosure(const std::vector<std::string>& venue_types,
                               VenueId host_venue, PersonId applies_to = 1) {
  WorldState world = buildTown({40.f, 5.f});
  PolicyManager policies(world);
  addClosurePolicy(policies, world, venue_types, applies_to);
  FollowSlots slots(world, {criteriaRule(10, 18)}, {}, &policies);
  slots.setOwnPlace(0, host_venue, kLeisure);
  slots.setOwnPlace(1, kGrocery, kLeisure);
  slots.run(5.0);
  return slots.venueOf(1);
}

// A Disease whose only stage is "sick", lasting 100 days, so the symptom the
// policy triggers on is the same at every time the test asks about.
Disease buildAlwaysSickDisease() {
  TransmissionParams transmission;
  transmission.mode = InfectiousnessMode::STAGE_DRIVEN;
  auto curve = std::make_shared<ConstantCurve>(1.0);
  transmission.stage_curves["sick"] = curve;
  transmission.symptom_id_curves = {nullptr, curve};

  std::vector<SymptomTag> symptom_tags = {{"healthy", -1, 0}, {"sick", 1, 1}};
  DiseaseStageSettings stage_settings;
  stage_settings.recovered_stages = {"healthy"};

  TrajectoryDefinition trajectory;
  trajectory.selection_key = "general";
  trajectory.severity = 1.0;
  trajectory.stages.push_back({"sick", {"constant", {{"value", 100.0}}}});

  return Disease("TestDisease", symptom_tags, stage_settings, {trajectory}, {},
                 transmission);
}

}  // namespace

TEST_CASE("a venue-gated policy on the host's venue stops the mirror") {
  CHECK(childVenueUnderClosure({"pub"}, kPub) == kGrocery);
  // Same policy, host somewhere the gate does not name: the child follows.
  CHECK(childVenueUnderClosure({"pub"}, kHome) == kHome);
  // Only the follower's own policy counts, not one that applies to the host.
  CHECK(childVenueUnderClosure({"pub"}, kPub, /*applies_to=*/0) == kPub);
}

TEST_CASE("the mirror gate keys on the host's venue type, not the follower's") {
  // Closing the grocery the child would be at does not keep them there.
  CHECK(childVenueUnderClosure({"grocery"}, kPub) == kPub);
}

TEST_CASE("an activity-only policy stops the mirror wherever the host is") {
  CHECK(childVenueUnderClosure({}, kPub) == kGrocery);
  CHECK(childVenueUnderClosure({}, kHome) == kGrocery);
}

TEST_CASE("the mirror gate pins nobody at the host's venue") {
  // A child on a trip, sick, under a freeze_in_place policy. Keeping them off
  // the mirror must not also start the freeze: the venue asked about is the
  // host's, so a pin written here would hold them there for the whole freeze.
  WorldState world = buildTown({40.f, 5.f});
  Disease disease = buildAlwaysSickDisease();

  PolicyManager policies(world);
  SymptomPolicy freeze_when_sick;
  freeze_when_sick.name = "freeze_traveller_when_sick";
  freeze_when_sick.trigger_symptoms = {"sick"};
  freeze_when_sick.action.override_activities = {"leisure"};
  freeze_when_sick.action.replacement_activity = "residence";
  freeze_when_sick.action.compliance_rate = 1.0;
  // Set before adding: resolve() only fills this in from a named schedule.
  freeze_when_sick.action.replacement_schedule_idx = 0;
  policies.addSymptomPolicy(freeze_when_sick);
  policies.resolveAll(disease);

  Person& child = world.people[1];
  child.infection = std::make_unique<Infection>(&disease, 0.0, &child, 42,
                                                kNoTransmissionContext, nullptr,
                                                "household", 0);
  policy_test::importApplicable(policies, child, 1, PolicyMask{});
  constexpr int16_t kHoppedSchedule = 3;
  constexpr int16_t kReturnSchedule = 1;
  child.schedule_hop = ScheduleHop::begin(kHoppedSchedule, kReturnSchedule);

  FollowSlots slots(world, {criteriaRule(10, 18)}, {}, &policies);
  slots.setOwnPlace(0, kPub, kLeisure);
  slots.setOwnPlace(1, kGrocery, kLeisure);
  // Bound, so it is the policy that keeps them where they were.
  REQUIRE(newBonds(slots.run(5.0)) == std::map<PersonId, PersonId>{{1, 0}});
  CHECK(slots.venueOf(1) == kGrocery);

  CHECK(policies.getFrozenStates().empty());
  CHECK(child.schedule_hop.hopped_schedule_id == kHoppedSchedule);
  CHECK(child.schedule_hop.return_schedule_id == kReturnSchedule);
}

// ===========================================================================
// Followers and lines
// ===========================================================================
//
// People ride a line for part of a slot, in one of its groups. Riders are dealt
// into groups before followers are placed, so a follower who goes with a riding
// host has to take over the host's whole journey, and a rider can only follow a
// host who is riding too.

namespace {

constexpr int16_t kCommute = 1;

// An adult (0), two children (1 and 2) and six other adults (3 to 8) who share
// a home. Both children follow the adult, whom they know through a network, so
// nobody needs a household for the pool. There are two trains and a bus, with
// groups of two.
struct Lines {
  WorldState world;
  Config config;
  uint8_t train_type, bus_type;
  VenueId train, second_train, bus;

  Lines() {
    world =
        buildHouseholds({{40.f, 5.f, 6.f, 30.f, 31.f, 32.f, 33.f, 34.f, 35.f}});
    world.activity_names = {"residence", "commute"};
    TestWorldFactory::addNetwork(world, "friends", {{0, 1}, {0, 2}});
    train_type =
        addPartialPresenceVenueType(world, config.simulation, "train", 2);
    bus_type = addPartialPresenceVenueType(world, config.simulation, "bus", 2);
    train = addPartialPresenceVenue(world, train_type);
    second_train = addPartialPresenceVenue(world, train_type);
    bus = addPartialPresenceVenue(world, bus_type);
    world.buildIndices();
  }

  FollowConfig rule() { return networkRule(world, 10); }
};

std::vector<VenueId> legsOf(const RuntimeGroupAllocator& allocator,
                            PersonId person) {
  const std::span<const VenueId> legs = allocator.legsOf(person);
  return {legs.begin(), legs.end()};
}

}  // namespace

TEST_CASE("a follower takes over their host's whole journey") {
  Lines lines;
  // The adult takes a train then a bus. The first child would have taken the
  // other train; the second would have been at home.
  std::vector<PartialPresenceLegSpec> legs = {
      {0, lines.train, 5.f, 20.f},
      {0, lines.bus, 25.f, 40.f},
      {1, lines.second_train, 0.f, 50.f},
  };
  for (PersonId other = 3; other <= 8; ++other) {
    legs.push_back({other, lines.train, 0.f, 60.f});
    legs.push_back({other, lines.bus, 0.f, 60.f});
  }
  addPartialPresenceLegs(lines.world, kCommute, legs);
  RuntimeGroupAllocator allocator(lines.world, lines.config);
  FollowSlots slots(lines.world, {lines.rule()}, {}, nullptr, &allocator);
  slots.setOwnPlace(0, lines.train, kCommute);
  slots.setOwnPlace(1, lines.second_train, kCommute);
  for (PersonId other = 3; other <= 8; ++other)
    slots.setOwnPlace(other, lines.train, kCommute);
  slots.run(0.25);

  const std::vector<VenueId> journey = {lines.train, lines.bus};
  REQUIRE(legsOf(allocator, 0) == journey);
  // Several groups on each line, so sharing the host's is not a given.
  REQUIRE(allocator.getNumGroups(lines.train) > 1);
  REQUIRE(allocator.getNumGroups(lines.bus) > 1);
  for (const PersonId child : {1, 2}) {
    CAPTURE(child);
    CHECK(slots.venueOf(child) == lines.train);
    // The host's legs and nothing else: their own are given up.
    CHECK(legsOf(allocator, child) == journey);
    for (const VenueId leg : journey) {
      CAPTURE(leg);
      CHECK(allocator.getGroupIndex(leg, child) ==
            allocator.getGroupIndex(leg, 0));
      const EffectiveWindow window = allocator.getPresenceWindow(leg, child);
      const EffectiveWindow host_window = allocator.getPresenceWindow(leg, 0);
      CHECK(window.eff_board == host_window.eff_board);
      CHECK(window.eff_alight == host_window.eff_alight);
    }
  }
  CHECK(allocator.ridersByVenue().count(lines.second_train) == 0);
}

TEST_CASE("one excepted leg keeps the follower off the whole journey") {
  Lines lines;
  // The adult's place names the train; only the bus is excepted.
  addPartialPresenceLegs(lines.world, kCommute,
                         {{0, lines.train, 5.f, 20.f},
                          {0, lines.bus, 25.f, 40.f},
                          {1, lines.second_train, 0.f, 50.f}});
  RuntimeGroupAllocator allocator(lines.world, lines.config);
  FollowConfig rule = lines.rule();
  rule.venue_exception_type_ids = {lines.bus_type};
  FollowSlots slots(lines.world, {rule}, {}, nullptr, &allocator);
  slots.setOwnPlace(0, lines.train, kCommute);
  slots.setOwnPlace(1, lines.second_train, kCommute);
  const FollowSlotResult result = slots.run(0.25);

  REQUIRE(newBonds(result) == std::map<PersonId, PersonId>{{1, 0}, {2, 0}});
  CHECK(result.placements.empty());
  CHECK(slots.venueOf(1) == lines.second_train);
  CHECK(legsOf(allocator, 1) == std::vector<VenueId>{lines.second_train});
  CHECK(slots.venueOf(2) == kHome);
  CHECK(legsOf(allocator, 2).empty());
}

TEST_CASE("a follower on a line is never moved to a host who is not on one") {
  Lines lines;
  const VenueId elsewhere = addPartialPresenceVenue(lines.world, 0);
  lines.world.buildIndices();
  addPartialPresenceLegs(lines.world, kCommute,
                         {{1, lines.second_train, 0.f, 50.f}});
  RuntimeGroupAllocator allocator(lines.world, lines.config);
  FollowSlots slots(lines.world, {lines.rule()}, {}, nullptr, &allocator);
  slots.setOwnPlace(0, elsewhere, kResidence);
  slots.setOwnPlace(1, lines.second_train, kCommute);
  const FollowSlotResult result = slots.run(0.25);

  REQUIRE(newBonds(result) == std::map<PersonId, PersonId>{{1, 0}, {2, 0}});
  // The rider stays aboard; the child at home is free to go.
  CHECK(slots.venueOf(1) == lines.second_train);
  CHECK(legsOf(allocator, 1) == std::vector<VenueId>{lines.second_train});
  CHECK(slots.venueOf(2) == elsewhere);
}
