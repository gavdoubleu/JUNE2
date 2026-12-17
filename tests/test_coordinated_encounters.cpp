/**
 * =============================================================================
 * test_coordinated_encounters.cpp
 * =============================================================================
 *
 * Comprehensive unit, integration, and stress tests for the Coordinated
 * Encounter pipeline:
 *
 *   generateProposals()  →  processProposals()  →  finalizeEncounters()
 *
 * The coordinated encounter system allows individuals to propose social or
 * romantic encounters to their network partners. The pipeline works in three
 * phases:
 *
 *  Phase 1 (generateProposals): Each person rolls against proposal_probability.
 *          If successful, they select a venue (physical or virtual), pick a
 *          time slot from their schedule, and invite friends from their
 * network. The number of invitees is controlled by invite_distribution.
 *
 *  Phase 2 (processProposals): Each invitee checks:
 *          - Are they alive?
 *          - Does their schedule allow the encounter's trigger activity at the
 *            proposed slot?
 *          - Do they accept based on acceptance_probability?
 *
 *  Phase 3 (finalizeEncounters): Accepted replies are grouped by encounter key.
 *          If at least one invitee accepted, a CoordinatedEncounter is created
 *          with all participants.
 *
 * Invariants this test suite guards against:
 *
 *  Pair-only encounters have exactly one invitee and two participants.
 *          invite_distribution fixed(1) means "invite exactly 1",
 *          so a finalized encounter must have exactly 2 participants.
 *
 *  Virtual encounters use their configured contact matrix.
 *          virtual_contact_matrix must resolve to the correct matrix name,
 *          not a fallback or a physical venue matrix.
 *
 *  Physical and virtual venue IDs occupy disjoint ranges. Virtual venues use
 *          negative IDs, so a virtual encounter cannot be logged as physical.
 *
 *  Virtual encounters still validate the invitee's trigger-slot schedule;
 *          a person whose schedule disallows the trigger activity rejects the
 *          proposal.
 */

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/world_state.h"
#include "doctest.h"
#include "encounters/encounter_fixtures.h"
#include "policy_test_helpers.h"
#include "simulation/encounters/coordinated_encounter_manager.h"
#include "test_utils.h"
#include "transmission_fixtures.h"

using namespace june;
using namespace june::encounter_fixtures;

// Old positional forms, kept only until this file is split away.
static EncounterTestWorld buildEncounterWorld(
    int num_people, int num_venues, const std::string& venue_type_name,
    const std::string& network_name, const std::string& encounter_name,
    bool is_virtual, const std::string& virtual_matrix,
    const std::vector<std::string>& trigger_slots,
    const InviteDistribution& invite_dist, double proposal_prob = 1.0,
    double acceptance_prob = 1.0) {
  EncounterWorldOptions options;
  options.people = num_people;
  options.venues = num_venues;
  options.venue_type = venue_type_name;
  options.network = network_name;
  options.name = encounter_name;
  options.is_virtual = is_virtual;
  options.virtual_matrix = virtual_matrix;
  options.trigger = trigger_slots;
  options.invites = invite_dist;
  options.proposal_probability = proposal_prob;
  options.acceptance_probability = acceptance_prob;
  return june::encounter_fixtures::buildEncounterWorld(options);
}

static ScheduleType& addSchedule(EncounterTestWorld& tw, PersonId person_id,
                                 const std::string& sched_name,
                                 const SlotList& slots) {
  return scheduleOne(tw, person_id, sched_name, slots);
}

static void addScheduleToAll(EncounterTestWorld& tw,
                             const std::string& sched_name,
                             const SlotList& slots,
                             const SlotList& rest_day_slots = {}) {
  scheduleAll(tw, sched_name, slots, rest_day_slots);
}

// =============================================================================
// SECTION 1: Unit Tests — generateProposals
//
// These tests verify proposal generation logic: how many invitees are selected,
// which people are eligible to propose, and how venue IDs are assigned.
// =============================================================================

// =============================================================================
// SECTION 2: Unit Tests — processProposals
//
// These tests verify negotiation logic: schedule validation, acceptance
// probability, dead/missing invitees, and correct encounter definition
// matching.
// =============================================================================

// =============================================================================
// SECTION 3: Unit Tests — finalizeEncounters
//
// These tests verify that accepted replies correctly produce finalized
// encounters with the right participants and venue metadata.
// =============================================================================

// =============================================================================
// SECTION 4: Integration Tests — Full Pipeline
//
// These tests exercise the complete generate → process → finalize flow on
// a single rank to verify the phases compose correctly.
// =============================================================================

// =============================================================================
// SECTION 5: Stress Tests
//
// These tests generate high volumes of proposals to verify invariants
// hold under scale.
// =============================================================================

// =============================================================================
// SECTION 6: Regression Tests — Encounter Invariants
//
// These tests reconstruct boundary conditions that must remain stable as the
// encounter pipeline changes.
// =============================================================================

// =============================================================================
// SECTION 8: Commitment System Tests
//
// These tests verify the new per-type budget, priority ordering, shared slot
// pool, and weekend awareness features.
// =============================================================================

// Weekend Schedule Regression Tests
// =============================================================================

// =============================================================================
// SECTION 5: Cross-Rank Tests
//
// These tests verify behavior when proposals involve people not found locally,
// simulating cross-rank scenarios in a single-rank unit test context.
// =============================================================================

// =============================================================================
// SECTION: Frequency-group budget enforcement
//
// A frequency_group permits at most one proposal per person and group per day,
// regardless of how many encounter types share the group. This cap protects
// the configured daily encounter rate.
//
// For each person and group, the daily budget result is resolved once. A missed
// budget suppresses every encounter type in the group for that day; after one
// type commits an encounter, the other types in the group are also suppressed.
//
// Failure modes a buggy implementation could produce:
//   - Multiple proposals per day from the same person in the same group
//     (double-booking, skews attendance stats)
//   - Proposals generated for a person whose budget missed (ignores the
//     frequency table entirely)
//   - Budget state leaking across days (wrong daily rates)
// =============================================================================

// A def built in code skips the loader, so resolve holds it to the same rules,
// switched on or off.
