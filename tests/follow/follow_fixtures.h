#pragma once

// Shared worlds, rule builders and slot driver for the follow tests.
// Header-only and inline: every test file links into the one june_tests binary.

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "activity/runtime_group_allocator.h"
#include "core/config.h"
#include "core/world_state.h"
#include "simulation/follow_rules/follow_exchange.h"
#include "simulation/follow_rules/follow_manager.h"

namespace june::follow_fixtures {

// ---- Worlds ----

// A world of venues that people can share. venue_members[v] lists the members
// of venue v (all of type "household", pool venue type id 0); a person is
// assigned to every venue that lists them, as one activity with several venues.
// ages[i] is person i's age.
inline WorldState buildSharedVenues(
    const std::vector<float>& ages,
    const std::vector<std::vector<PersonId>>& venue_members) {
  WorldState world;
  world.venue_type_names = {"household"};
  world.activity_names = {"residence"};
  world.geo_level_names = {"city"};
  world.person_property_names = {"age"};
  GeographicalUnit gu;
  gu.id = 0;
  gu.name = "g";
  gu.level_id = 0;
  gu.parent_id = -1;
  world.geo_units.push_back(gu);

  for (size_t i = 0; i < ages.size(); ++i) {
    Person& p = world.people.emplace_back();
    p.id = static_cast<PersonId>(i);
    p.age = ages[i];
    p.geo_unit_id = 0;
    p.activity_meta_start = static_cast<uint32_t>(world.activity_meta.size());
    p.activity_meta_count = 1;
    Person::ActivityMeta meta;
    meta.activity_index = 0;
    meta.venue_start = static_cast<uint32_t>(world.activity_venues.size());
    meta.venue_count = 0;
    for (size_t v = 0; v < venue_members.size(); ++v) {
      for (PersonId m : venue_members[v]) {
        if (m != p.id) continue;
        world.activity_venues.push_back({static_cast<VenueId>(v), 0});
        ++meta.venue_count;
      }
    }
    world.activity_meta.push_back(meta);
  }
  for (size_t v = 0; v < venue_members.size(); ++v) {
    Venue venue;
    venue.id = static_cast<VenueId>(v);
    venue.type_id = 0;
    venue.geo_unit_id = 0;
    venue.parent_id = -1;
    venue.is_residence = true;
    venue.subset_start = static_cast<uint32_t>(world.subsets.size());
    venue.subset_count = 1;
    world.venues.push_back(venue);
    Subset s;
    s.venue_id = venue.id;
    s.subset_index = 0;
    s.subset_type_id = 0;
    s.member_start = static_cast<uint32_t>(world.subset_members.size());
    s.member_count = static_cast<uint32_t>(venue_members[v].size());
    world.subsets.push_back(s);
    world.subset_members.insert(world.subset_members.end(),
                                venue_members[v].begin(),
                                venue_members[v].end());
  }
  world.buildIndices();
  return world;
}

// Households: each inner vector is one household's member ages; ids run
// 0,1,2,... across households in order, and everyone lives in their own
// household venue only.
inline WorldState buildHouseholds(
    const std::vector<std::vector<float>>& households) {
  std::vector<float> ages;
  std::vector<std::vector<PersonId>> venues;
  for (const auto& household : households) {
    venues.emplace_back();
    for (float age : household) {
      venues.back().push_back(static_cast<PersonId>(ages.size()));
      ages.push_back(age);
    }
  }
  return buildSharedVenues(ages, venues);
}

// Store the people in the opposite order. Ids, and so every outcome a rule
// decides, should be unchanged. Call it before building a FollowSlots.
inline void reversePeople(WorldState& world) {
  std::reverse(world.people.begin(), world.people.end());
  world.buildIndices();
}

// ---- Rules ----

// One person criterion, built the way a config would spell it.
inline SelectionCriterion ageCrit(const std::string& op, double value) {
  SelectionCriterion c;
  c.property_path = "age";
  c.operator_type = op;
  c.value = value;
  return c;
}

// Resolve a rule's follower and host criteria against the world, as the config
// resolve step does.
inline void resolveCriteria(WorldState& world, FollowConfig& fc) {
  for (auto* side : {&fc.follower, &fc.host})
    for (SelectionCriterion& c : *side) c.resolveOrThrow(world, "test");
}

// A venue/criteria rule: followers are younger than max_age, hosts are at least
// min_host_age. Age is the axis these cases happen to use; the engine reads
// whatever criteria the rule carries.
inline FollowConfig criteriaRule(double max_age, double min_host_age) {
  FollowConfig fc;
  fc.enabled = true;
  fc.pool.venue_types = {"household"};
  fc.pool_venue_type_ids = {0};
  fc.establishment = FollowConfig::Establishment::Criteria;
  fc.span = FollowConfig::Span::Standing;
  fc.follower = {ageCrit("<", max_age)};
  fc.host = {ageCrit(">=", min_host_age)};
  return fc;
}

// Ages from `from` up to but not including `to`.
struct AgeBand {
  double from, to;
};

// A standing criteria rule in which one age band follows another.
inline FollowConfig ageBandRule(const std::string& name, AgeBand followers,
                                AgeBand hosts) {
  FollowConfig fc = criteriaRule(followers.to, hosts.from);
  fc.name = name;
  fc.follower.push_back(ageCrit(">=", followers.from));
  fc.host.push_back(ageCrit("<", hosts.to));
  return fc;
}

inline FollowConfig venueRule(FollowPool::VenueChoice choice) {
  FollowConfig fc;
  fc.enabled = true;
  fc.name = "rule";
  fc.pool.venue_types = {"household"};
  fc.pool.venue_choice = choice;
  fc.pool_venue_type_ids = {0};
  return fc;
}

inline FollowConfig networkRule(WorldState& world, double max_follower_age) {
  FollowConfig fc;
  fc.enabled = true;
  fc.name = "net";
  fc.pool.network = "friends";
  fc.network_idx = world.getNetworkTypeIndex("friends");
  fc.establishment = FollowConfig::Establishment::Criteria;
  fc.span = FollowConfig::Span::Standing;
  fc.follower = {ageCrit("<", max_follower_age)};
  fc.host = {ageCrit(">=", 18)};
  resolveCriteria(world, fc);
  return fc;
}

// ---- Slots ----

// The seed every FollowSlots runs under.
inline constexpr uint64_t kFollowSeed = 1;

// Runs whole slots of a set of follow rules through FollowManager. With the
// world split across ranks, each rank runs one of these over its own people,
// with an exchange that reaches the others.
// Everyone has a place of their own, by default the first venue they are
// assigned to, and is put back there before each slot, as the activity step
// does. Every rule logs, so a slot's result lists each bond it made. The world
// must outlive this.
class FollowSlots {
 public:
  // A line allocator has its groups dealt afresh each slot, before
  // anyone follows. policies and line_allocator must outlive this too.
  FollowSlots(WorldState& world, std::vector<FollowConfig> rules,
              PolicyManager* policies = nullptr,
              RuntimeGroupAllocator* line_allocator = nullptr,
              std::unique_ptr<FollowExchange> exchange =
                  std::make_unique<SerialFollowExchange>())
      : world_(world),
        follows_(resolved(world, std::move(rules))),
        line_allocator_(line_allocator),
        exchange_(std::move(exchange)),
        manager(world, follows_, kFollowSeed, policies, line_allocator,
                *exchange_) {
    for (const Person& person : world.people) {
      PersonLocation& own = own_locations_.emplace_back();
      own.person_id = person.id;
      if (person.activity_meta_count == 0) continue;
      const Person::ActivityMeta& meta =
          world.activity_meta[person.activity_meta_start];
      own.activity_index = meta.activity_index;
      if (meta.venue_count == 0) continue;
      own.venue_id = world.activity_venues[meta.venue_start].first;
      own.subset_index = 0;
    }
    locations_ = own_locations_;
  }

