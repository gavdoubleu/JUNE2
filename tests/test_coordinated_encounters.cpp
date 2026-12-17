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
// SECTION 12: the daily agenda: dedup, order and split by slot
// =============================================================================

#include "simulation/encounters/daily_agenda.h"

namespace {
constexpr uint64_t kAgendaSeed = 42;

CoordinatedEncounter agendaEncounter(PersonId host, uint8_t type, int slot,
                                     std::vector<PersonId> participants) {
  CoordinatedEncounter enc{};
  enc.host_id = host;
  enc.encounter_type_id = type;
  enc.slot = slot;
  enc.participants = std::move(participants);
  return enc;
}

std::vector<uint64_t> agendaKeys(
    const std::vector<CoordinatedEncounter>& encounters) {
  std::vector<uint64_t> keys;
  for (const auto& e : encounters) keys.push_back(encounterKey(e));
  return keys;
}

std::vector<uint64_t> inClashOrder(std::vector<uint64_t> keys) {
  std::sort(keys.begin(), keys.end(), EncounterClashOrder{kAgendaSeed});
  return keys;
}
}  // namespace

TEST_CASE("Daily agenda orders each slot in clash order") {
  // Arrival order does not matter: under MPI the remote encounters are
  // appended after the local ones.
  std::vector<CoordinatedEncounter> encounters = {
      agendaEncounter(1, 0, 0, {1, 2}), agendaEncounter(7, 0, 0, {3, 7}),
      agendaEncounter(4, 0, 0, {4, 5}), agendaEncounter(4, 1, 0, {4, 6}),
      agendaEncounter(9, 0, 2, {8, 9}), agendaEncounter(6, 0, 2, {6, 10}),
  };
  const auto agenda =
      june::encounters::DailyAgenda::build(encounters, kAgendaSeed);
  std::reverse(encounters.begin(), encounters.end());
  const auto reversed =
      june::encounters::DailyAgenda::build(encounters, kAgendaSeed);

  const std::vector<uint64_t> slot0 =
      inClashOrder({encounterKey(1, 0, 0), encounterKey(7, 0, 0),
                    encounterKey(4, 0, 0), encounterKey(4, 0, 1)});
  const std::vector<uint64_t> slot2 =
      inClashOrder({encounterKey(9, 2, 0), encounterKey(6, 2, 0)});
  CHECK(agendaKeys(agenda.slot(0)) == slot0);
  CHECK(agendaKeys(reversed.slot(0)) == slot0);
  CHECK(agenda.slot(1).empty());
  CHECK(agendaKeys(agenda.slot(2)) == slot2);
  CHECK(agendaKeys(reversed.slot(2)) == slot2);
  CHECK(agenda.slot(3).empty());
  CHECK(agenda.slot(-1).empty());
  CHECK(agenda.size() == 6);
}

TEST_CASE(
    "Daily agenda keeps the first in clash order of encounters with one "
    "participant list in one slot") {
  // A mutual pair: A->B and B->A both accepted in slot 1. Only the first in
  // clash order survives; the same pair in another slot, or a different list
  // in the same slot, is a different encounter.
  const auto agenda = june::encounters::DailyAgenda::build(
      {
          agendaEncounter(2, 0, 1, {1, 2}),
          agendaEncounter(1, 0, 1, {1, 2}),
          agendaEncounter(1, 0, 0, {1, 2}),
          agendaEncounter(1, 1, 1, {1, 2, 3}),
      },
      kAgendaSeed);
  const uint64_t mutual_kept =
      inClashOrder({encounterKey(2, 1, 0), encounterKey(1, 1, 0)}).front();
  CHECK(agendaKeys(agenda.slot(0)) == std::vector{encounterKey(1, 0, 0)});
  CHECK(agendaKeys(agenda.slot(1)) ==
        inClashOrder({mutual_kept, encounterKey(1, 1, 1)}));
  CHECK(agenda.size() == 3);
}

