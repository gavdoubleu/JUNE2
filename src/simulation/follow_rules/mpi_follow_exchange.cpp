#ifdef USE_MPI

#include "mpi_follow_exchange.h"

#include <mpi.h>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "parallel/domain_manager.h"
#include "parallel/mpi_utils.h"

namespace june {

namespace {

// Every rank's records, in rank order. The fields given are the record's wire
// format, each sent as one 32-bit integer; test_mpi_follow_exchange checks that
// none is missing.
template <typename Record, typename... Field>
std::vector<Record> gatherRecords(const std::vector<Record>& local,
                                  Field Record::*... field) {
  static_assert(((sizeof(Field) <= sizeof(int32_t)) && ...));
  constexpr size_t kFields = sizeof...(Field);
  std::vector<int32_t> flat;
  flat.reserve(local.size() * kFields);
  for (const Record& record : local)
    (flat.push_back(static_cast<int32_t>(record.*field)), ...);

  const std::vector<int32_t> all = mpi_utils::allgathervInt32(flat);
  std::vector<Record> records(all.size() / kFields);
  size_t next = 0;
  for (Record& record : records)
    ((record.*field = static_cast<Field>(all[next++])), ...);
  return records;
}

std::vector<FollowPick> gatherPicks(const std::vector<FollowPick>& local) {
  return gatherRecords(local, &FollowPick::follower, &FollowPick::host);
}

class MpiFollowExchange : public FollowExchange {
 public:
  explicit MpiFollowExchange(const DomainManager& domain_mgr)
      : domain_mgr_(domain_mgr) {}

  void mergePersonFlags(std::vector<uint8_t>& flags) override {
    int size = static_cast<int>(flags.size());
    MPI_Allreduce(MPI_IN_PLACE, &size, 1, MPI_INT, MPI_MAX, MPI_COMM_WORLD);
    // Reserved first, since resize alone may double the memory.
    flags.reserve(static_cast<size_t>(size));
    flags.resize(static_cast<size_t>(size), 0);
    MPI_Allreduce(MPI_IN_PLACE, flags.data(), size, MPI_UINT8_T, MPI_BOR,
                  MPI_COMM_WORLD);
  }

  std::vector<VenueId> poolVenueRequests(
      const std::vector<VenueId>& wanted) override {
    return mpi_utils::allgathervInt32(wanted);
  }

  std::vector<PoolVenueHosts> poolVenueHosts(
      const std::vector<PoolVenueHosts>& local) override {
    return gatherRecords(local, &PoolVenueHosts::venue, &PoolVenueHosts::lowest,
                         &PoolVenueHosts::second);
  }

  // Each request is sent as host, venue count, venues.
  std::vector<GatherRequest> gatherRequests(
      const std::vector<GatherRequest>& local) override {
    std::vector<int32_t> flat;
    for (const GatherRequest& request : local) {
      flat.push_back(request.host);
      flat.push_back(static_cast<int32_t>(request.venues.size()));
      flat.insert(flat.end(), request.venues.begin(), request.venues.end());
    }
    const std::vector<int32_t> all = mpi_utils::allgathervInt32(flat);
    std::vector<GatherRequest> requests;
    for (auto next = all.begin(); next != all.end();) {
      GatherRequest& request = requests.emplace_back();
      request.host = *next++;
      const int32_t venue_count = *next++;
      request.venues.assign(next, next + venue_count);
      next += venue_count;
    }
    return requests;
  }

  std::vector<FollowPick> poolCandidates(
      const std::vector<FollowPick>& local) override {
    return gatherPicks(local);
  }

  std::vector<FollowPick> cappedPicks(
      const std::vector<FollowPick>& local) override {
    return gatherPicks(local);
  }

  std::vector<FollowPick> invites(
      const std::vector<FollowPick>& to_other_ranks) override {
    std::vector<FollowPick> picks = gatherPicks(to_other_ranks);
    std::erase_if(picks, [&](const FollowPick& pick) {
      return !livesHere(pick.follower);
    });
    return picks;
  }

  std::vector<FollowEdge> chainBonds(
      const std::vector<FollowEdge>& local) override {
    return gatherRecords(local, &FollowEdge::rule, &FollowEdge::follower,
                         &FollowEdge::host);
  }

  bool anyRank(bool here) override {
    int any = here ? 1 : 0;
    MPI_Allreduce(MPI_IN_PLACE, &any, 1, MPI_INT, MPI_MAX, MPI_COMM_WORLD);
    return any != 0;
  }

  std::vector<PersonId> remoteCriteriaHosts(
      const std::vector<FollowPick>& of_other_ranks) override {
    std::vector<PersonId> hosts;
    for (const FollowPick& pick : gatherPicks(of_other_ranks))
      if (livesHere(pick.host)) hosts.push_back(pick.host);
    return hosts;
  }

  std::vector<HostLocation> activeHostLocations(
      const std::vector<HostLocation>& local) override {
    std::vector<HostLocation> locations =
        gatherRecords(local, &HostLocation::host, &HostLocation::venue,
                      &HostLocation::subset, &HostLocation::activity,
                      &HostLocation::venue_type, &HostLocation::ended_trip);
    std::erase_if(locations, [&](const HostLocation& location) {
      return livesHere(location.host);
    });
    return locations;
  }

 private:
  bool livesHere(PersonId person) const {
    return domain_mgr_.getPersonRank(person) == domain_mgr_.getRank();
  }

  const DomainManager& domain_mgr_;
};

}  // namespace

std::unique_ptr<FollowExchange> makeMpiFollowExchange(
    const DomainManager& domain_mgr) {
  return std::make_unique<MpiFollowExchange>(domain_mgr);
}

}  // namespace june

#endif  // USE_MPI
