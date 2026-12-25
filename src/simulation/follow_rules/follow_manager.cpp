// Follow rules: each slot, followers are placed at the venue their host
// resolved. The binding helpers are in simulation/follow_rules/bindings.h.
#include "simulation/follow_rules/follow_manager.h"

#include <cstdint>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "activity/runtime_group_allocator.h"
#include "core/config.h"
#include "core/world_state.h"
#include "epidemiology/policy.h"
#include "simulation/follow_rules/bindings.h"
#ifdef USE_MPI
#include "parallel/mpi_utils.h"
#endif

namespace june {

namespace {

// Where a host is this slot, as seen by its followers. activity is the host's
// resolved activity, used to decide the follower-side activity exception.
// venue_type travels with the venue because a follower's rank may not hold the
// host's venue in its own halo and so cannot type it locally.
using follow_detail::HostSlot;

#ifdef USE_MPI
// Route network follow invites across ranks: apply each (follower, host) pair
// whose follower is local, keeping the smallest host_id (order-independent, so
// identical at any rank count). A follower already claimed by an earlier rule
// on its own rank is dropped here, so exclusivity holds at any rank count.
void applyFollowInvites(
    const std::vector<std::pair<PersonId, PersonId>>& invites,
    const FollowConfig& fc, WorldState& world,
    std::unordered_map<PersonId, PersonId>& follower_host,
    std::unordered_map<PersonId, PersonId>* new_follows,
    const std::unordered_set<PersonId>& follower_excl,
    const std::unordered_set<PersonId>& trips_ended) {
  std::vector<int32_t> local;
  local.reserve(invites.size() * 2);
  for (const auto& [f, h] : invites) {
    local.push_back(f);
    local.push_back(h);
  }
  std::vector<int32_t> all = mpi_utils::allgathervInt32(local);
  for (size_t i = 0; i + 1 < all.size(); i += 2) {
    PersonId f = all[i], h = all[i + 1];
    if (follower_excl.count(f)) continue;  // claimed by an earlier rule
    auto existing = follower_host.find(f);
    if (existing != follower_host.end() && existing->second <= h) continue;
    auto mi = world.person_index.find(f);
    if (mi == world.person_index.end()) continue;  // not local to this rank
    const Person& fp = world.people[mi->second];
    if (fp.is_dead || follow_detail::onTripThisSlot(fp, trips_ended)) continue;
    if (!filtering::matchesCriteria(fp, &world, fc.follower)) continue;
    follower_host[f] = h;
    if (new_follows) (*new_follows)[f] = h;
  }
}

// A network criteria follower picks its host locally, but that host may live on
// another rank. This gathers every (follower, host) pick and each rank adds to
// its active set the hosts it owns, so their locations get broadcast for
// mirroring. The follower side of the pick was already recorded locally.
void activateRemoteCriteriaHosts(
    const std::vector<std::pair<PersonId, PersonId>>& picks, WorldState& world,
    std::unordered_set<PersonId>& active_hosts) {
  std::vector<int32_t> local;
  local.reserve(picks.size() * 2);
  for (const auto& [f, h] : picks) {
    local.push_back(f);
    local.push_back(h);
  }
  std::vector<int32_t> all = mpi_utils::allgathervInt32(local);
  for (size_t i = 0; i + 1 < all.size(); i += 2) {
    PersonId h = all[i + 1];
    if (world.person_index.count(h)) active_hosts.insert(h);
  }
}

// Broadcast the hosts that are active this slot so remote followers can mirror.
// The caller passes a slot already holding this rank's active hosts; each is
// sent with its location and whether its trip ended, and the received remote
// hosts are added back into the slot (into host_loc only where they have a
// venue). The host's activity travels too so the activity exception works
// cross-rank. Sending only the slot-active hosts (not every enrolled host)
// keeps an off-hop host from being mirrored on a hop span.
//
// Ints per host on the wire. Shared by the packer, the bounds guard and the
// unpack stride so the two halves cannot drift.
constexpr size_t kHostLocationInts = 6;

void broadcastHostLocations(WorldState& world,
                            const std::vector<PersonLocation>& locations,
                            follow_detail::RuleSlot& slot) {
  std::vector<int32_t> local;
  for (PersonId h : slot.active_now) {
    auto hi = world.person_index.find(h);
    if (hi == world.person_index.end()) continue;
    const PersonLocation& hl = locations[hi->second];
    local.push_back(h);
    local.push_back(hl.venue_id);
    local.push_back(hl.subset_index);
    local.push_back(hl.activity_index);
    local.push_back(world.getVenueTypeId(hl.venue_id));
    local.push_back(slot.trip_ended.count(h) ? 1 : 0);
  }
  std::vector<int32_t> all = mpi_utils::allgathervInt32(local);
  for (size_t i = 0; i + kHostLocationInts <= all.size();
       i += kHostLocationInts) {
    PersonId h = all[i];
    VenueId v = all[i + 1];
    SubsetIndex s = all[i + 2];
    int16_t act = static_cast<int16_t>(all[i + 3]);
    uint8_t venue_type = static_cast<uint8_t>(all[i + 4]);
    const bool ended_trip = all[i + 5] != 0;
    slot.active_now.insert(h);
    // Before the venue check: a trip can end on a slot with no venue, and its
    // remote followers must still be released.
    if (ended_trip) slot.trip_ended.insert(h);
    if (v < 0) continue;
    // The sender typed this venue against its own all-venue type map, and the
    // v < 0 check above has already excluded venue-less hosts, so an unknown
    // type arriving here means the wire and the sender's venue registry have
    // diverged.
    if (venue_type == kUnknownVenueTypeId)
      throw std::runtime_error(
          "follow: host " + std::to_string(h) +
          " was broadcast with an unresolvable venue type for venue " +
          std::to_string(v));
    slot.host_loc[h] = {v, s, act, venue_type};
  }
}
#endif  // USE_MPI

}  // namespace

FollowManager::FollowManager(WorldState& world, const FollowRulesConfig& config,
                             uint64_t seed, PolicyManager* policies,
                             RuntimeGroupAllocator* line_allocator,
                             bool split_across_ranks)
    : world_(world),
      rules_(config.rules),
      seed_(seed),
      policies_(policies),
      line_allocator_(line_allocator),
      split_across_ranks_(split_across_ranks),
      state_(config.rules.size()) {}

std::vector<FollowRuleSnapshot> FollowManager::snapshot() const {
  std::vector<FollowRuleSnapshot> snapshots;
  for (size_t ri = 0; ri < rules_.size(); ++ri) {
    if (rules_[ri].usesCriteria()) continue;
    const RuleState& st = state_[ri];
    snapshots.push_back({rules_[ri].name,
                         {st.follower_host.begin(), st.follower_host.end()},
                         {st.active_hosts.begin(), st.active_hosts.end()}});
  }
  return snapshots;
}

std::vector<std::string> FollowManager::restore(
    const std::vector<FollowRuleSnapshot>& snapshots) {
  state_.assign(rules_.size(), RuleState{});
  std::vector<std::string> unmatched;
  for (const FollowRuleSnapshot& saved : snapshots) {
    bool matched = false;
    for (size_t ri = 0; ri < rules_.size(); ++ri) {
      if (rules_[ri].name != saved.rule_name || rules_[ri].usesCriteria())
        continue;
      matched = true;
      for (const auto& [follower, host] : saved.bonds)
        state_[ri].follower_host[follower] = host;
      state_[ri].active_hosts.insert(saved.tried_hosts.begin(),
                                     saved.tried_hosts.end());
    }
    if (!matched) unmatched.push_back(saved.rule_name);
  }
  return unmatched;
}

FollowSlotResult FollowManager::placeFollowers(
    double current_time, std::vector<PersonLocation>& locations,
    const std::vector<PersonId>& trips_ended) {
  FollowSlotResult result;
  if (rules_.empty()) return result;
  const int day = static_cast<int>(current_time);
  const std::unordered_set<PersonId> ended(trips_ended.begin(),
                                           trips_ended.end());

  // The rules run in config order, carrying forward everyone an earlier rule
  // has bound as a follower. A later rule yields to them, so a follower belongs
  // to the first rule that binds it, and a host may recur across rules. Config
  // order is fixed on every rank, so the resolution is the same at any rank
  // count.
  std::unordered_set<PersonId> committed_followers;
  std::vector<follow_detail::RuleSlot> slots(rules_.size());
  for (size_t ri = 0; ri < rules_.size(); ++ri) {
    if (!rules_[ri].enabled) continue;
    processRule(day, static_cast<uint8_t>(ri), locations, ended, slots[ri],
                committed_followers, result.new_follows);
  }

  // A host may itself follow, so some followers' hosts are followers too. Find
  // the live bonds whose follower is also someone's host (everyone else cannot
  // be part of a loop), share them, and settle them: a loop is cut by refusing
  // its last bond in a fixed order, so the cut is the same at any rank count.
  std::vector<follow_detail::FollowEdge> edges;
  for (size_t ri = 0; ri < rules_.size(); ++ri)
    for (const auto& [f, h] : state_[ri].follower_host)
      if (slots[ri].active_now.count(h))
        edges.push_back({static_cast<int>(ri), f, h});
  std::vector<uint8_t> is_host(
      static_cast<size_t>(
          follow_detail::maxPersonIdAcrossRanks(world_, split_across_ranks_) +
          1),
      0);
  for (const auto& e : edges) is_host[static_cast<size_t>(e.host)] = 1;
  follow_detail::orAcrossRanks(is_host, split_across_ranks_);
  std::vector<int32_t> flat;
  for (const auto& e : edges)
    if (is_host[static_cast<size_t>(e.follower)])
      flat.insert(flat.end(), {e.rule, e.follower, e.host});
  std::vector<follow_detail::FollowEdge> chain;
  const std::vector<int32_t> all =
      follow_detail::gatherAllRanks(flat, split_across_ranks_);
  for (size_t i = 0; i + 3 <= all.size(); i += 3)
    chain.push_back({all[i], all[i + 1], all[i + 2]});

  std::unordered_map<PersonId, PersonId> parent;
  follow_detail::RuleSlot all_hosts;  // every rule's, when there are chains
  if (!chain.empty()) {
    std::vector<follow_detail::FollowEdge> refused;
    parent = follow_detail::flattenFollowEdges(chain, refused);
    for (const auto& r : refused)
      state_[static_cast<size_t>(r.rule)].follower_host.erase(r.follower);
    result.loops_refused = refused.size();
    // A chain's root can be on another rank and in no rule's broadcast, so
    // share every rule's hosts once, before anyone moves.
    for (const auto& s : slots) {
      all_hosts.host_loc.insert(s.host_loc.begin(), s.host_loc.end());
      all_hosts.active_now.insert(s.active_now.begin(), s.active_now.end());
    }
#ifdef USE_MPI
    if (split_across_ranks_)
      broadcastHostLocations(world_, locations, all_hosts);
#endif
  }

  // Followers bound for a line take over their host's rider entries, so they
  // board the same runtime groups at the same time. Done once for all rules,
  // since it costs one exchange between ranks.
  std::vector<std::pair<PersonId, PersonId>> cotravel;
  for (size_t ri = 0; ri < rules_.size(); ++ri) {
    if (!rules_[ri].enabled) continue;
    mirrorRule(rules_[ri], state_[ri], current_time, slots[ri].active_now,
               chain.empty() ? slots[ri].host_loc : all_hosts.host_loc, parent,
               locations, cotravel, result.placements);
  }
  if (line_allocator_) line_allocator_->attachFollowers(cotravel);
  releaseEndedTrips(slots);
  return result;
}

void FollowManager::releaseEndedTrips(
    const std::vector<follow_detail::RuleSlot>& slots) {
  for (size_t ri = 0; ri < rules_.size(); ++ri) {
    // A standing bond has no trip to end, and a criteria bond lasts until the
    // daily rebuild.
    if (rules_[ri].usesCriteria() ||
        rules_[ri].span == FollowConfig::Span::Standing)
      continue;
    const std::unordered_set<PersonId>& trip_ended = slots[ri].trip_ended;
    if (trip_ended.empty()) continue;
    RuleState& st = state_[ri];
    for (PersonId host : trip_ended) st.active_hosts.erase(host);
    for (auto it = st.follower_host.begin(); it != st.follower_host.end();) {
      if (trip_ended.count(it->second))
        it = st.follower_host.erase(it);
      else
        ++it;
    }
  }
}

void FollowManager::processRule(
    int day, uint8_t rule_id, const std::vector<PersonLocation>& locations,
    const std::unordered_set<PersonId>& trips_ended,
    follow_detail::RuleSlot& slot,
    std::unordered_set<PersonId>& committed_followers,
    std::vector<NewFollow>& new_follows_out) {
  const FollowConfig& fc = rules_[rule_id];
  RuleState& st = state_[rule_id];
  // With the world split across ranks, who may follow, the hosts of a venue
  // pool and the capped sets all come from exchanges every rank joins, so the
  // outcome does not depend on the rank count.

  // A person follows under at most one rule, the first that binds them; a
  // host may follow too, and a chain is settled once every rule has run. These
  // are this rank's people; the table merges them across ranks.
  const std::unordered_set<PersonId>& follower_excl = committed_followers;

  // A binding this rule already holds may have just been claimed by an earlier
  // rule; drop it so exclusivity holds. A criteria rebuild would redo this, but
  // it only runs on a new day, so this also covers a criteria rule between
  // rebuilds.
  for (auto it = st.follower_host.begin(); it != st.follower_host.end();) {
    if (follower_excl.count(it->first))
      it = st.follower_host.erase(it);
    else
      ++it;
  }

  // 1. Form the bindings. Criteria has no randomness, so its whole set of
  //    bindings is rebuilt once a day; being derived rather than rolled, a
  //    fresh run and one resumed from a checkpoint arrive at the same bindings
  //    with nothing saved. Stochastic instead enrols each host once (as a trip
  //    starts for a hop span, or once up front for a standing span) and keeps
  //    it, serialising the result. In both cases a network pool may reach
  //    across ranks: criteria routes each remote host to its owner so its
  //    location is broadcast, stochastic routes each remote follower to its
  //    owner.
  bool span_standing = fc.span == FollowConfig::Span::Standing;
  std::vector<std::pair<PersonId, PersonId>> remote_pairs;
  std::unordered_map<PersonId, PersonId> new_follows;
  if (fc.usesCriteria()) {
    if (day != st.follow_day) {
      st.follow_day = day;
      const follow_detail::FollowPeople people =
          follow_detail::buildFollowPeople(world_, fc, false, follower_excl,
                                           trips_ended, split_across_ranks_);
      follow_detail::rebuildCriteriaBindings(
          world_, fc, seed_, people, st.follower_host, st.active_hosts,
          split_across_ranks_ ? &remote_pairs : nullptr,
          fc.log ? &new_follows : nullptr, split_across_ranks_);
#ifdef USE_MPI
      if (split_across_ranks_)
        activateRemoteCriteriaHosts(remote_pairs, world_, st.active_hosts);
#endif
    }
  } else {
    const follow_detail::FollowPeople people = follow_detail::buildFollowPeople(
        world_, fc, true, follower_excl, trips_ended, split_across_ranks_);
    follow_detail::enrolFollowHosts(
        world_, fc, seed_, span_standing, people, trips_ended, st.active_hosts,
        st.follower_host, day, split_across_ranks_ ? &remote_pairs : nullptr,
        fc.log ? &new_follows : nullptr, split_across_ranks_);
#ifdef USE_MPI
    if (split_across_ranks_ && fc.usesNetwork())
      applyFollowInvites(remote_pairs, fc, world_, st.follower_host,
                         fc.log ? &new_follows : nullptr, follower_excl,
                         trips_ended);
#endif
  }

  // Does any follower on any rank have a host on another rank? Only then does
  // a per-slot broadcast of host locations have anything to carry.
  bool cross_rank = false;
#ifdef USE_MPI
  if (split_across_ranks_) {
    int remote = 0;
    for (const auto& [follower, host] : st.follower_host)
      if (!world_.person_index.count(host)) {
        remote = 1;
        break;
      }
    MPI_Allreduce(MPI_IN_PLACE, &remote, 1, MPI_INT, MPI_MAX, MPI_COMM_WORLD);
    cross_rank = remote != 0;
  }
#endif

  // Report each newly-established follow on the follower's rank only. Empty
  // unless the rule asks for a log.
  for (const auto& [follower, host] : new_follows)
    new_follows_out.push_back({rule_id, follower, host});

  // 2. Which hosts are placed somewhere this slot, and where? Local hosts come
  //    from locations; remote (network) hosts from a broadcast. A hop-span
  //    host counts through its trip's last slot; a standing host counts while
  //    it is alive. For a stochastic binding a host that has dropped out is
  //    removed here so it stops being broadcast and its followers get released
  //    below. A criteria binding is owned by the daily rebuild, so its set is
  //    left untouched: an off-hop or just-dead host is simply skipped this slot
  //    (its followers keep their own schedule) and the next rebuild revises the
  //    set.
  bool criteria = fc.usesCriteria();
  std::unordered_map<PersonId, HostSlot>& host_loc = slot.host_loc;
  std::unordered_set<PersonId>& active_now = slot.active_now;
  host_loc.clear();
  active_now.clear();
  slot.trip_ended.clear();
  for (auto it = st.active_hosts.begin(); it != st.active_hosts.end();) {
    auto hi = world_.person_index.find(*it);
    bool live =
        hi != world_.person_index.end() && !world_.people[hi->second].is_dead &&
        (span_standing ||
         follow_detail::onTripThisSlot(world_.people[hi->second], trips_ended));
    if (!live) {
      if (criteria) {
        ++it;
        continue;
      }
      it = st.active_hosts.erase(it);
      continue;
    }
    active_now.insert(*it);
    if (trips_ended.count(*it)) slot.trip_ended.insert(*it);
    const PersonLocation& hl = locations[hi->second];
    if (hl.venue_id >= 0)
      host_loc[*it] = {hl.venue_id, hl.subset_index, hl.activity_index,
                       world_.getVenueTypeId(hl.venue_id)};
    ++it;
  }
#ifdef USE_MPI
  if (cross_rank) broadcastHostLocations(world_, locations, slot);
#endif

  // 3. Release followers whose host has dropped out. Only stochastic bindings
  //    are consumed this way; a criteria binding persists until the daily
  //    rebuild, so nothing is erased here for it.
  if (!criteria) {
    for (auto f = st.follower_host.begin(); f != st.follower_host.end();) {
      if (!active_now.count(f->second))
        f = st.follower_host.erase(f);
      else
        ++f;
    }
  }

  // This rule's followers are now committed, so later rules skip them.
  for (const auto& [follower, host] : st.follower_host)
    committed_followers.insert(follower);
}

// Mirror each of a rule's followers onto the location of the end of its chain
// (its root host) for this slot. Every location was read before any follower
// moved, so the result does not depend on the order rules run in. The rule's
// own exceptions still decide whether this follower moves.
void FollowManager::mirrorRule(
    const FollowConfig& fc, const RuleState& st, double current_time,
    const std::unordered_set<PersonId>& live_hosts,
    const std::unordered_map<PersonId, follow_detail::HostSlot>& host_loc,
    const std::unordered_map<PersonId, PersonId>& parent,
    std::vector<PersonLocation>& locations,
    std::vector<std::pair<PersonId, PersonId>>& cotravel,
    std::vector<FollowerPlacement>& placements) const {
  for (const auto& [follower, direct_host] : st.follower_host) {
    // A criteria bond outlives its host's trip or death, so the host may not
    // count this slot, even if another rule still has them in host_loc.
    if (!live_hosts.count(direct_host)) continue;
    const PersonId host = follow_detail::followRoot(parent, direct_host);
    auto fi = world_.person_index.find(follower);
    if (fi == world_.person_index.end() || world_.people[fi->second].is_dead)
      continue;
    auto hl = host_loc.find(host);
    if (hl == host_loc.end()) continue;  // host active but no venue this slot

    PersonLocation& floc = locations[fi->second];
    // Off the wire, not a local lookup: a cross-rank host's venue is outside
    // this rank's halo and would type as unresolvable here.
    const uint8_t host_venue_type = hl->second.venue_type;
    if (follow_detail::mirrorSuppressed(fc, hl->second.activity,
                                        host_venue_type, floc.activity_index))
      continue;
    // The follower's own policy wins. If a policy would move them (sick and
    // sent home, say), decline the mirror and leave them on their own
    // schedule — ActivityManager has already placed them, and declining to
    // mirror moves nobody anywhere. The question is asked about the host's
    // venue type, since that is where the mirror is about to put them; a
    // venue-gated policy asked about their own venue would miss. Only the
    // named leg is gated — a partial-presence host's other legs are handled by
    // the venue exceptions below.
    if (follow_detail::policySuppressesMirror(
            policies_, world_.people[fi->second], floc.activity_index,
            host_venue_type, hl->second.venue, current_time))
      continue;

    // A rider cannot be dropped off mid-journey; see strandsRider.
    if (line_allocator_ &&
        follow_detail::strandsRider(*line_allocator_, floc.venue_id,
                                    hl->second.venue))
      continue;

    // Travelling with the host means riding the host's whole journey, not the
    // single leg their location happens to name. A journey is all or nothing:
    // if any leg of it is a venue type this rule excepts, the follower stays on
    // its own schedule, because a child cannot be dropped at a bus stop and
    // rejoin two legs later.
    if (line_allocator_ &&
        line_allocator_->isPartialPresenceVenue(hl->second.venue)) {
      const auto& legs = line_allocator_->legsOf(host);
      bool excepted = false;
      for (VenueId leg : legs) {
        // The host's line may belong to another rank, whose venue types this
        // rank does not hold, so take the type the rider broadcast carried.
        if (follow_detail::venueExcepted(fc,
                                         line_allocator_->venueTypeOf(leg))) {
          excepted = true;
          break;
        }
      }
      if (excepted) continue;
      cotravel.emplace_back(follower, host);
    }

    // Copy the host's (venue, subset). The host resolved the subset against
    // this venue, so it is valid there and identical at any rank count.
    floc.venue_id = hl->second.venue;
    floc.encounter_type_id = fc.encounter_type_id;
    floc.subset_index = hl->second.subset;
    placements.push_back({follower, host});
  }
}

}  // namespace june
