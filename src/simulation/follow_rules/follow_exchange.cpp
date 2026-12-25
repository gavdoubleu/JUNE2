#include "simulation/follow_rules/follow_exchange.h"

#include <stdexcept>
#include <string>

#ifdef USE_MPI
#include "mpi_follow_exchange.h"
#include "parallel/domain_manager.h"
#endif

namespace june {

namespace {

[[noreturn]] void throwNotHere(PersonId person) {
  throw std::runtime_error("follow: person " + std::to_string(person) +
                           " is not in this world, and no other rank holds "
                           "part of it");
}

}  // namespace

std::vector<VenueId> SerialFollowExchange::poolVenueRequests(
    const std::vector<VenueId>& wanted) {
  return wanted;
}

std::vector<PoolVenueHosts> SerialFollowExchange::poolVenueHosts(
    const std::vector<PoolVenueHosts>& local) {
  return local;
}

std::vector<GatherRequest> SerialFollowExchange::gatherRequests(
    const std::vector<GatherRequest>& local) {
  return local;
}

std::vector<FollowPick> SerialFollowExchange::poolCandidates(
    const std::vector<FollowPick>& local) {
  return local;
}

std::vector<FollowPick> SerialFollowExchange::cappedPicks(
    const std::vector<FollowPick>& local) {
  return local;
}

std::vector<FollowPick> SerialFollowExchange::invites(
    const std::vector<FollowPick>& to_other_ranks) {
  if (!to_other_ranks.empty()) throwNotHere(to_other_ranks.front().follower);
  return {};
}

std::vector<FollowEdge> SerialFollowExchange::chainBonds(
    const std::vector<FollowEdge>& local) {
  return local;
}

std::vector<PersonId> SerialFollowExchange::remoteCriteriaHosts(
    const std::vector<FollowPick>& of_other_ranks) {
  if (!of_other_ranks.empty()) throwNotHere(of_other_ranks.front().host);
  return {};
}

std::vector<HostLocation> SerialFollowExchange::activeHostLocations(
    const std::vector<HostLocation>&) {
  return {};
}

std::unique_ptr<FollowExchange> makeFollowExchange(DomainManager* domain_mgr) {
#ifdef USE_MPI
  if (domain_mgr && domain_mgr->getNumRanks() > 1)
    return makeMpiFollowExchange(*domain_mgr);
#else
  (void)domain_mgr;
#endif
  return std::make_unique<SerialFollowExchange>();
}

}  // namespace june