  // The manager points into this.
  FollowSlots(const FollowSlots&) = delete;
  FollowSlots& operator=(const FollowSlots&) = delete;

  // Where a person goes from the next slot on, unless they follow someone.
  void setOwnPlace(PersonId person, VenueId venue, int16_t activity = 0) {
    PersonLocation& own = own_locations_[indexOf(person)];
    own.venue_id = venue;
    own.subset_index = 0;
    own.activity_index = activity;
  }

  // slots_done is how far into the trip the person already is.
  void startTrip(PersonId person, int16_t slots_done = 0) {
    ScheduleHop& hop = world_.people[indexOf(person)].schedule_hop;
    hop = ScheduleHop::begin(/*hop_idx=*/0, /*return_idx=*/-1);
    hop.temp_slot_progress = slots_done;
  }
  // The next slot run is the last of this person's trip. As in a real slot,
  // the hop is cleared by the time follows are settled. A startTrip after this
  // and before the slot is a visit that starts as the trip ends.
  void finishTrip(PersonId person) {
    world_.people[indexOf(person)].schedule_hop = ScheduleHop{};
    trips_ended_.push_back(person);
  }
  void kill(PersonId person) { world_.people[indexOf(person)].is_dead = true; }

  // time is in days: 1.5 is noon on day 1.
  FollowSlotResult run(double time) {
    locations_ = own_locations_;
    if (line_allocator_)
      line_allocator_->allocateForSlot(/*time_slot_index=*/0,
                                       /*day_type_idx=*/0, TimeSlot{}, time,
                                       /*delta_hours=*/1.0, locations_);
    const std::vector<PersonId> trips_ended = std::move(trips_ended_);
    trips_ended_.clear();
    return manager.placeFollowers(time, locations_, trips_ended);
  }

