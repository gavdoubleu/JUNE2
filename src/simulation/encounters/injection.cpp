// Pass 2 of coordinated-encounter injection: see injection.h.
#include "simulation/encounters/injection.h"

#include "simulation/encounters/visit_hop.h"

namespace june {
namespace encounters {

void injectGoingAhead(const std::vector<EncounterEligibility>& slot_encounters,
                      const std::vector<CoordinatedEncounter>& slot_agenda,
                      const GlobalEligibility& global,
                      const EncounterPlan& plan, WorldState& world,
                      std::vector<PersonLocation>& locations,
                      EncounterExchange& exchange) {
  for (size_t i = 0; i < slot_encounters.size(); ++i) {
    const auto& ee = slot_encounters[i];
    const auto& enc = slot_agenda[ee.encounter_idx];

    // Use global eligible count if available (MPI mode with remote
    // participants); otherwise use local count (serial or all-local).
    // No local-eligible guard: the host's rank must host a virtual venue
    // that goes ahead even when none of its own people can attend.
    const int total_eligible = eligibleCountOnEveryRank(ee, enc, global);

    if (total_eligible < ee.min_required) continue;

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
      startVisit(*type->visit_hop, enc.host_id, ee.eligible_indices, world,
                 locations);

    // isVirtualVenue, to match the test in Domain::ownsVenue.
    if (isVirtualVenue(enc.venue_id))
      exchange.hostVirtualVenue(enc.venue_id, enc.host_id);
  }
}

}  // namespace encounters
}  // namespace june
