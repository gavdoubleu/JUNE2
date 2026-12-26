// Follow rules: each slot, followers are placed at the venue their host
// resolved. The binding helpers are in simulation/follow_rules/bindings.h.
#include "simulation/follow_rules/follow_manager.h"

#include <algorithm>
#include <cstdint>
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

}  // namespace

namespace follow_detail {

// What is known this slot about hosts, on this rank or another. Everything is
// read before any follower moves, so placing does not depend on the order
// followers are visited in.
class SlotHosts {
 public:
  // The arguments must outlive this.
  SlotHosts(const WorldState& world,
            const std::vector<PersonLocation>& locations,
            const std::unordered_set<PersonId>& trips_ended,
            FollowExchange& exchange)
      : world_(world),
        locations_(locations),
        trips_ended_(trips_ended),
        exchange_(exchange) {}

  // Learns about these people, asking other ranks for any of theirs not known
  // yet. Repeats are allowed. Collective under MPI.
  void learn(const std::vector<PersonId>& people) {
    std::vector<PersonId> to_ask;
    for (PersonId person : people)
      if (!find(person)) to_ask.push_back(person);
    std::sort(to_ask.begin(), to_ask.end());
    to_ask.erase(std::unique(to_ask.begin(), to_ask.end()), to_ask.end());
    for (const HostAnswer& answer : exchange_.hosts(
             to_ask, [this](PersonId person) { return readLocal(person); }))
      known_.emplace(answer.host, answer);
  }

  // Null for a person on another rank not learnt about yet. Someone here can
  // always be found, so do not call this once followers have started to move.
  const HostAnswer* find(PersonId person) {
    const auto known = known_.find(person);
    if (known != known_.end()) return &known->second;
    if (!world_.person_index.count(person)) return nullptr;
    return &known_.emplace(person, readLocal(person)).first->second;
  }

  // For a person already learnt about.
  const HostAnswer& at(PersonId person) const { return known_.at(person); }

 private:
  HostAnswer readLocal(PersonId person) const {
    const size_t index = world_.person_index.at(person);
    const Person& host = world_.people[index];
    const PersonLocation& location = locations_[index];
    return {.host = person,
            .alive = !host.is_dead,
            .on_trip = onTripThisSlot(host, trips_ended_),
            .ended_trip = trips_ended_.count(person) != 0,
            .venue = location.venue_id,
            .subset = location.subset_index,
            .activity = location.activity_index};
  }

