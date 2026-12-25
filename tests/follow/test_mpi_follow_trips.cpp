// Trips whose host and followers live on different ranks.
//
// Host 0 is a network partner of children 1 to 3 and of adult 4. Person i lives
// on rank i % size, so at 2 and at 4 ranks some or all children are away from
// the host.

#define DOCTEST_CONFIG_IMPLEMENT
#include "doctest.h"

#ifdef USE_MPI
#include <mpi.h>

#include <algorithm>
#include <map>
#include <vector>

#include "follow/follow_fixtures.h"
#include "test_utils.h"

using namespace june;
using namespace june::follow_fixtures;

int main(int argc, char** argv) {
  MPI_Init(&argc, &argv);
  doctest::Context context;
  context.applyCommandLine(argc, argv);
  const int result = context.run();
  MPI_Finalize();
  return result;
}

namespace {

using Bonds = std::map<PersonId, PersonId>;

constexpr PersonId kHost = 0;
constexpr VenueId kHome = 0;
constexpr VenueId kAway = 1;
constexpr VenueId kNoVenue = -1;

int worldRank() {
  int rank = 0;
  MPI_Comm_rank(MPI_COMM_WORLD, &rank);
  return rank;
}
int worldSize() {
  int size = 1;
  MPI_Comm_size(MPI_COMM_WORLD, &size);
  return size;
}
bool isMine(PersonId person) { return person % worldSize() == worldRank(); }

// This rank's share of the world: every venue, but only its own people.
WorldState buildShare() {
  WorldState world = buildHouseholds({{40.f, 5.f, 6.f, 7.f}, {30.f}});
  TestWorldFactory::addNetwork(world, "friends",
                               {{0, 1}, {0, 2}, {0, 3}, {0, 4}});
  world.people.erase(
      std::remove_if(world.people.begin(), world.people.end(),
                     [](const Person& person) { return !isMine(person.id); }),
      world.people.end());
  world.buildIndices();
  return world;
}

FollowConfig hopRule(WorldState& world,
                     FollowConfig::Establishment establishment) {
  FollowConfig rule = networkRule(world, 18);
  rule.establishment = establishment;
  rule.span = FollowConfig::Span::Hop;
  return rule;
}

// The part of a whole-world answer that this rank should see.
Bonds mine(const Bonds& whole) {
  Bonds share;
  for (const auto& [follower, host] : whole)
    if (isMine(follower)) share[follower] = host;
  return share;
}

void checkChildrenAt(const FollowSlots& slots, VenueId venue) {
  for (const PersonId child : {1, 2, 3}) {
    if (!isMine(child)) continue;
    CAPTURE(child);
    CHECK(slots.venueOf(child) == venue);
  }
}

void checkNothingSaved(const FollowSlots& slots) {
  for (const FollowRuleSnapshot& rule : slots.manager.snapshot()) {
    CHECK(rule.bonds.empty());
    CHECK(rule.tried_hosts.empty());
  }
}

const Bonds kAllChildren{{1, kHost}, {2, kHost}, {3, kHost}};

}  // namespace

// Every rank must run the same slots whatever its checks say, so these use
// CHECK and never REQUIRE.

TEST_CASE("followers on other ranks stay through a trip's last slot") {
  WorldState world = buildShare();
  FollowSlots slots(world,
                    {hopRule(world, FollowConfig::Establishment::Stochastic)},
                    nullptr, nullptr, /*split_across_ranks=*/true);
  if (isMine(kHost)) slots.setOwnPlace(kHost, kAway);

  // The second trip starts the slot after the first ends.
  for (const double start : {1.0, 1.5}) {
    CAPTURE(start);
    if (isMine(kHost)) slots.startTrip(kHost);
    CHECK(newBonds(slots.run(start)) == mine(kAllChildren));
    checkChildrenAt(slots, kAway);

    if (isMine(kHost)) slots.finishTrip(kHost);
    const FollowSlotResult last = slots.run(start + 0.25);
    CHECK(last.new_follows.empty());
    CHECK(placedRoots(last) == mine(kAllChildren));
    checkChildrenAt(slots, kAway);
    checkNothingSaved(slots);
  }

  CHECK(slots.run(2.0).placements.empty());
  checkChildrenAt(slots, kHome);
}

