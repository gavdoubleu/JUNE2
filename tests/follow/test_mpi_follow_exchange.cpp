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
#include <stdexcept>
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

// Every rank holds a bad invite, so all of them throw and none is left waiting.
TEST_CASE("follow exchange: an invite to a person no rank holds throws") {
  SplitRanks ranks(kPeople);
  const std::unique_ptr<FollowExchange> exchange = ranks.exchange();
  const PersonId elsewhere = (worldRank() + 1) % worldSize();
  CHECK_THROWS_WITH_AS(exchange->invites({{elsewhere, 1}, {kPeople, 1}}),
                       doctest::Contains("person 16"), std::runtime_error);
}

TEST_CASE("follow exchange: hosts are answered by the rank that holds them") {
  SplitRanks ranks(kPeople);
  const std::unique_ptr<FollowExchange> exchange = ranks.exchange();
  // Each flag is set for a different set of hosts, and some have no venue.
  const auto answer_of = [](PersonId host) {
    HostAnswer answer{.host = host,
                      .alive = host % 2 == 0,
                      .on_trip = host % 3 == 0,
                      .ended_trip = host % 5 == 0};
    if (host % 7 != 0) {
      answer.venue = 100000 + host;
      answer.subset = 200000 + host;
      answer.activity = static_cast<int16_t>(300 + host);
    }
    return answer;
  };
  std::vector<PersonId> answered;
  const auto answer_for = [&](PersonId host) {
    answered.push_back(host);
    return answer_of(host);
  };

  // Highest id first, so the order asked in is not the order of the ids.
  const auto asked_by = [](int asker) {
    std::vector<PersonId> asked;
    for (PersonId host = kPeople - 1; host >= 0; --host)
      if (rankOf(host) != asker) asked.push_back(host);
    return asked;
  };
  // Only the ranks from first_asker on ask.
  const auto check_answers = [&](int first_asker) {
    std::vector<PersonId> asked, expected_answered;
    std::vector<HostAnswer> expected;
    if (worldRank() >= first_asker) asked = asked_by(worldRank());
    for (int holder = 0; holder < worldSize(); ++holder)
      for (PersonId host : asked)
        if (rankOf(host) == holder) expected.push_back(answer_of(host));
    for (int asker = first_asker; asker < worldSize(); ++asker)
      for (PersonId host : asked_by(asker))
        if (isMine(host)) expected_answered.push_back(host);

    answered.clear();
    CHECK(exchange->hosts(asked, answer_for) == expected);
    CHECK(answered == expected_answered);
  };
  check_answers(0);
  check_answers(1);            // rank 0 asks nothing but still answers
  check_answers(worldSize());  // nobody asks

  // Each rank asks about one person only, the same one twice.
  const PersonId next_door = (worldRank() + 1) % worldSize();
  CHECK(exchange->hosts({next_door, next_door}, answer_for) ==
        std::vector<HostAnswer>(2, answer_of(next_door)));
}

// As for invites, every rank asks badly so that all of them throw.
TEST_CASE("follow exchange: asking about a person no rank holds throws") {
  SplitRanks ranks(kPeople);
  const std::unique_ptr<FollowExchange> exchange = ranks.exchange();
  const PersonId elsewhere = (worldRank() + 1) % worldSize();
  bool answered = false;
  const auto answer_for = [&](PersonId host) {
    answered = true;
    return HostAnswer{.host = host};
  };
  CHECK_THROWS_WITH_AS(exchange->hosts({elsewhere, kPeople}, answer_for),
                       doctest::Contains("person 16"), std::runtime_error);
  CHECK_FALSE(answered);
}

#else
int main() { return 0; }
#endif
