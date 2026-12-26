// One world, run whole and split across ranks: the same people must follow the
// same hosts to the same places. Every rank runs the whole world by itself,
// without MPI, and checks its own people against it.
//
// Person i lives on rank i % size and venue v is held by rank v % size, so
// nearly every household and friendship is split. Run with 2 or 4 ranks.

#define DOCTEST_CONFIG_IMPLEMENT
#include "doctest.h"

#ifdef USE_MPI
#include <mpi.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "follow/follow_fixtures.h"
#include "follow/split_ranks.h"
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
using Friendships = std::set<std::pair<PersonId, PersonId>>;

// ---- The world ----

constexpr PersonId kPeople = 48;
constexpr VenueId kHouseholds = 12;
// Clubs: one for each value of id % 4, so at 2 and at 4 ranks everyone in a
// club lives on the same rank.
constexpr VenueId kClubs = 4;
constexpr VenueId kFirstClub = kHouseholds;
// Everyone also has a place to themselves, so where a follower ends up says
// whom they followed.
constexpr VenueId kFirstOwnPlace = kFirstClub + kClubs;
constexpr uint8_t kClubType = 1;

// Two in three are children. Adults and elders are spread over every rank.
float ageOf(PersonId person) {
  if (person % 3 != 0) return 5.f;
  return (person / 12) % 2 == 0 ? 30.f : 70.f;
}

// Everyone has friends on other ranks.
Friendships scatteredFriends() {
  Friendships friends;
  for (PersonId i = 0; i < kPeople; ++i)
    for (const PersonId other :
         {(i + 1) % kPeople, (i + 5) % kPeople, (i * 5 + 3) % kPeople})
      friends.insert(std::minmax(i, other));
  return friends;
}

WorldState buildWhole(const Friendships& friends) {
  std::vector<float> ages;
  for (PersonId i = 0; i < kPeople; ++i) ages.push_back(ageOf(i));

  // Most people are in two households.
  std::vector<std::vector<PersonId>> members(
      static_cast<size_t>(kFirstOwnPlace + kPeople));
  for (PersonId i = 0; i < kPeople; ++i) {
    for (const VenueId household :
         std::set<VenueId>{i / 4, (i * 7) % kHouseholds})
      members[static_cast<size_t>(household)].push_back(i);
    members[static_cast<size_t>(kFirstClub + i % kClubs)].push_back(i);
  }
  WorldState world = buildSharedVenues(ages, members);
  world.venue_type_names.push_back("club");
  for (VenueId club = kFirstClub; club < kFirstClub + kClubs; ++club)
    world.venues[static_cast<size_t>(club)].type_id = kClubType;

  TestWorldFactory::addNetwork(world, "friends",
                               {friends.begin(), friends.end()});
  world.buildIndices();
  return world;
}

// What this rank would load: its own people and venues, and the type of every
// venue. A venue still lists members who live on other ranks.
WorldState buildShare(const Friendships& friends) {
  WorldState world = buildWhole(friends);
  for (const Venue& venue : world.venues)
    world.setGlobalVenueType(venue.id, venue.type_id);
  std::erase_if(world.people,
                [](const Person& person) { return !isMine(person.id); });
  std::erase_if(world.venues, [](const Venue& venue) {
    return venue.id % worldSize() != worldRank();
  });
  world.buildIndices();
  return world;
}

// ---- Rules ----

constexpr AgeBand kChildren{0, 18};
constexpr AgeBand kAdults{18, 60};
constexpr AgeBand kElders{60, 200};

FollowConfig householdRule(const std::string& name, AgeBand followers,
                           AgeBand hosts) {
  return ageBandRule(name, followers, hosts);
}

FollowConfig friendsRule(const std::string& name, AgeBand followers,
                         AgeBand hosts) {
  FollowConfig rule = ageBandRule(name, followers, hosts);
  rule.pool = FollowPool{};
  rule.pool.network = "friends";
  rule.pool_venue_type_ids.clear();
  rule.network_idx = 0;  // the world's only network
  return rule;
}

