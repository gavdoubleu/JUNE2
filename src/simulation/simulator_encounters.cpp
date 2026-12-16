// Simulator coordinated-encounter helpers: daily negotiation + slot injection
// + local-rank logging. Split from simulator.cpp (declared in
// simulation/simulator.h). The follow rules are in simulator_follows.cpp.
#include <iterator>
#include <utility>
#include <vector>

#include "simulation/encounters/eligibility.h"
#include "simulation/simulator.h"

namespace june {

using encounters::computeLocalEligibility;
using encounters::EncounterEligibility;

namespace {

// Pass 2: stamp the per-encounter venue_id / encounter_type_id onto every
// local eligible participant of any encounter that meets its min_required
// threshold. Then for virtual venues (negative IDs) register the host-rank
// ownership so the visitor exchange routes cross-rank participants
// correctly.
void applyEncounterInjection(
    const std::vector<EncounterEligibility>& slot_encounters,
    const std::vector<CoordinatedEncounter>& slot_agenda,
    const encounters::GlobalEligibility& global, const EncounterPlan& plan,
    WorldState& world, std::vector<PersonLocation>& locations,
    DomainManager* domain_mgr) {
  for (size_t i = 0; i < slot_encounters.size(); ++i) {
    const auto& ee = slot_encounters[i];
    const auto& enc = slot_agenda[ee.encounter_idx];

    // Use global eligible count if available (MPI mode with remote
    // participants); otherwise use local count (serial or all-local).
    const int total_eligible =
        encounters::eligibleCountOnEveryRank(ee, enc, global);

    if (total_eligible < ee.min_required || ee.local_eligible <= 0) continue;

    for (size_t array_idx : ee.eligible_indices) {
      locations[array_idx].venue_id = enc.venue_id;
      locations[array_idx].encounter_type_id = enc.encounter_type_id;
      // Copy the host's subset so every participant is binned in the host's
      // subgroup rather than using the scheduled venue's subset. Virtual
      // venues have no subset and retain -1.
      if (enc.host_subset_index >= 0)
        locations[array_idx].subset_index = enc.host_subset_index;
    }
    const EncounterType* type = plan.find(enc.encounter_type_id);
    if (type && type->visit_hop)
      encounters::startVisit(*type->visit_hop, enc.host_id, ee.eligible_indices,
                             world, locations);

#ifdef USE_MPI
    // Register virtual venue ownership so the visitor exchange can route
    // cross-rank encounter participants to the host's rank. Physical
    // venues already have ownership via the venue ownership map; virtual
    // venues need explicit registration. isVirtualVenue, to match the test in
    // Domain::ownsVenue that reads this registry back.
    if (domain_mgr && isVirtualVenue(enc.venue_id)) {
      int host_rank = domain_mgr->getPersonRank(enc.host_id);
      domain_mgr->setVenueRank(enc.venue_id, host_rank);
      if (host_rank == domain_mgr->getRank()) {
        domain_mgr->getDomain().registerVirtualVenue(enc.venue_id);
      }
    }
#else
    (void)domain_mgr;
#endif
  }
}

}  // namespace

void Simulator::negotiateAndLogDailyEncounters(int day) {
  if (!coordinated_encounter_manager_) return;
  CoordinatedEncounterManager::NegotiatedDay negotiated =
      coordinated_encounter_manager_->negotiateDay(
          day, config_.schedule.getDayTypeIndex(day), *encounter_exchange_);

  // Only this rank's hosted encounters, so none is logged twice.
  logFinalizedEncountersLocally(negotiated.hosted, day);

  std::vector<CoordinatedEncounter> finalized = std::move(negotiated.hosted);
  finalized.insert(finalized.end(),
                   std::make_move_iterator(negotiated.remote.begin()),
                   std::make_move_iterator(negotiated.remote.end()));
  encounter_agenda_ = encounters::DailyAgenda::build(std::move(finalized));
}

void Simulator::logFinalizedEncountersLocally(
    const std::vector<CoordinatedEncounter>& finalized, int day) {
  // Skip before anything enters the EventLogger buffer, so disabling this
  // avoids the RAM cost too, not just the HDF5 write. Encounters still
  // happen and still drive transmission (see
  // injectCoordinatedEncountersIntoSlot); this only gates whether they're
  // recorded to simulation_events.h5.
  if (!config_.simulation.save_coordinated_encounters) return;

  // One group_id per finalised encounter, shared by its pair-rows. It is
  // derived from (day, host, ordinal), so it is the same at any rank count.
  const std::vector<uint64_t> group_ids =
      assignEncounterGroupIds(finalized, day);
  for (size_t i = 0; i < finalized.size(); ++i) {
    const auto& enc = finalized[i];
    const uint64_t group_id = group_ids[i];
    for (PersonId pid : enc.participants) {
      if (pid != enc.host_id) {
        event_logger_.logCoordinatedEncounter(
            enc.host_id, pid, current_simulation_time_, enc.encounter_type_id,
            enc.slot, group_id);
      }
    }
  }
}

void Simulator::injectCoordinatedEncountersIntoSlot(int time_slot_index) {
  if (!coordinated_encounter_manager_) return;

  const std::vector<CoordinatedEncounter>& slot_agenda =
      encounter_agenda_.slot(time_slot_index);

  // Pass 1: compute each encounter's local eligible-participant set under
  // the alive + policy-block checks.
  std::vector<EncounterEligibility> slot_encounters =
      computeLocalEligibility(slot_agenda, current_simulation_time_,
                              config_.coordinated_encounters.plan(), world_,
                              locations_, policy_manager_.get());

  // Pass 1.5: in MPI mode, sum local_eligible across ranks for encounters
  // that span ranks so every rank sees the true global count. Collective, so
  // every rank calls it even with no encounters in the slot.
  // The ids are only needed by the Contact window, so without it only the
  // counts travel. Every rank reads the same config, so all take one branch.
  const bool want_ids = response_runner_ && response_runner_->windowActive();
  const encounters::GlobalEligibility global_ids =
      encounters::exchangeGlobalEligibility(slot_encounters, slot_agenda,
                                            world_, domain_mgr_ != nullptr,
                                            want_ids);

  // Pass 2: stamp venue_id / encounter_type_id onto eligible participants
  // for encounters that meet their min_required threshold.
  applyEncounterInjection(slot_encounters, slot_agenda, global_ids,
                          config_.coordinated_encounters.plan(), world_,
                          locations_, domain_mgr_);

  // Who the going-ahead encounters asked, for the Contact window. The follow
  // step comes next and may still move some of them.
  slot_injected_.clear();
  if (want_ids)
    slot_injected_ = encounters::goingAhead(slot_encounters, slot_agenda,
                                            world_, global_ids.ids);
}

}  // namespace june
