// Follow rules: each slot, followers are placed at the venue their host
// resolved. The binding helpers are in simulation/follow_rules/bindings.h.
#include "simulation/follow_rules/follow_manager.h"

#include <algorithm>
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
#include "simulation/follow_rules/follow_exchange.h"

namespace june {

namespace {

// Where a host is this slot, as seen by its followers. activity is the host's
// resolved activity, used to decide the follower-side activity exception.
// venue_type travels with the venue because a follower's rank may not hold the
// host's venue in its own halo and so cannot type it locally.
using follow_detail::HostSlot;

// Bind the followers here whom hosts on other ranks invited, keeping the
// smallest host id (order-independent, so identical at any rank count). A
// follower already claimed by an earlier rule is skipped, so exclusivity holds
// at any rank count.
void applyFollowInvites(const std::vector<FollowPick>& invites,
                        const FollowConfig& fc, WorldState& world,
                        std::unordered_map<PersonId, PersonId>& follower_host,
                        std::unordered_map<PersonId, PersonId>* new_follows,
                        const std::unordered_set<PersonId>& follower_excl,
                        const std::unordered_set<PersonId>& trips_ended) {
  for (const auto& [f, h] : invites) {
    if (follower_excl.count(f)) continue;  // claimed by an earlier rule
    auto existing = follower_host.find(f);
    if (existing != follower_host.end() && existing->second <= h) continue;
    const Person& fp = world.people[world.person_index.at(f)];
    if (fp.is_dead || follow_detail::onTripThisSlot(fp, trips_ended)) continue;
    if (!filtering::matchesCriteria(fp, &world, fc.follower)) continue;
    follower_host[f] = h;
    if (new_follows) (*new_follows)[f] = h;
  }
}

// Share where this slot's active hosts are, and add the other ranks' hosts to
// the slot: to host_loc only where they have a venue. The caller passes a slot
// already holding this rank's. Sharing only the slot-active hosts (not every
// enrolled host) keeps an off-hop host from being mirrored on a hop span.
void addRemoteHosts(WorldState& world,
                    const std::vector<PersonLocation>& locations,
                    FollowExchange& exchange, follow_detail::RuleSlot& slot) {
  std::vector<HostLocation> local;
  for (PersonId h : slot.active_now) {
    auto hi = world.person_index.find(h);
    if (hi == world.person_index.end()) continue;
    const PersonLocation& hl = locations[hi->second];
    local.push_back({h, hl.venue_id, hl.subset_index, hl.activity_index,
                     world.getVenueTypeId(hl.venue_id),
                     slot.trip_ended.count(h) != 0});
  }
  for (const HostLocation& remote : exchange.activeHostLocations(local)) {
    slot.active_now.insert(remote.host);
    // Before the venue check: a trip can end on a slot with no venue, and its
    // remote followers must still be released.
    if (remote.ended_trip) slot.trip_ended.insert(remote.host);
    if (remote.venue < 0) continue;
    // The host's rank typed this venue against its own all-venue type map, so
    // an unknown type means the exchange and that rank's venue registry have
    // diverged.
    if (remote.venue_type == kUnknownVenueTypeId)
      throw std::runtime_error("follow: host " + std::to_string(remote.host) +
                               " was shared with an unresolvable venue type "
                               "for venue " +
                               std::to_string(remote.venue));
    slot.host_loc[remote.host] = {remote.venue, remote.subset, remote.activity,
                                  remote.venue_type};
  }
}

}  // namespace

FollowManager::FollowManager(WorldState& world, const FollowRulesConfig& config,
                             uint64_t seed, PolicyManager* policies,
                             RuntimeGroupAllocator* line_allocator,
                             FollowExchange& exchange)
    : world_(world),
      rules_(config.rules),
      seed_(seed),
      policies_(policies),
      line_allocator_(line_allocator),
      exchange_(exchange),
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
  std::vector<FollowEdge> edges;
  for (size_t ri = 0; ri < rules_.size(); ++ri)
    for (const auto& [f, h] : state_[ri].follower_host)
      if (slots[ri].active_now.count(h))
        edges.push_back({static_cast<int>(ri), f, h});
  PersonId max_id = -1;
  for (const auto& e : edges) max_id = std::max({max_id, e.follower, e.host});
  std::vector<uint8_t> is_host(static_cast<size_t>(max_id + 1), 0);
  for (const auto& e : edges) is_host[static_cast<size_t>(e.host)] = 1;
  exchange_.mergePersonFlags(is_host);
  std::vector<FollowEdge> linked;
  for (const auto& e : edges)
    if (is_host[static_cast<size_t>(e.follower)]) linked.push_back(e);
  const std::vector<FollowEdge> chain = exchange_.chainBonds(linked);

  std::unordered_map<PersonId, PersonId> parent;
  follow_detail::RuleSlot all_hosts;  // every rule's, when there are chains
  if (!chain.empty()) {
    std::vector<FollowEdge> refused;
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
    addRemoteHosts(world_, locations, exchange_, all_hosts);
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
  // Who may follow, the hosts of a venue pool and the capped sets all come from
  // exchanges every rank joins, so the outcome does not depend on the rank
  // count.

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
  std::vector<FollowPick> remote_picks;  // the other person is not on this rank
  std::unordered_map<PersonId, PersonId> new_follows;
  if (fc.usesCriteria()) {
    if (day != st.follow_day) {
      st.follow_day = day;
      const follow_detail::FollowPeople people =
          follow_detail::buildFollowPeople(world_, fc, false, follower_excl,
                                           trips_ended, exchange_);
      follow_detail::rebuildCriteriaBindings(
          world_, fc, seed_, people, st.follower_host, st.active_hosts,
          remote_picks, fc.log ? &new_follows : nullptr, exchange_);
      // A host here whom only followers elsewhere picked must still be active,
      // so that those followers are told where the host is.
      for (PersonId host : exchange_.remoteCriteriaHosts(remote_picks))
        st.active_hosts.insert(host);
    }
  } else {
    const follow_detail::FollowPeople people = follow_detail::buildFollowPeople(
        world_, fc, true, follower_excl, trips_ended, exchange_);
    follow_detail::enrolFollowHosts(world_, fc, seed_, span_standing, people,
                                    trips_ended, st.active_hosts,
                                    st.follower_host, day, remote_picks,
                                    fc.log ? &new_follows : nullptr, exchange_);
    if (fc.usesNetwork())
      applyFollowInvites(exchange_.invites(remote_picks), fc, world_,
                         st.follower_host, fc.log ? &new_follows : nullptr,
                         follower_excl, trips_ended);
  }

  // Does any follower on any rank have a host on another rank? Only then does
  // sharing host locations have anything to carry.
  bool has_remote_host = false;
  for (const auto& [follower, host] : st.follower_host)
    if (!world_.person_index.count(host)) {
      has_remote_host = true;
      break;
    }
  const bool cross_rank = exchange_.anyRank(has_remote_host);

  // Report each newly-established follow on the follower's rank only. Empty
  // unless the rule asks for a log.
  for (const auto& [follower, host] : new_follows)
    new_follows_out.push_back({rule_id, follower, host});

  // 2. Which hosts are placed somewhere this slot, and where? Local hosts come
  //    from locations; remote (network) hosts from the exchange. A hop-span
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
  if (cross_rank) addRemoteHosts(world_, locations, exchange_, slot);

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