FollowConfig clubRule(const std::string& name, AgeBand followers,
                      AgeBand hosts) {
  FollowConfig rule = ageBandRule(name, followers, hosts);
  rule.pool.venue_types = {"club"};
  rule.pool_venue_type_ids = {kClubType};
  return rule;
}

// ---- Requests for hosts ----

// Passes every call on, and keeps the ids of each request for hosts.
class RecordingExchange : public FollowExchange {
 public:
  using Requests = std::vector<std::vector<PersonId>>;

  // requests must outlive this.
  RecordingExchange(std::unique_ptr<FollowExchange> exchange,
                    Requests& requests)
      : exchange_(std::move(exchange)), requests_(requests) {}

  std::vector<HostAnswer> hosts(
      const std::vector<PersonId>& on_other_ranks,
      const std::function<HostAnswer(PersonId)>& answer_for) override {
    requests_.push_back(on_other_ranks);
    return exchange_->hosts(on_other_ranks, answer_for);
  }

  void mergePersonFlags(std::vector<uint8_t>& flags) override {
    exchange_->mergePersonFlags(flags);
  }
  std::vector<VenueId> poolVenueRequests(
      const std::vector<VenueId>& wanted) override {
    return exchange_->poolVenueRequests(wanted);
  }
  std::vector<PoolVenueHosts> poolVenueHosts(
      const std::vector<PoolVenueHosts>& local) override {
    return exchange_->poolVenueHosts(local);
  }
  std::vector<GatherRequest> gatherRequests(
      const std::vector<GatherRequest>& local) override {
    return exchange_->gatherRequests(local);
  }
  std::vector<FollowPick> poolCandidates(
      const std::vector<FollowPick>& local) override {
    return exchange_->poolCandidates(local);
  }
  std::vector<FollowPick> cappedPicks(
      const std::vector<FollowPick>& local) override {
    return exchange_->cappedPicks(local);
  }
  std::vector<FollowPick> invites(
      const std::vector<FollowPick>& to_other_ranks) override {
    return exchange_->invites(to_other_ranks);
  }
  std::vector<FollowEdge> chainBonds(
      const std::vector<FollowEdge>& local) override {
    return exchange_->chainBonds(local);
  }

 private:
  const std::unique_ptr<FollowExchange> exchange_;
  Requests& requests_;
};

// ---- The two runs ----

using LoggedBond = std::tuple<uint8_t, PersonId, PersonId>;

// The bonds a slot made whose follower passes `keep`, in a fixed order.
template <typename Keep>
std::vector<LoggedBond> loggedBonds(const FollowSlotResult& result, Keep keep) {
  std::vector<LoggedBond> bonds;
  for (const NewFollow& bond : result.new_follows)
    if (keep(bond.follower))
      bonds.emplace_back(bond.rule_id, bond.follower, bond.host);
  std::sort(bonds.begin(), bonds.end());
  return bonds;
}

Bonds mine(const Bonds& whole) {
  Bonds share;
  for (const auto& [follower, host] : whole)
    if (isMine(follower)) share[follower] = host;
  return share;
}

// The same rules and events on the whole world and on this rank's share.
class WholeAndSplit {
 public:
  explicit WholeAndSplit(const std::vector<FollowConfig>& rules,
                         const Friendships& friends = scatteredFriends())
      : whole_world_(buildWhole(friends)),
        split_world_(buildShare(friends)),
        whole_(whole_world_, rules),
        split_(split_world_, rules, nullptr, nullptr,
               std::make_unique<RecordingExchange>(ranks_.exchange(),
                                                   host_requests_)) {
    for (PersonId i = 0; i < kPeople; ++i)
      each(i, [&](FollowSlots& slots) {
        slots.setOwnPlace(i, kFirstOwnPlace + i);
      });
  }