  const WorldState& world_;
  const std::vector<PersonLocation>& locations_;
  const std::unordered_set<PersonId>& trips_ended_;
  FollowExchange& exchange_;
  std::unordered_map<PersonId, HostAnswer> known_;
};

}  // namespace follow_detail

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

  // Other ranks are asked about hosts twice a slot, however many rules there
  // are. First, the hosts of the bonds already held. A criteria rule about to
  // rebuild drops its bonds, so its hosts are not needed.
  follow_detail::SlotHosts hosts(world_, locations, ended, exchange_);
  std::vector<PersonId> wanted;
  for (size_t ri = 0; ri < rules_.size(); ++ri) {
    if (!rules_[ri].enabled) continue;
    if (rules_[ri].usesCriteria() && state_[ri].follow_day != day) continue;
    for (const auto& [follower, host] : state_[ri].follower_host)
      wanted.push_back(host);
  }
  hosts.learn(wanted);

  // The rules run in config order, carrying forward everyone an earlier rule
  // has bound as a follower. A later rule yields to them, so a follower belongs
  // to the first rule that binds it, and a host may recur across rules. Config
  // order is fixed on every rank, so the resolution is the same at any rank
  // count.
  std::unordered_set<PersonId> committed_followers;
  std::vector<FollowEdge> live_bonds;  // rule by rule
  for (size_t ri = 0; ri < rules_.size(); ++ri) {
    if (!rules_[ri].enabled) continue;
    processRule(day, static_cast<uint8_t>(ri), ended, hosts,
                committed_followers, live_bonds, result.new_follows);
  }

  // A host may itself follow, so some followers' hosts are followers too. Find
  // the live bonds whose follower is also someone's host (everyone else cannot
  // be part of a loop), share them, and settle them: a loop is cut by refusing
  // its last bond in a fixed order, so the cut is the same at any rank count.
  PersonId max_id = -1;
  for (const auto& e : live_bonds)
    max_id = std::max({max_id, e.follower, e.host});
  std::vector<uint8_t> is_host(static_cast<size_t>(max_id + 1), 0);
  for (const auto& e : live_bonds) is_host[static_cast<size_t>(e.host)] = 1;
  exchange_.mergePersonFlags(is_host);
  std::vector<FollowEdge> linked;
  for (const auto& e : live_bonds)
    if (is_host[static_cast<size_t>(e.follower)]) linked.push_back(e);
  const std::vector<FollowEdge> chain = exchange_.chainBonds(linked);

  std::vector<FollowEdge> refused;
  const std::unordered_map<PersonId, PersonId> parent =
      follow_detail::flattenFollowEdges(chain, refused);
  result.loops_refused = refused.size();
  if (!refused.empty()) {
    std::unordered_set<PersonId> released;  // each has one bond at most
    for (const auto& r : refused) {
      state_[static_cast<size_t>(r.rule)].follower_host.erase(r.follower);
      released.insert(r.follower);
    }
    std::erase_if(live_bonds, [&](const FollowEdge& bond) {
      return released.count(bond.follower) != 0;
    });
  }

  // Second, the hosts bound this slot and the ends of chains. A host who is not
  // the end of a chain still says whether their trip ended.
  wanted.clear();
  for (const auto& bond : live_bonds) {
    wanted.push_back(bond.host);
    const PersonId root = follow_detail::followRoot(parent, bond.host);
    if (root != bond.host) wanted.push_back(root);
  }
  hosts.learn(wanted);

  // Followers bound for a line take over their host's rider entries, so they
  // board the same runtime groups at the same time. Done once for all rules,
  // since it costs one exchange between ranks.
  std::vector<std::pair<PersonId, PersonId>> cotravel;
  for (const auto& bond : live_bonds)
    placeFollower(rules_[static_cast<size_t>(bond.rule)], bond.follower,
                  hosts.at(follow_detail::followRoot(parent, bond.host)),
                  current_time, locations, cotravel, result.placements);
  if (line_allocator_) line_allocator_->attachFollowers(cotravel);
  releaseEndedTrips(ended, live_bonds, hosts);
  return result;
}

void FollowManager::releaseEndedTrips(
    const std::unordered_set<PersonId>& trips_ended,
    const std::vector<FollowEdge>& live_bonds,
    const follow_detail::SlotHosts& hosts) {
  // A standing bond has no trip to end, and a criteria bond lasts until the
  // daily rebuild.
  const auto ends_with_trip = [](const FollowConfig& fc) {
    return fc.enabled && !fc.usesCriteria() &&
           fc.span == FollowConfig::Span::Hop;
  };
  for (size_t ri = 0; ri < rules_.size(); ++ri)
    if (ends_with_trip(rules_[ri]))
      for (PersonId host : trips_ended) state_[ri].active_hosts.erase(host);
  for (const auto& bond : live_bonds) {
    const auto ri = static_cast<size_t>(bond.rule);
    if (ends_with_trip(rules_[ri]) && hosts.at(bond.host).ended_trip)
      state_[ri].follower_host.erase(bond.follower);
  }
}