TEST_CASE("An empty daily agenda has no encounters in any slot") {
  const june::encounters::DailyAgenda agenda;
  CHECK(agenda.slot(0).empty());
  CHECK(agenda.size() == 0);
  CHECK(june::encounters::DailyAgenda::build({}, kAgendaSeed).size() == 0);
}

// The daily summary counts each record under its encounter type id. A def is
// printed with its type's counts, so two defs of one type print the same
// block, and records of a type no def has still count in the totals.
TEST_CASE("Encounter daily stats count by type id and print the summary") {
  EncounterDailyStats stats;
  stats.reset(2);

  EncounterProposal prop{};
  prop.encounter_type_id = 3;
  std::vector<EncounterProposal> props(5, prop);
  props[4].encounter_type_id = 9;
  stats.countProposals(props);

  EncounterReply reply{};
  reply.encounter_type_id = 3;
  std::vector<EncounterReply> replies(4, reply);
  replies[0].status = ReplyStatus::ACCEPTED;
  replies[1].status = ReplyStatus::ACCEPTED;
  replies[2].status = ReplyStatus::REJECTED_DECLINED;
  replies[3].status = ReplyStatus::REJECTED_DEAD;
  stats.countReplies(replies);

  CoordinatedEncounter enc{};
  enc.encounter_type_id = 3;
  enc.participants = {1, 2, 3};
  std::vector<CoordinatedEncounter> finalized(2, enc);
  finalized[1].encounter_type_id = 9;
  finalized[1].participants = {4, 5};
  stats.countFinalized(finalized);

  stats.countGroupRoll(0, 0.25, true);
  stats.countGroupRoll(0, 0.5, false);
  stats.countGroupEmit(0);

  CHECK(stats.byType(3)[EncounterDailyStats::kProposals] == 4);
  CHECK(stats.byType(3)[EncounterDailyStats::kAccepted] == 2);
  CHECK(stats.byType(9)[EncounterDailyStats::kParticipants] == 2);
  CHECK(stats.group(0).budget_hits == 1);

  // One block per type, in plan order, counted under its own id.
  std::vector<EncounterType> types(3);
  types[0].name = "a";
  types[0].type_id = 3;
  types[1].name = "b";
  types[1].type_id = 5;
  types[2].name = "c";
  types[2].type_id = 7;
  const EncounterPlan plan(types, {{"g0", false, 0}, {"g1", false, 0}});
  const std::string empty_block =
      "        Proposals:  0\n"
      "        Accepted:   0 / 0 (0.0%)\n"
      "        Finalized:  0 encounters, 0 participants\n";

  const std::string type_3_block =
      "        Proposals:  4\n"
      "        Accepted:   2 / 4 (50.0%)\n"
      "        Rej(declined):  1\n"
      "        Rej(dead):      1\n"
      "        Finalized:  1 encounters, 3 participants\n";
  const std::string expected =
      "\n      ========== [ENCOUNTER DAILY SUMMARY] Day 4 ==========\n"
      "      Total proposals: 5  Total finalized: 2\n"
      "      --- a ---\n" +
      type_3_block + "      --- b ---\n" + empty_block + "      --- c ---\n" +
      empty_block +
      "      --- frequency_groups (budget rolls) ---\n"
      "        [g0] persons=2 avg_daily_p=0.3750 hits=1 (50.0%) emitted=1 "
      "(100.0% of hits)\n"
      "        [g1] persons=0 avg_daily_p=0.0000 hits=0 (0.0%) emitted=0 "
      "(0.0% of hits)\n"
      "      ==================================================\n";

  std::ostringstream out;
  stats.reduceAndPrint(4, plan, true, out);
  CHECK(out.str() == expected);

  std::ostringstream silent;
  stats.reduceAndPrint(4, plan, false, silent);
  CHECK(silent.str().empty());

  stats.reset(2);
  CHECK(stats.byType(3)[EncounterDailyStats::kProposals] == 0);
  CHECK(stats.group(0).persons_evaluated == 0);
}