  void startTrip(PersonId person) {
    each(person, [&](FollowSlots& slots) { slots.startTrip(person); });
  }
  void finishTrip(PersonId person) {
    each(person, [&](FollowSlots& slots) { slots.finishTrip(person); });
  }
  void kill(PersonId person) {
    each(person, [&](FollowSlots& slots) { slots.kill(person); });
  }

  // Runs one slot both ways, checks that they agree about this rank's people,
  // and returns what the whole world did. Collective.
  FollowSlotResult run(double time) {
    CAPTURE(time);
    const FollowSlotResult whole = whole_.run(time);
    host_requests_.clear();
    const FollowSlotResult split = split_.run(time);
    checkHostRequests();

    CHECK(loggedBonds(split, [](PersonId) { return true; }) ==
          loggedBonds(whole, isMine));
    CHECK(placedRoots(split) == mine(placedRoots(whole)));
    CHECK(split.loops_refused == whole.loops_refused);
    for (PersonId i = 0; i < kPeople; ++i) {
      if (!isMine(i)) continue;
      CAPTURE(i);
      CHECK(split_.venueOf(i) == whole_.venueOf(i));
    }
    checkSnapshots();
    return whole;
  }

  // After a slot, for the whole world; run() has compared the split one to it.
  void checkNothingSaved() const {
    for (const FollowRuleSnapshot& rule : whole_.manager.snapshot()) {
      CHECK(rule.bonds.empty());
      CHECK(rule.tried_hosts.empty());
    }
  }

 private:
  template <typename Action>
  void each(PersonId person, Action action) {
    action(whole_);
    if (isMine(person)) action(split_);
  }

  // Hosts are asked for twice a slot, however many rules there are, and nobody
  // is asked about twice.
  void checkHostRequests() const {
    CHECK(host_requests_.size() == 2);
    std::set<PersonId> asked;
    for (const std::vector<PersonId>& request : host_requests_)
      for (const PersonId host : request) {
        CAPTURE(host);
        CHECK_FALSE(isMine(host));
        CHECK(asked.insert(host).second);
      }
  }

  // Bonds are saved on the follower's rank, Tried Hosts on their own.
  void checkSnapshots() const {
    const std::vector<FollowRuleSnapshot> whole = sortedSnapshot(whole_);
    const std::vector<FollowRuleSnapshot> split = sortedSnapshot(split_);
    CHECK(split.size() == whole.size());
    for (size_t i = 0; i < std::min(whole.size(), split.size()); ++i) {
      FollowRuleSnapshot expected = whole[i];
      std::erase_if(expected.bonds,
                    [](const auto& bond) { return !isMine(bond.first); });
      std::erase_if(expected.tried_hosts,
                    [](PersonId host) { return !isMine(host); });
      CAPTURE(expected.rule_name);
      CHECK(split[i].rule_name == expected.rule_name);
      CHECK(split[i].bonds == expected.bonds);
      CHECK(split[i].tried_hosts == expected.tried_hosts);
    }
  }

  WorldState whole_world_;
  WorldState split_world_;
  SplitRanks ranks_{kPeople};
  RecordingExchange::Requests host_requests_;  // of the last split slot
  FollowSlots whole_, split_;
};

// ---- What a run covered ----

bool bindsAcrossRanks(const FollowSlotResult& whole) {
  return std::any_of(whole.new_follows.begin(), whole.new_follows.end(),
                     [](const NewFollow& bond) {
                       return rankOf(bond.follower) != rankOf(bond.host);
                     });
}

// The most ranks that one follower, their host and that host's host live on.
size_t mostRanksInAChain(const Bonds& bonds) {
  size_t most = 0;
  for (const auto& [follower, middle] : bonds) {
    const auto next = bonds.find(middle);
    if (next == bonds.end()) continue;
    most = std::max(most, std::set<int>{rankOf(follower), rankOf(middle),
                                        rankOf(next->second)}
                              .size());
  }
  return most;
}

}  // namespace