void FollowManager::processRule(
    int day, uint8_t rule_id, const std::unordered_set<PersonId>& trips_ended,
    follow_detail::SlotHosts& hosts,
    std::unordered_set<PersonId>& committed_followers,
    std::vector<FollowEdge>& live_bonds,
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
  //    it, serialising the result. Its network pool may reach across ranks,
  //    so it sends each remote follower an invite.
  bool span_standing = fc.span == FollowConfig::Span::Standing;
  follow_detail::FollowPeople people;  // stays empty between rebuilds
  std::unordered_map<PersonId, PersonId> new_follows;
  if (fc.usesCriteria()) {
    if (day != st.follow_day) {
      st.follow_day = day;
      people = follow_detail::buildFollowPeople(
          world_, fc, false, follower_excl, trips_ended, exchange_);
      follow_detail::rebuildCriteriaBindings(
          world_, fc, seed_, people, st.follower_host,
          fc.log ? &new_follows : nullptr, exchange_);
    }
  } else {
    people = follow_detail::buildFollowPeople(world_, fc, true, follower_excl,
                                              trips_ended, exchange_);
    std::vector<FollowPick> remote_picks;  // the follower is not on this rank
    follow_detail::enrolFollowHosts(world_, fc, seed_, span_standing, people,
                                    trips_ended, st.active_hosts,
                                    st.follower_host, day, remote_picks,
                                    fc.log ? &new_follows : nullptr, exchange_);
    if (fc.usesNetwork())
      applyFollowInvites(exchange_.invites(remote_picks), fc, world_,
                         st.follower_host, fc.log ? &new_follows : nullptr,
                         follower_excl, trips_ended);
  }

  // Report each newly-established follow on the follower's rank only. Empty
  // unless the rule asks for a log.
  for (const auto& [follower, host] : new_follows)
    new_follows_out.push_back({rule_id, follower, host});

  // 2. Which hosts are live? A hop-span host counts through their trip's last
  //    slot; a standing host counts while alive. A host on another rank not
  //    asked about yet was bound this slot, from the table, which says so too.
  const auto is_live = [&](PersonId host) {
    const HostAnswer* known = hosts.find(host);
    if (!known) return people.liveHost(host);
    return known->alive && (span_standing || known->on_trip);
  };
  std::erase_if(st.active_hosts, [&](PersonId host) {
    const auto here = world_.person_index.find(host);
    if (here == world_.person_index.end()) return true;
    const Person& person = world_.people[here->second];
    return person.is_dead || !(span_standing || follow_detail::onTripThisSlot(
                                                    person, trips_ended));
  });

  // 3. Release followers whose host has dropped out. Only stochastic bindings
  //    are consumed this way. A criteria binding is owned by the daily rebuild:
  //    while its host is off trip or dead the follower keeps their own
  //    schedule. Everyone still bound is now committed, so later rules skip
  //    them.
  const bool criteria = fc.usesCriteria();
  for (auto it = st.follower_host.begin(); it != st.follower_host.end();) {
    const auto [follower, host] = *it;
    const bool live = is_live(host);
    if (!live && !criteria) {
      it = st.follower_host.erase(it);
      continue;
    }
    committed_followers.insert(follower);
    if (live) live_bonds.push_back({rule_id, follower, host});
    ++it;
  }
}

// Every location was read before any follower moved, so the result does not
// depend on the order rules run in. The rule's own exceptions still decide
// whether this follower moves.
void FollowManager::placeFollower(
    const FollowConfig& fc, PersonId follower, const HostAnswer& root,
    double current_time, std::vector<PersonLocation>& locations,
    std::vector<std::pair<PersonId, PersonId>>& cotravel,
    std::vector<FollowerPlacement>& placements) const {
  if (root.venue < 0) return;  // live but nowhere this slot
  auto fi = world_.person_index.find(follower);
  if (fi == world_.person_index.end() || world_.people[fi->second].is_dead)
    return;

  PersonLocation& floc = locations[fi->second];
  const uint8_t host_venue_type = world_.getVenueTypeId(root.venue);
  if (follow_detail::mirrorSuppressed(fc, root.activity, host_venue_type,
                                      floc.activity_index))
    return;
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
          host_venue_type, root.venue, current_time))
    return;

  // A rider cannot be dropped off mid-journey; see strandsRider.
  if (line_allocator_ &&
      follow_detail::strandsRider(*line_allocator_, floc.venue_id, root.venue))
    return;

  // Travelling with the host means riding the host's whole journey, not the
  // single leg their location happens to name. A journey is all or nothing:
  // if any leg of it is a venue type this rule excepts, the follower stays on
  // its own schedule, because a child cannot be dropped at a bus stop and
  // rejoin two legs later.
  if (line_allocator_ && line_allocator_->isPartialPresenceVenue(root.venue)) {
    for (VenueId leg : line_allocator_->legsOf(root.host))
      // The host's line may belong to another rank, whose venue types this
      // rank does not hold, so take the type the rider broadcast carried.
      if (follow_detail::venueExcepted(fc, line_allocator_->venueTypeOf(leg)))
        return;
    cotravel.emplace_back(follower, root.host);
  }

  // Copy the host's (venue, subset). The host resolved the subset against
  // this venue, so it is valid there and identical at any rank count.
  floc.venue_id = root.venue;
  floc.encounter_type_id = fc.encounter_type_id;
  floc.subset_index = root.subset;
  placements.push_back({follower, root.host});
}

}  // namespace june
