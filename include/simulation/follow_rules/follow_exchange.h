#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

#include "core/types.h"

namespace june {

class DomainManager;

// A follower and the host they would follow.
struct FollowPick {
  PersonId follower = -1;
  PersonId host = -1;
  bool operator==(const FollowPick&) const = default;
};

// The two lowest-id people at a pool venue who may host, or -1.
struct PoolVenueHosts {
  VenueId venue = -1;
  PersonId lowest = -1;
  PersonId second = -1;
  bool operator==(const PoolVenueHosts&) const = default;
};

// A host who is gathering followers, and the venues their pool draws on.
struct GatherRequest {
  PersonId host = -1;
  std::vector<VenueId> venues;
  bool operator==(const GatherRequest&) const = default;
};

// One live bond this slot: follower goes where host goes, under the rule at
// this position in the config.
struct FollowEdge {
  int rule = -1;
  PersonId follower = -1;
  PersonId host = -1;
  bool operator==(const FollowEdge&) const = default;
};

// What the rank holding a host says about them this slot. Their venue is -1 if
// they are nowhere.
struct HostAnswer {
  PersonId host = -1;
  bool alive = false;
  bool on_trip = false;
  bool ended_trip = false;  // the slot is the last of the host's trip
  VenueId venue = -1;
  SubsetIndex subset = -1;
  int16_t activity = -1;
  bool operator==(const HostAnswer&) const = default;
};

// Everything the follow rules do about other ranks. Every call is collective
// under MPI: every rank makes it, in the same order, even with nothing to send.
//
// "Every rank's" records come back in an order that depends on the rank count,
// so the caller must sort or group them. What another rank sent is not checked.
class FollowExchange {
 public:
  virtual ~FollowExchange() = default;

  // Merges a table of bit flags, indexed by PersonId, over all ranks. The table
  // grows to the largest any rank passed in.
  virtual void mergePersonFlags(std::vector<uint8_t>& flags) = 0;

  // The pool venues this rank does not hold in; every rank's out.
  virtual std::vector<VenueId> poolVenueRequests(
      const std::vector<VenueId>& wanted) = 0;

  // The answers for the venues this rank holds in; every rank's out.
  virtual std::vector<PoolVenueHosts> poolVenueHosts(
      const std::vector<PoolVenueHosts>& local) = 0;

  // The hosts on this rank who are gathering in; every rank's out.
  virtual std::vector<GatherRequest> gatherRequests(
      const std::vector<GatherRequest>& local) = 0;

  // Possible followers found at the venues this rank holds in; every rank's
  // out.
  virtual std::vector<FollowPick> poolCandidates(
      const std::vector<FollowPick>& local) = 0;

  // This rank's followers' picks, before a cap, in; every rank's out.
  virtual std::vector<FollowPick> cappedPicks(
      const std::vector<FollowPick>& local) = 0;

  // Invites to followers on other ranks in; the invites whose follower lives
  // here out. An invite to a person no rank holds throws.
  virtual std::vector<FollowPick> invites(
      const std::vector<FollowPick>& to_other_ranks) = 0;

  // Hosts on other ranks in; one answer for each out, grouped by the rank that
  // holds them. answer_for is called on that rank, once for each time a person
  // is asked about. Asking about a person no rank holds throws.
  virtual std::vector<HostAnswer> hosts(
      const std::vector<PersonId>& on_other_ranks,
      const std::function<HostAnswer(PersonId)>& answer_for) = 0;

  // The bonds on this rank that may be part of a chain in; every rank's out.
  virtual std::vector<FollowEdge> chainBonds(
      const std::vector<FollowEdge>& local) = 0;
};

// One rank holds everyone: every rank's records are this rank's, and nobody is
// on another rank. A pick that needs another rank throws.
class SerialFollowExchange : public FollowExchange {
 public:
  void mergePersonFlags(std::vector<uint8_t>&) override {}
  std::vector<VenueId> poolVenueRequests(
      const std::vector<VenueId>& wanted) override;
  std::vector<PoolVenueHosts> poolVenueHosts(
      const std::vector<PoolVenueHosts>& local) override;
  std::vector<GatherRequest> gatherRequests(
      const std::vector<GatherRequest>& local) override;
  std::vector<FollowPick> poolCandidates(
      const std::vector<FollowPick>& local) override;
  std::vector<FollowPick> cappedPicks(
      const std::vector<FollowPick>& local) override;
  std::vector<FollowPick> invites(
      const std::vector<FollowPick>& to_other_ranks) override;
  std::vector<HostAnswer> hosts(
      const std::vector<PersonId>& on_other_ranks,
      const std::function<HostAnswer(PersonId)>& answer_for) override;
  std::vector<FollowEdge> chainBonds(
      const std::vector<FollowEdge>& local) override;
};

// Serial when one rank holds the world, else the MPI exchange over the domain
// manager, which must outlive the result.
std::unique_ptr<FollowExchange> makeFollowExchange(DomainManager* domain_mgr);

}  // namespace june