// Every rank must run the same slots whatever its checks say, so these use
// CHECK and never REQUIRE.

TEST_CASE("standing rules place a split world as a whole one") {
  for (const bool network : {false, true})
    for (const auto establishment : {FollowConfig::Establishment::Criteria,
                                     FollowConfig::Establishment::Stochastic}) {
      const bool stochastic =
          establishment == FollowConfig::Establishment::Stochastic;
      CAPTURE(network);
      CAPTURE(stochastic);
      FollowConfig rule = network ? friendsRule("rule", kChildren, kAdults)
                                  : householdRule("rule", kChildren, kAdults);
      rule.establishment = establishment;
      if (stochastic) rule.probability = 0.7;

      size_t bonds_uncapped = 0;
      for (const bool capped : {false, true}) {
        CAPTURE(capped);
        if (capped) rule.max_followers = 2;
        WholeAndSplit runs({rule});
        const FollowSlotResult first = runs.run(0.25);
        CHECK(bindsAcrossRanks(first));
        if (capped)
          CHECK(first.new_follows.size() < bonds_uncapped);
        else
          bonds_uncapped = first.new_follows.size();

        runs.run(0.5);
        runs.kill(first.new_follows.empty() ? 0 : first.new_follows[0].host);
        runs.run(0.75);
        runs.run(1.25);
      }
    }
}

TEST_CASE("every choice of pool venue is the same in a split world") {
  for (const auto choice :
       {FollowPool::VenueChoice::LowestId, FollowPool::VenueChoice::Random})
    for (const auto establishment : {FollowConfig::Establishment::Criteria,
                                     FollowConfig::Establishment::Stochastic}) {
      CAPTURE(static_cast<int>(choice));
      CAPTURE(static_cast<int>(establishment));
      FollowConfig rule = householdRule("rule", kChildren, kAdults);
      rule.pool.venue_choice = choice;
      rule.establishment = establishment;
      WholeAndSplit runs({rule});
      CHECK(bindsAcrossRanks(runs.run(0.25)));
      runs.run(1.25);
    }
}

TEST_CASE("trips gather and release the same followers in a split world") {
  // The first rule to bind a child keeps them, so the second rule must hear of
  // bonds made on other ranks.
  FollowConfig friends = friendsRule("friends", kChildren, kAdults);
  FollowConfig household = householdRule("household", kChildren, kAdults);
  for (FollowConfig* rule : {&friends, &household}) {
    rule->establishment = FollowConfig::Establishment::Stochastic;
    rule->span = FollowConfig::Span::Hop;
    rule->max_followers = 3;
  }
  WholeAndSplit runs({friends, household});
  CHECK(runs.run(0.25).placements.empty());

  // Adults 0, 3, 6 and 9 live on different ranks at 4.
  for (const PersonId host : {0, 3, 6}) runs.startTrip(host);
  const FollowSlotResult gathered = runs.run(0.5);
  CHECK(bindsAcrossRanks(gathered));
  std::set<uint8_t> binding_rules;
  for (const NewFollow& bond : gathered.new_follows)
    binding_rules.insert(bond.rule_id);
  CHECK(binding_rules.size() == 2);

  // One trip ends, one host dies and another trip starts, in one slot.
  runs.finishTrip(0);
  runs.kill(3);
  runs.startTrip(9);
  runs.run(0.75);
  runs.startTrip(0);
  CHECK(!runs.run(1.25).new_follows.empty());
  for (const PersonId host : {0, 6, 9}) runs.finishTrip(host);
  runs.run(1.5);
  CHECK(runs.run(1.75).placements.empty());
}

TEST_CASE("loops are refused alike in a split world") {
  // Everyone follows their lowest-id friend, so pairs pick each other.
  WholeAndSplit runs({friendsRule("everyone", {0, 200}, {0, 200})});
  const FollowSlotResult whole = runs.run(0.25);
  CHECK(whole.loops_refused > 0);
  CHECK(bindsAcrossRanks(whole));
  runs.run(0.5);
  runs.run(1.25);
}