TEST_CASE("a last slot with no venue still releases followers on other ranks") {
  WorldState world = buildShare();
  FollowSlots slots(world,
                    {hopRule(world, FollowConfig::Establishment::Stochastic)},
                    nullptr, nullptr, /*split_across_ranks=*/true);
  if (isMine(kHost)) {
    slots.setOwnPlace(kHost, kAway);
    slots.startTrip(kHost);
  }
  CHECK(newBonds(slots.run(1.0)) == mine(kAllChildren));

  if (isMine(kHost)) {
    slots.setOwnPlace(kHost, kNoVenue);
    slots.finishTrip(kHost);
  }
  CHECK(slots.run(1.25).placements.empty());
  checkChildrenAt(slots, kHome);
  checkNothingSaved(slots);
}

TEST_CASE("a visit starting as a trip ends gathers again on other ranks") {
  WorldState world = buildShare();
  FollowSlots slots(world,
                    {hopRule(world, FollowConfig::Establishment::Stochastic)},
                    nullptr, nullptr, /*split_across_ranks=*/true);
  if (isMine(kHost)) {
    slots.setOwnPlace(kHost, kAway);
    slots.startTrip(kHost);
  }
  slots.run(1.0);

  // The host still has a hop, so only the ended trip can release anyone.
  if (isMine(kHost)) {
    slots.setOwnPlace(kHost, kNoVenue);
    slots.finishTrip(kHost);
    slots.startTrip(kHost);
  }
  slots.run(1.25);
  checkNothingSaved(slots);

  if (isMine(kHost)) slots.setOwnPlace(kHost, kAway);
  CHECK(newBonds(slots.run(1.5)) == mine(kAllChildren));
  checkChildrenAt(slots, kAway);
}

TEST_CASE("someone in their own last slot is not gathered from another rank") {
  WorldState world = buildShare();
  FollowSlots slots(world,
                    {hopRule(world, FollowConfig::Establishment::Stochastic)},
                    nullptr, nullptr, /*split_across_ranks=*/true);
  if (isMine(1)) slots.finishTrip(1);
  if (isMine(kHost)) slots.startTrip(kHost);
  CHECK(newBonds(slots.run(1.0)) == mine({{2, kHost}, {3, kHost}}));
  CHECK(slots.run(1.25).new_follows.empty());
}

TEST_CASE("a criteria follower on another rank stays through the last slot") {
  WorldState world = buildShare();
  FollowSlots slots(world,
                    {hopRule(world, FollowConfig::Establishment::Criteria)},
                    nullptr, nullptr, /*split_across_ranks=*/true);
  if (isMine(kHost)) {
    slots.setOwnPlace(kHost, kAway);
    slots.startTrip(kHost);
  }
  CHECK(placedRoots(slots.run(1.0)) == mine(kAllChildren));

  if (isMine(kHost)) slots.finishTrip(kHost);
  CHECK(placedRoots(slots.run(1.25)) == mine(kAllChildren));
  checkChildrenAt(slots, kAway);

  CHECK(slots.run(1.5).placements.empty());
  checkChildrenAt(slots, kHome);
}

TEST_CASE("an off-trip hop host is not followed from another rank") {
  // Host 0 follows adult 4 and child 1 follows 0, always: a chain. Children 2
  // and 3 follow 0 only on a trip.
  WorldState world = buildShare();
  FollowConfig youngest = networkRule(world, 6);
  youngest.name = "youngest";
  FollowConfig older = hopRule(world, FollowConfig::Establishment::Criteria);
  older.name = "older";
  FollowConfig adults = networkRule(world, 200);
  adults.name = "adults";
  adults.follower = {ageCrit(">=", 35)};
  adults.host.push_back(ageCrit("<", 35));
  FollowSlots slots(world, {youngest, older, adults}, nullptr, nullptr,
                    /*split_across_ranks=*/true);
  const Bonds off_trip{{kHost, 4}, {1, 4}};

  CHECK(placedRoots(slots.run(1.0)) == mine(off_trip));

  if (isMine(kHost)) slots.startTrip(kHost);
  CHECK(placedRoots(slots.run(1.25)) ==
        mine({{kHost, 4}, {1, 4}, {2, 4}, {3, 4}}));
  checkChildrenAt(slots, kAway);

  if (isMine(kHost)) slots.finishTrip(kHost);
  slots.run(1.5);
  CHECK(placedRoots(slots.run(1.75)) == mine(off_trip));
}

#else
int main() { return 0; }
#endif
