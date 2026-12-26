#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "core/follow_rules_config.h"
#include "core/types.h"
#include "epidemiology/contact_window.h"

namespace june {

class FollowExchange;
struct FollowEdge;
struct HostAnswer;
class PolicyManager;
class RuntimeGroupAllocator;
class WorldState;

namespace follow_detail {
class SlotHosts;
}  // namespace follow_detail

// A follower newly tied to a host. rule_id is the rule's index in the follows
// list, which is what /events/follows records against the follow_rules
// registry.
struct NewFollow {
  uint8_t rule_id = 0;
  PersonId follower = -1;
  PersonId host = -1;
};

// What one slot's follow step did on this rank.
struct FollowSlotResult {
  // In rule order, for rules that ask for a log only. A bond made this slot and
  // then refused for closing a loop is still listed.
  std::vector<NewFollow> new_follows;
  // Every follower moved to their host's venue, with the end of their chain
  std::vector<FollowerPlacement> placements;
  // Bonds refused for closing a loop. The same on every rank.
  size_t loops_refused = 0;
};

// One stochastic rule's state for people on this rank, as a checkpoint keeps
// it. Both lists are needed: with the bonds alone, a host still on a trip would
// gather again a follower who had been released during it.
struct FollowRuleSnapshot {
  std::string rule_name;
  std::vector<std::pair<PersonId, PersonId>> bonds;  // (follower, host)
  std::vector<PersonId> tried_hosts;
};

// Everything about follow rules: who is bound to whom, in which rule, how
// chains settle, and where followers go each slot.
class FollowManager {
 public:
  // The references and pointers must outlive this. policies and line_allocator
  // may be null: no policy then keeps a follower back, and nobody rides a line.
  // exchange reaches the ranks that hold the rest of the world.
  FollowManager(WorldState& world, const FollowRulesConfig& config,
                uint64_t seed, PolicyManager* policies,
                RuntimeGroupAllocator* line_allocator,
                FollowExchange& exchange);

  // Forms and drops this slot's bonds, then moves every follower to where the
  // end of their chain is, and onto their line if they are riding one. Call it
  // once everyone else's location for the slot is settled. Collective under
  // MPI: every rank calls it.
  // trips_ended lists this rank's people whose trip ended this slot: they spent
  // the slot on the trip, though their hop is already cleared.
  FollowSlotResult placeFollowers(double current_time,
                                  std::vector<PersonLocation>& locations,
                                  const std::vector<PersonId>& trips_ended);

  // One entry per stochastic rule. A criteria rule has nothing to save: it
  // works its bonds out again on the first slot after a restore.
  std::vector<FollowRuleSnapshot> snapshot() const;

  // Replaces all state with the snapshots, matched to rules by name. A rule
  // with no snapshot starts with no bonds. Returns the names of snapshots that
  // match no stochastic rule, whose bonds are dropped.
  std::vector<std::string> restore(
      const std::vector<FollowRuleSnapshot>& snapshots);

 private:
  // One rule's binding state. follower_host maps a follower to the host it
  // shadows; tried_hosts is the hosts here whom a stochastic rule has already
  // tried, whether or not anyone followed them, so they do not re-roll each
  // slot (a criteria rule keeps none). follow_day is the last day the criteria
  // bindings were rebuilt; it starts at -1 so a fresh or just-restored run
  // rebuilds on its first slot, and it is not saved in a checkpoint, which is
  // what makes a criteria binding derive itself after a resume.
  struct RuleState {
    std::unordered_map<PersonId, PersonId> follower_host;
    std::unordered_set<PersonId> tried_hosts;
    int follow_day = -1;
  };

  // Form one rule's bindings for this slot and append those with a Live Host to
  // live_bonds. committed_followers accumulates across rules in config order:
  // everyone an earlier rule has bound, so this rule yields to them (a follower
  // belongs to the first rule that binds it; a host may follow too).
  void processRule(int day, uint8_t rule_id,
                   const std::unordered_set<PersonId>& trips_ended,
                   follow_detail::SlotHosts& hosts,
                   std::unordered_set<PersonId>& committed_followers,
                   std::vector<FollowEdge>& live_bonds,
                   std::vector<NewFollow>& new_follows_out);

  // Drop the bonds and Tried Hosts of trips that ended this slot. Run once
  // followers are placed, so a trip's last slot is still spent together and the
  // host's next trip rolls afresh.
  void releaseEndedTrips(const std::unordered_set<PersonId>& trips_ended,
                         const std::vector<FollowEdge>& live_bonds,
                         const follow_detail::SlotHosts& hosts);

  // Move one follower to where root, the end of their chain, is, unless an
  // exception or policy keeps them back. cotravel collects (follower, root)
  // pairs whose root is on a line, for the allocator to seat once everyone is
  // placed.
  void placeFollower(const FollowConfig& fc, PersonId follower,
                     const HostAnswer& root, double current_time,
                     std::vector<PersonLocation>& locations,
                     std::vector<std::pair<PersonId, PersonId>>& cotravel,
                     std::vector<FollowerPlacement>& placements) const;

  WorldState& world_;
  const std::vector<FollowConfig>& rules_;
  const uint64_t seed_;
  PolicyManager* const policies_;
  RuntimeGroupAllocator* const line_allocator_;
  FollowExchange& exchange_;

  std::vector<RuleState> state_;  // one per rule, in config order
};

}  // namespace june