TEST_CASE("a chain can cross three ranks") {
  WholeAndSplit runs({friendsRule("children", kChildren, kAdults),
                      friendsRule("adults", kAdults, kElders)});
  const FollowSlotResult whole = runs.run(0.25);
  CHECK(mostRanksInAChain(newBonds(whole)) ==
        static_cast<size_t>(std::min(worldSize(), 3)));
  runs.run(0.5);
}

TEST_CASE("five rules agree in a split world") {
  // run() checks that they need no more requests for hosts than one rule does.
  FollowConfig trips = householdRule("trips", kChildren, kAdults);
  trips.establishment = FollowConfig::Establishment::Stochastic;
  trips.span = FollowConfig::Span::Hop;
  trips.max_followers = 2;
  FollowConfig friends = friendsRule("friends", kChildren, kAdults);
  friends.span = FollowConfig::Span::Hop;
  WholeAndSplit runs({trips, friends,
                      householdRule("grandchildren", kChildren, kElders),
                      friendsRule("adults", kAdults, kElders),
                      clubRule("elders", kElders, kElders)});
  runs.startTrip(3);
  const FollowSlotResult first = runs.run(0.25);
  std::set<uint8_t> binding_rules;
  for (const NewFollow& bond : first.new_follows)
    binding_rules.insert(bond.rule_id);
  CHECK(binding_rules.size() == 5);
  runs.startTrip(6);
  runs.run(0.5);
  runs.finishTrip(3);
  runs.run(0.75);
  runs.run(1.25);
}

TEST_CASE("a chain's root can be one that only its host's rank knows of") {
  // Adults and the elders they follow share a club, and so a rank: only the
  // chain takes a child on another rank to an elder.
  WholeAndSplit runs({friendsRule("children", kChildren, kAdults),
                      clubRule("adults", kAdults, kElders)});
  const FollowSlotResult whole = runs.run(0.25);
  const Bonds bonds = newBonds(whole);
  bool root_elsewhere = false;
  for (const auto& [follower, host] : bonds) {
    if (ageOf(follower) >= kAdults.from)
      CHECK(rankOf(follower) == rankOf(host));
    else if (bonds.count(host))
      root_elsewhere |= rankOf(follower) != rankOf(host);
  }
  CHECK(root_elsewhere);
  runs.run(0.5);
}

TEST_CASE("a later rule's host cannot take a follower invited across ranks") {
  // Adult 6 invites children 1, 13 and 17, who live on another rank. Elder 12
  // is on neither their rank nor, at 4 ranks, the adult's, and has room for one
  // follower: it must go to child 5, the only one still free.
  FollowConfig adults = friendsRule("adults", kChildren, kAdults);
  FollowConfig elders = friendsRule("elders", kChildren, kElders);
  for (FollowConfig* rule : {&adults, &elders})
    rule->establishment = FollowConfig::Establishment::Stochastic;
  elders.max_followers = 1;
  WholeAndSplit runs(
      {adults, elders},
      {{1, 6}, {6, 13}, {6, 17}, {1, 12}, {5, 12}, {12, 13}, {12, 17}});
  const Bonds expected{{1, 6}, {5, 12}, {13, 6}, {17, 6}};
  const FollowSlotResult first = runs.run(0.25);
  CHECK(newBonds(first) == expected);
  CHECK(placedRoots(first) == expected);
  const FollowSlotResult second = runs.run(0.5);
  CHECK(second.new_follows.empty());
  CHECK(placedRoots(second) == expected);
}

