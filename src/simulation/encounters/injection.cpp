// Pass 2 of coordinated-encounter injection: see injection.h.
#include "simulation/encounters/injection.h"

#include "simulation/encounters/visit_hop.h"

namespace june {
namespace encounters {

void injectGoingAhead(const std::vector<EncounterEligibility>& slot_encounters,
                      const GlobalEligibility& global, WorldState& world,
                      std::vector<PersonLocation>& locations,
                      EncounterExchange& exchange) {
  for (const auto& ee : slot_encounters) {
    const auto& enc = *ee.encounter;

    // Use global eligible count if available (MPI mode with remote
    // participants); otherwise use local count (serial or all-local).
    // No local-eligible guard: the host's rank must host a virtual venue
    // that goes ahead even when none of its own people can attend.
    const int total_eligible = eligibleCountOnEveryRank(ee, global);

    if (total_eligible < ee.type->min_attendees) continue;

    for (size_t array_idx : ee.eligible_indices) {
      locations[array_idx].venue_id = enc.venue_id;
      locations[array_idx].encounter_type_id = enc.encounter_type_id;
      // Copy the host's subset so every participant is binned in the host's
      // subgroup rather than using the scheduled venue's subset. Virtual
      // venues have no subset and retain -1.
      if (enc.host_subset_index >= 0)
        locations[array_idx].subset_index = enc.host_subset_index;
    }
    if (ee.type->visit_hop)
      startVisit(*ee.type->visit_hop, enc.host_id, ee.eligible_indices, world,
                 locations);

    // isVirtualVenue, to match the test in Domain::ownsVenue.
    if (isVirtualVenue(enc.venue_id))
      exchange.hostVirtualVenue(enc.venue_id, enc.host_id);
  }
}

}  // namespace encounters
}  // namespace june
