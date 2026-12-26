#ifdef USE_MPI

#include "mpi_follow_exchange.h"

#include <mpi.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "parallel/domain_manager.h"
#include "parallel/mpi_utils.h"
#include "parallel/routed_send.h"
#include "parallel/wire_record.h"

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

constexpr auto kPickWire =
    wire_record::makeWireRecord(&FollowPick::follower, &FollowPick::host);

// A question about a host, and the rank that wants the answer.
struct HostRequest {
  PersonId host = -1;
  int asking_rank = -1;
};

constexpr auto kHostRequestWire =
    wire_record::makeWireRecord(&HostRequest::host, &HostRequest::asking_rank);

// Every field of the answer; test_mpi_follow_exchange checks that none is
// missing.
constexpr auto kHostAnswerWire = wire_record::makeWireRecord(
    &HostAnswer::host, &HostAnswer::alive, &HostAnswer::on_trip,
    &HostAnswer::ended_trip, &HostAnswer::venue, &HostAnswer::subset,
    &HostAnswer::activity);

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
    return sendToRanks(
        to_other_ranks, kPickWire, "follow invite",
        [this](const FollowPick& pick) { return rankHolding(pick.follower); });
  }

  std::vector<HostAnswer> hosts(
      const std::vector<PersonId>& on_other_ranks,
      const std::function<HostAnswer(PersonId)>& answer_for) override {
    std::vector<HostRequest> asked;
    asked.reserve(on_other_ranks.size());
    for (PersonId host : on_other_ranks)
      asked.push_back({host, domain_mgr_.getRank()});
    const std::vector<HostRequest> to_answer =
        sendToRanks(asked, kHostRequestWire, "follow host request",
                    [this](const HostRequest& request) {
                      return rankHolding(request.host);
                    });

    std::vector<HostAnswer> answers;
    answers.reserve(to_answer.size());
    for (const HostRequest& request : to_answer)
      answers.push_back(answer_for(request.host));
    // Answers go back in the order of the requests, which is what names the
    // rank for each.
    size_t next = 0;
    return sendToRanks(
        answers, kHostAnswerWire, "follow host answer",
        [&](const HostAnswer&) { return to_answer[next++].asking_rank; });
  }

  std::vector<FollowEdge> chainBonds(
      const std::vector<FollowEdge>& local) override {
    return gatherRecords(local, &FollowEdge::rule, &FollowEdge::follower,
                         &FollowEdge::host);
  }

 private:
  // Sends each record to the rank route names; gives back those for this rank.
  template <typename Record, typename Wire, typename Route>
  std::vector<Record> sendToRanks(const std::vector<Record>& records,
                                  const Wire& wire, const char* kind,
                                  Route route) const {
    std::vector<Record> for_this_rank;
    mpi_utils::exchangeRoutedRecords(
        records, for_this_rank, domain_mgr_.getRank(),
        domain_mgr_.getNumRanks(), wire.size(), kind,
        [&](char* ptr, const Record& record) { return wire.pack(ptr, record); },
        [&](const char* ptr, Record& record) {
          return wire.unpack(ptr, record);
        },
        route);
    return for_this_rank;
  }

  // Throws if no rank holds the person. Only the ranks asking throw, so the
  // caller must let it end the run.
  int rankHolding(PersonId person) const {
    const int holder = domain_mgr_.getPersonRank(person);
    if (holder < 0 || holder >= domain_mgr_.getNumRanks())
      throw std::runtime_error("follow: no rank holds person " +
                               std::to_string(person));
    return holder;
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