TEST_CASE("an off-trip criteria host joins no chain or loop in a split world") {
  // Children follow adults on trips only. Adults always follow an elder or,
  // failing that, a child. Every child and their adult live on different ranks.
  FollowConfig children = friendsRule("children", kChildren, kAdults);
  children.span = FollowConfig::Span::Hop;
  WholeAndSplit runs({children, friendsRule("adults", kAdults, kElders),
                      friendsRule("minders", kAdults, kChildren)},
                     {{0, 5},    // chain: 5 follows 0, who follows 18
                      {0, 18},   //
                      {1, 6},    // chain: 1 follows 6, who follows 15
                      {6, 15},   //
                      {2, 3},    // loop: 2 and 3 follow each other
                      {2, 27},   // 27 follows 2, who follows 27 once 3 dies
                      {4, 9}});  // loop: 4 and 9 follow each other

  // The day's rebuild, with only 0 and 9 on a trip. Child 2's bond to 3 does
  // not count, so 3 is free to follow 2.
  runs.startTrip(0);
  runs.startTrip(9);
  const FollowSlotResult rebuilt = runs.run(0.25);
  CHECK(rebuilt.loops_refused == 1);
  CHECK(placedRoots(rebuilt) ==
        Bonds{{0, 18}, {5, 18}, {6, 15}, {3, 2}, {27, 2}, {4, 9}});

  // Same bonds, other trips: 0 is on their last slot, 3 and 6 on their first.
  runs.finishTrip(0);
  runs.startTrip(3);
  runs.startTrip(6);
  const FollowSlotResult later = runs.run(0.5);
  CHECK(later.loops_refused == 1);
  CHECK(placedRoots(later) ==
        Bonds{{0, 18}, {5, 18}, {6, 15}, {1, 15}, {2, 3}, {27, 3}, {4, 9}});

  const FollowSlotResult after_trip = runs.run(0.75);
  CHECK(after_trip.loops_refused == 0);
  CHECK(placedRoots(after_trip) ==
        Bonds{{0, 18}, {6, 15}, {1, 15}, {2, 3}, {27, 3}, {4, 9}});

  // The next rebuild gives 2 a new host, 27, who is not on a trip. 9 is on
  // their last slot.
  runs.kill(3);
  runs.finishTrip(9);
  const FollowSlotResult next_day = runs.run(1.25);
  CHECK(next_day.loops_refused == 1);
  CHECK(placedRoots(next_day) ==
        Bonds{{0, 18}, {6, 15}, {1, 15}, {27, 2}, {4, 9}});

  runs.startTrip(27);
  const FollowSlotResult last = runs.run(1.5);
  CHECK(last.loops_refused == 1);
  CHECK(placedRoots(last) == Bonds{{0, 18}, {6, 15}, {1, 15}, {2, 27}});
}

TEST_CASE("a host bound on a trip's last slot releases followers elsewhere") {
  // In the chain, adult 0 is followed but is not where the chain ends.
  for (const bool chained : {false, true}) {
    CAPTURE(chained);
    FollowConfig children = friendsRule("children", kChildren, kAdults);
    children.establishment = FollowConfig::Establishment::Stochastic;
    children.span = FollowConfig::Span::Hop;
    std::vector<FollowConfig> rules{children};
    if (chained) rules.push_back(friendsRule("adults", kAdults, kElders));
    WholeAndSplit runs(rules, {{0, 1}, {0, 2}, {0, 5}, {0, 18}});

    Bonds always;
    if (chained) always[0] = 18;
    Bonds on_trip = always;
    for (const PersonId child : {1, 2, 5}) on_trip[child] = chained ? 18 : 0;

    // The second trip gathers again only if the first was forgotten.
    for (const double time : {0.25, 0.75}) {
      CAPTURE(time);
      runs.finishTrip(0);
      const FollowSlotResult last_slot = runs.run(time);
      CHECK(bindsAcrossRanks(last_slot));
      CHECK(placedRoots(last_slot) == on_trip);
      runs.checkNothingSaved();
      CHECK(placedRoots(runs.run(time + 0.125)) == always);
    }
  }
}

#else
int main() { return 0; }
#endif