  // Where a person was in the last slot run.
  VenueId venueOf(PersonId person) const {
    return locations_[indexOf(person)].venue_id;
  }

 private:
  static FollowRulesConfig resolved(WorldState& world,
                                    std::vector<FollowConfig> rules) {
    FollowRulesConfig follows;
    follows.rules = std::move(rules);
    for (FollowConfig& rule : follows.rules) {
      resolveCriteria(world, rule);
      rule.log = true;
    }
    return follows;
  }
  size_t indexOf(PersonId person) const {
    return world_.person_index.at(person);
  }

  WorldState& world_;
  const FollowRulesConfig follows_;
  RuntimeGroupAllocator* const line_allocator_;
  const std::unique_ptr<FollowExchange> exchange_;
  std::vector<PersonLocation> own_locations_;  // in world.people order
  std::vector<PersonLocation> locations_;
  std::vector<PersonId> trips_ended_;  // in the next slot run

 public:
  // For snapshot and restore. Declared last: it refers to the members above.
  FollowManager manager;
};

// The bonds a slot made, follower -> host, whatever order they came in. Only
// for slots where no two rules bind the same follower.
inline std::map<PersonId, PersonId> newBonds(const FollowSlotResult& result) {
  std::map<PersonId, PersonId> bonds;
  for (const NewFollow& bond : result.new_follows)
    bonds[bond.follower] = bond.host;
  return bonds;
}

// Where each moved follower's chain ended, follower -> Chain Root.
inline std::map<PersonId, PersonId> placedRoots(
    const FollowSlotResult& result) {
  std::map<PersonId, PersonId> roots;
  for (const FollowerPlacement& placement : result.placements)
    roots[placement.follower] = placement.root;
  return roots;
}

// What a checkpoint would save, with each list sorted: the manager keeps them
// in hash map order.
inline std::vector<FollowRuleSnapshot> sortedSnapshot(
    const FollowSlots& slots) {
  std::vector<FollowRuleSnapshot> saved = slots.manager.snapshot();
  for (FollowRuleSnapshot& rule : saved) {
    std::sort(rule.bonds.begin(), rule.bonds.end());
    std::sort(rule.tried_hosts.begin(), rule.tried_hosts.end());
  }
  return saved;
}

}  // namespace june::follow_fixtures
