#pragma once

#include <cstdint>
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

// Where a host is this slot. Their venue is -1 if they are nowhere.
struct HostLocation {
  PersonId host = -1;
  VenueId venue = -1;
  SubsetIndex subset = -1;
  int16_t activity = -1;
  uint8_t venue_type = kUnknownVenueTypeId;
  bool ended_trip = false;  // the slot is the last of the host's trip
  bool operator==(const HostLocation&) const = default;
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
  // here out.
  virtual std::vector<FollowPick> invites(
      const std::vector<FollowPick>& to_other_ranks) = 0;

  // The bonds on this rank that may be part of a chain in; every rank's out.
  virtual std::vector<FollowEdge> chainBonds(
      const std::vector<FollowEdge>& local) = 0;

  // Is it true on any rank?
  virtual bool anyRank(bool here) = 0;

  // Temporary: hosts on request (phase 6 of the follow module) replaces both
  // calls below.

  // Picks of hosts on other ranks in; the picked hosts who live here out.
  virtual std::vector<PersonId> remoteCriteriaHosts(
      const std::vector<FollowPick>& of_other_ranks) = 0;

  // Where this rank's hosts are in; where the other ranks' hosts are out.
  virtual std::vector<HostLocation> activeHostLocations(
      const std::vector<HostLocation>& local) = 0;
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
  std::vector<FollowEdge> chainBonds(
      const std::vector<FollowEdge>& local) override;
  bool anyRank(bool here) override { return here; }
  std::vector<PersonId> remoteCriteriaHosts(
      const std::vector<FollowPick>& of_other_ranks) override;
  std::vector<HostLocation> activeHostLocations(
      const std::vector<HostLocation>& local) override;
};

// Serial when one rank holds the world, else the MPI exchange over the domain
// manager, which must outlive the result.
std::unique_ptr<FollowExchange> makeFollowExchange(DomainManager* domain_mgr);

}  // namespace june
