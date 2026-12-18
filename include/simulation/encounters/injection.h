#pragma once

#include <vector>

#include "core/types.h"
#include "core/world_state.h"
#include "simulation/encounters/coordinated_encounter_types.h"
#include "simulation/encounters/eligibility.h"
#include "simulation/encounters/encounter_exchange.h"

// Pass 2 of coordinated-encounter injection: puts the people of the
// encounters that go ahead at their encounter. Exposed here (rather than kept
// private to simulator_encounters.cpp) so the encounter tests drive it with a
// fake EncounterExchange.
namespace june {
namespace encounters {

// For each encounter of the slot whose eligible count on every rank meets its
// min_required (whether or not any local person is eligible):
// - stamps venue_id, encounter_type_id and the host's subset (if any) onto
//   each local eligible person;
// - starts the type's visit hop, if it has one;
// - for a virtual venue, tells the exchange the host's rank owns it, so the
//   visitor exchange routes participants from other ranks there.
// An encounter below its threshold changes nothing.
void injectGoingAhead(const std::vector<EncounterEligibility>& slot_encounters,
                      const std::vector<CoordinatedEncounter>& slot_agenda,
                      const GlobalEligibility& global,
                      const EncounterPlan& plan, WorldState& world,
                      std::vector<PersonLocation>& locations,
                      EncounterExchange& exchange);

}  // namespace encounters
}  // namespace june
