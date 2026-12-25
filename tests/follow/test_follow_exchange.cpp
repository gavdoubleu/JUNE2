// The follow exchange when one rank holds the whole world.
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <vector>

#include "doctest.h"
#include "simulation/follow_rules/follow_exchange.h"

using namespace june;

TEST_CASE("follow exchange on one rank: every rank's records are its own") {
  const std::unique_ptr<FollowExchange> exchange = makeFollowExchange(nullptr);

  std::vector<uint8_t> flags = {0, 1, 2, 3};
  exchange->mergePersonFlags(flags);
  CHECK(flags == std::vector<uint8_t>{0, 1, 2, 3});

  const std::vector<VenueId> venues = {4, 2};
  CHECK(exchange->poolVenueRequests(venues) == venues);
  const std::vector<PoolVenueHosts> hosts = {{4, 1, 3}, {2, 5, -1}};
  CHECK(exchange->poolVenueHosts(hosts) == hosts);
  const std::vector<GatherRequest> requests = {{1, {4, 2}}, {3, {2}}};
  CHECK(exchange->gatherRequests(requests) == requests);
  const std::vector<FollowPick> picks = {{6, 1}, {7, 3}};
  CHECK(exchange->poolCandidates(picks) == picks);
  CHECK(exchange->cappedPicks(picks) == picks);
  const std::vector<FollowEdge> bonds = {{0, 6, 1}, {2, 1, 3}};
  CHECK(exchange->chainBonds(bonds) == bonds);
  CHECK(exchange->anyRank(true));
  CHECK_FALSE(exchange->anyRank(false));
}

TEST_CASE("follow exchange on one rank: nobody is on another rank") {
  const std::unique_ptr<FollowExchange> exchange = makeFollowExchange(nullptr);

  CHECK(exchange->invites({}).empty());
  CHECK(exchange->remoteCriteriaHosts({}).empty());
  CHECK(exchange->activeHostLocations({{1, 4, 0, 2, 3, false}}).empty());

  CHECK_THROWS_WITH_AS(exchange->invites({{6, 1}}), doctest::Contains("6"),
                       std::runtime_error);
  CHECK_THROWS_WITH_AS(exchange->remoteCriteriaHosts({{6, 1}}),
                       doctest::Contains("1"), std::runtime_error);
}
