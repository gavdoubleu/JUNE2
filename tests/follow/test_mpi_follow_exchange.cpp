// Every call of the follow exchange, across ranks: records arrive whole, on the
// ranks that should have them, and a rank with nothing to send still joins in.
//
// Run with 2 or 4 ranks.

#define DOCTEST_CONFIG_IMPLEMENT
#include "doctest.h"

#ifdef USE_MPI
#include <mpi.h>

#include <cstdint>
#include <memory>
#include <vector>

#include "follow/split_ranks.h"
#include "simulation/follow_rules/follow_exchange.h"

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

// Rank r sends r records, so rank 0 sends none. Large enough to need more than
// two bytes.
template <typename Make>
auto recordsOf(int rank, Make make) {
  std::vector<decltype(make(0))> records;
  for (int i = 0; i < rank; ++i) records.push_back(make(100000 * rank + i));
  return records;
}

// What every rank sends, in rank order.
template <typename Make>
auto everyRanks(Make make) {
  std::vector<decltype(make(0))> all;
  for (int rank = 0; rank < worldSize(); ++rank)
    for (const auto& record : recordsOf(rank, make)) all.push_back(record);
  return all;
}

// The call gives every rank all the records, and none when nobody sends.
template <typename Call, typename Make>
void checkReachesEveryRank(Call call, Make make) {
  CHECK(call(recordsOf(worldRank(), make)) == everyRanks(make));
  CHECK(call(decltype(everyRanks(make)){}).empty());
}

FollowPick makePick(int key) { return {key, key + 7}; }

constexpr PersonId kPeople = 16;

// Every rank picks, for each person elsewhere, the given partner of theirs.
template <typename Make>
std::vector<FollowPick> picksOfOthers(int sender, Make make) {
  std::vector<FollowPick> picks;
  for (PersonId person = 0; person < kPeople; ++person)
    if (rankOf(person) != sender) picks.push_back(make(sender, person));
  return picks;
}

}  // namespace

// Every rank must make the same calls whatever its checks say, so these use
// CHECK and never REQUIRE.

TEST_CASE("follow exchange: records shared with every rank arrive whole") {
  SplitRanks ranks(kPeople);
  const std::unique_ptr<FollowExchange> exchange = ranks.exchange();

  checkReachesEveryRank(
      [&](const auto& local) { return exchange->poolVenueRequests(local); },
      [](int key) { return VenueId{key}; });
  checkReachesEveryRank(
      [&](const auto& local) { return exchange->poolVenueHosts(local); },
      [](int key) {
        return PoolVenueHosts{key, key + 1, key % 2 == 0 ? -1 : key + 2};
      });
  // Pools of 0 to 2 venues
  checkReachesEveryRank(
      [&](const auto& local) { return exchange->gatherRequests(local); },
      [](int key) {
        return GatherRequest{
            key, std::vector<VenueId>(static_cast<size_t>(key % 3), key + 1)};
      });
  checkReachesEveryRank(
      [&](const auto& local) { return exchange->poolCandidates(local); },
      makePick);
  checkReachesEveryRank(
      [&](const auto& local) { return exchange->cappedPicks(local); },
      makePick);
  checkReachesEveryRank(
      [&](const auto& local) { return exchange->chainBonds(local); },
      [](int key) { return FollowEdge{key % 5, key + 1, key + 2}; });
}

TEST_CASE("follow exchange: person flags are merged over tables of any size") {
  SplitRanks ranks(kPeople);
  const std::unique_ptr<FollowExchange> exchange = ranks.exchange();

  // Rank r's table ends at person r. Each rank sets bit 1 for its last person
  // and bit 2 for person 0.
  std::vector<uint8_t> flags(static_cast<size_t>(worldRank() + 1), 0);
  flags.back() |= 1;
  flags.front() |= 2;
  exchange->mergePersonFlags(flags);
  std::vector<uint8_t> expected(static_cast<size_t>(worldSize()), 1);
  expected.front() = 3;
  CHECK(flags == expected);

  // One rank has a table and the others have none.
  std::vector<uint8_t> only_last;
  if (worldRank() == worldSize() - 1) only_last = {0, 2, 0};
  exchange->mergePersonFlags(only_last);
  CHECK(only_last == std::vector<uint8_t>{0, 2, 0});

  std::vector<uint8_t> none;
  exchange->mergePersonFlags(none);
  CHECK(none.empty());
}

TEST_CASE("follow exchange: a yes on one rank is a yes on all") {
  SplitRanks ranks(kPeople);
  const std::unique_ptr<FollowExchange> exchange = ranks.exchange();
  for (int yes_rank = 0; yes_rank < worldSize(); ++yes_rank)
    CHECK(exchange->anyRank(worldRank() == yes_rank));
  CHECK(exchange->anyRank(true));
  CHECK_FALSE(exchange->anyRank(false));
}

TEST_CASE("follow exchange: an invite reaches only its follower's rank") {
  SplitRanks ranks(kPeople);
  const std::unique_ptr<FollowExchange> exchange = ranks.exchange();
  const auto invite = [](int sender, PersonId follower) {
    return FollowPick{follower, 1000 * (sender + 1) + follower};
  };

  std::vector<FollowPick> expected;
  for (int sender = 0; sender < worldSize(); ++sender)
    for (const FollowPick& pick : picksOfOthers(sender, invite))
      if (isMine(pick.follower)) expected.push_back(pick);

  CHECK(exchange->invites(picksOfOthers(worldRank(), invite)) == expected);
  CHECK(exchange->invites({}).empty());
}

TEST_CASE("follow exchange: a picked host is named only on their own rank") {
  SplitRanks ranks(kPeople);
  const std::unique_ptr<FollowExchange> exchange = ranks.exchange();
  const auto pick_host = [](int sender, PersonId host) {
    return FollowPick{1000 * (sender + 1) + host, host};
  };

  std::vector<PersonId> expected;
  for (int sender = 0; sender < worldSize(); ++sender)
    for (const FollowPick& pick : picksOfOthers(sender, pick_host))
      if (isMine(pick.host)) expected.push_back(pick.host);

  CHECK(exchange->remoteCriteriaHosts(picksOfOthers(worldRank(), pick_host)) ==
        expected);
  CHECK(exchange->remoteCriteriaHosts({}).empty());
}

TEST_CASE("follow exchange: host locations reach every other rank") {
  SplitRanks ranks(kPeople);
  const std::unique_ptr<FollowExchange> exchange = ranks.exchange();
  // Some hosts have no venue, and some are on their trip's last slot.
  const auto location_of = [](PersonId host) {
    if (host % 5 == 0) return HostLocation{.host = host, .ended_trip = true};
    return HostLocation{host,
                        100000 + host,
                        host + 1,
                        static_cast<int16_t>(300 + host),
                        static_cast<uint8_t>(200 + host),
                        host % 3 == 0};
  };

  std::vector<HostLocation> local, expected;
  for (int rank = 0; rank < worldSize(); ++rank)
    for (PersonId host = 0; host < kPeople; ++host)
      if (rankOf(host) == rank)
        (rank == worldRank() ? local : expected).push_back(location_of(host));

  CHECK(exchange->activeHostLocations(local) == expected);
  CHECK(exchange->activeHostLocations({}).empty());
}

#else
int main() { return 0; }
#endif
