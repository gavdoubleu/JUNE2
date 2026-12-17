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

TEST_CASE(
    "2a2. a virtual encounter whose contact matrix exists only per mode "
    "resolves to that matrix's id") {
  auto tw = buildEncounterWorld(
      2, 0, "pub", "friendships", "romantic_encounters", true,
      "romantic_encounter", {"leisure"},
      InviteDistribution{DistributionType::FIXED, 1.0, 0.5, 1}, 1.0, 1.0);
  addScheduleToAll(tw, "open", {{"all_day", {"leisure", "residence"}}});

  tw.config.contact_matrices.matrices.erase("romantic_encounter");
  tw.config.contact_matrices
      .mode_matrices["romantic_encounter"]["respiratory"] = ContactMatrix();
  tw.config.contact_matrices
      .mode_matrices["romantic_encounter"]["physical_contact"] =
      ContactMatrix();
  // The world builder already resolved once against a flat matrix of this
  // name; resolving again rebuilds the plan, so the id below can only come
  // from resolving the per-mode matrix.
  tw.config.resolve(tw.world);

  const auto& type = tw.config.coordinated_encounters.plan().types().front();
  const auto& ids = tw.config.contact_matrices.matrix_name_to_id;
  REQUIRE(ids.count("romantic_encounter") == 1);
  CHECK(type.virtual_matrix_id == ids.at("romantic_encounter"));
  REQUIRE(type.virtual_matrix_id != kUnknownVenueTypeId);

  resolveEncounters(tw);
  CoordinatedEncounterManager cem(tw.world, tw.config, 0);
  std::vector<EncounterProposal> proposals;
  Steps::generateProposals(cem, 0, proposals, 0);
  INFO("generated proposals: " << proposals.size());
  REQUIRE(proposals.size() > 0);

  std::vector<EncounterReply> replies;
  Steps::processProposals(cem, proposals, proposals, replies, 0);
  INFO("accepted proposals: " << std::count_if(replies.begin(), replies.end(),
                                               [](const auto& reply) {
                                                 return reply.status ==
                                                        ReplyStatus::ACCEPTED;
                                               })
                              << " / " << replies.size());
  CHECK(std::count_if(replies.begin(), replies.end(), [](const auto& reply) {
          return reply.status == ReplyStatus::ACCEPTED;
        }) > 0);
}

TEST_CASE(
    "2a3. a virtual encounter naming no contact matrix is a config error") {
  auto tw = buildEncounterWorld(
      2, 0, "pub", "friendships", "romantic_encounters", true,
      "romantic_encounter", {"leisure"},
      InviteDistribution{DistributionType::FIXED, 1.0, 0.5, 1}, 1.0, 1.0);
  tw.config.contact_matrices.matrices.erase("romantic_encounter");
  tw.config.contact_matrices.mode_matrices.erase("romantic_encounter");

  bool threw = false;
  try {
    tw.config.resolve(tw.world);
  } catch (const std::runtime_error& error) {
    threw = true;
    const std::string message = error.what();
    CHECK(message.find("virtual_contact_matrix") != std::string::npos);
    CHECK(message.find("romantic_encounter") != std::string::npos);
  }
  CHECK(threw);
}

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

TEST_CASE(
    "freq_group — a row filter the world cannot answer is a config error") {
  auto tw = buildEncounterWorld(
      2, 0, "pub", "friendships", "romantic_encounters", true,
      "romantic_encounter", {"leisure"},
      InviteDistribution{DistributionType::FIXED, 1.0, 0.5, 1}, 1.0, 1.0);
  installFrequencyGroup(tw, "G", 1.0);

  SelectionCriterion unknown;
  unknown.property_path = "properties.no_such_property";
  unknown.operator_type = "==";
  unknown.value = std::string("x");
  tw.config.coordinated_encounters.frequency_groups["G"].rows[0].criteria = {
      unknown};

  CHECK_THROWS_AS(tw.config.resolve(tw.world), std::runtime_error);
}

TEST_CASE(
    "freq_group — a row filter that changes with the day is a config error") {
  // A person's matching row is worked out once and kept, so a filter on
  // days_since_recovery would stay as it was on the first day.
  auto tw = buildEncounterWorld(
      2, 0, "pub", "friendships", "romantic_encounters", true,
      "romantic_encounter", {"leisure"},
      InviteDistribution{DistributionType::FIXED, 1.0, 0.5, 1}, 1.0, 1.0);
  installFrequencyGroup(tw, "G", 1.0);

  SelectionCriterion recovered;
  recovered.property_path = "days_since_recovery";
  recovered.operator_type = "<";
  recovered.value = 30;
  tw.config.coordinated_encounters.frequency_groups["G"].rows[0].criteria = {
      recovered};

  CHECK_THROWS_AS(tw.config.resolve(tw.world), std::runtime_error);
}

TEST_CASE("freq_group — naming an undeclared group is a config error") {
  // Undeclared, the group would roll no budget and the encounter would never
  // propose, with nothing reported.
  auto tw = buildEncounterWorld(
      4, 1, "pub", "friendships", "social", false, "", {"leisure"},
      InviteDistribution{DistributionType::FIXED, 1.0, 0.5, 1}, 1.0, 1.0);
  tw.config.coordinated_encounters.encounters[0].frequency_group = "missing";
  CHECK_THROWS_AS(tw.config.resolve(tw.world), std::runtime_error);
}

// A def built in code skips the loader, so resolve holds it to the same rules,
// switched on or off.
TEST_CASE("A def built in code meets the same rules as a loaded one") {
  auto tw = buildEncounterWorld(
      4, 1, "pub", "friendships", "social", false, "", {"leisure"},
      InviteDistribution{DistributionType::FIXED, 1.0, 0.5, 1}, 1.0, 1.0);
  auto& ce = tw.config.coordinated_encounters;
  auto& def = ce.encounters[0];
  auto refuses = [&](const char* fragment) {
    for (bool enabled : {true, false}) {
      INFO("enabled=" << enabled);
      ce.enabled = enabled;
      CHECK_THROWS_WITH_AS(tw.config.resolve(tw.world),
                           doctest::Contains(fragment), std::runtime_error);
    }
  };

  SUBCASE("no rate source") {
    def.proposal_probability.reset();
    refuses("missing rate source");
  }
  SUBCASE("two rate sources") {
    def.rate_from_participation = true;
    refuses("more than one rate source");
  }
  SUBCASE("participation with two triggers") {
    def.proposal_probability.reset();
    def.rate_from_participation = true;
    def.trigger_slots = {"leisure", "residence"};
    refuses("exactly one trigger_slots entry");
  }
  SUBCASE("an out-of-range daily_max_distribution") {
    def.daily_max_distribution.count = -1;
    refuses("count must be 0 or more");
  }
  SUBCASE("an out-of-range invite_distribution") {
    def.invite_distribution = {DistributionType::BINOMIAL, 1.0, 1.5, 1};
    refuses("p must be in [0, 1]");
  }
}

TEST_CASE("Encounter type ids — one def owns each, enabled or not") {
  auto tw = buildEncounterWorld(
      4, 1, "pub", "friendships", "social", false, "", {"leisure"},
      InviteDistribution{DistributionType::FIXED, 1.0, 0.5, 1}, 1.0, 1.0);
  auto& ce = tw.config.coordinated_encounters;

  SUBCASE("two defs with one name: refused, naming it") {
    ce.encounters.push_back(ce.encounters[0]);
    try {
      tw.config.resolve(tw.world);
      FAIL("resolve accepted two defs sharing a name");
    } catch (const std::runtime_error& error) {
      const std::string message = error.what();
      CHECK(message.find("'social'") != std::string::npos);
      CHECK(message.find("duplicate coordinated encounter name") !=
            std::string::npos);
    }
  }
  SUBCASE("a disabled def keeps its type id but stays out of the plan") {
    CoordinatedEncounterDef off = ce.encounters[0];
    off.name = "social_off";
    off.enabled = false;
    ce.encounters.push_back(off);
    tw.config.resolve(tw.world);
    const int off_id = tw.world.getEncounterTypeIndex("social_off");
    REQUIRE(off_id >= 0);
    CHECK(off_id != ce.plan().types()[0].type_id);
    REQUIRE(ce.plan().types().size() == 1);
    CHECK(ce.plan().find(static_cast<uint8_t>(off_id)) == nullptr);
  }
  SUBCASE("a disabled def's hop schedule still counts as a visit") {
    // A resumed checkpoint may hold someone mid-trip on it.
    ScheduleType hop;
    hop.name = "sleepover";
    hop.is_temporary = true;
    hop.flat_slots = {TimeSlot{}};
    ScheduleConfig schedule;
    schedule.schedule_types = {hop};
    CoordinatedEncounterDef off = ce.encounters[0];
    off.name = "social_off";
    off.enabled = false;
    off.hop_schedule = "sleepover";
    ce.encounters.push_back(off);
    ce.resolve(tw.world, tw.config.contact_matrices, schedule);
    CHECK(ce.plan().find(static_cast<uint8_t>(
              tw.world.getEncounterTypeIndex("social_off"))) == nullptr);
    CHECK(ce.plan().isVisitSchedule(0));
  }
  SUBCASE("resolving again gives the same table") {
    const uint8_t type_id = ce.plan().types()[0].type_id;
    tw.config.resolve(tw.world);
    REQUIRE(ce.plan().find(type_id) != nullptr);
    CHECK(ce.plan().find(type_id)->name == "social");
    CHECK(ce.plan().types()[0].trigger_activity_indices.size() == 1);
  }
  SUBCASE("an id no def has gives nothing") {
    CHECK(ce.plan().find(200) == nullptr);
  }
}

TEST_CASE("freq_group — a match past row 65535 still sets the rate") {
  // Groups keyed on a fine geography have many rows; the remembered row
  // number must not wrap or cap.
  auto tw = buildEncounterWorld(
      4, 1, "pub", "friendships", "type_a", false, "", {"leisure"},
      InviteDistribution{DistributionType::FIXED, 1.0, 0.5, 1},
      /*proposal_prob=*/1.0, /*acceptance_prob=*/1.0);
  addScheduleToAll(tw, "open", {{"all_day", {"leisure", "residence"}}});
  tw.config.coordinated_encounters.encounters[0].frequency_group = "G";
  tw.config.coordinated_encounters.encounters[0].proposal_probability.reset();
  installFrequencyGroup(tw, "G", /*daily_p=*/1.0);

  SelectionCriterion nobody;
  nobody.property_path = "age";
  nobody.operator_type = ">=";
  nobody.value = 1000;
  auto& rows = tw.config.coordinated_encounters.frequency_groups["G"].rows;
  const FrequencyRow everyone = rows[0];
  FrequencyRow unmatched;
  unmatched.criteria = {nobody};
  unmatched.daily_probability = 0.0;
  rows.assign(70000, unmatched);
  rows.push_back(everyone);
  tw.config.resolve(tw.world);

  resolveEncounters(tw);
  CoordinatedEncounterManager cem(tw.world, tw.config, 0);
  std::vector<EncounterProposal> proposals;
  Steps::generateProposals(cem, 0, proposals, 0);
  CHECK_FALSE(proposals.empty());
}

TEST_CASE(
    "freq_group — two encounter types sharing one group cap at ONE proposal "
    "per person per day") {
  // Two encounter types, both tagged frequency_group="G", daily_p=1.0
  // (always hit). Without the budget cap each host would propose for both
  // types → 2 proposals. Cap must limit to exactly 1 per host.
  auto tw = buildEncounterWorld(
      4, 1, "pub", "friendships", "type_a", false, "", {"leisure"},
      InviteDistribution{DistributionType::FIXED, 1.0, 0.5, 1},
      /*proposal_prob=*/1.0, /*acceptance_prob=*/1.0);
  addScheduleToAll(tw, "open", {{"all_day", {"leisure", "residence"}}});

  // Register a second encounter type in the same group. Both referene
  // frequency_group "G" so they share one budget.
  tw.world.encounter_type_names.push_back("type_b");

  auto& enc_a = tw.config.coordinated_encounters.encounters[0];
  enc_a.frequency_group = "G";
  enc_a.proposal_probability.reset();

  CoordinatedEncounterDef enc_b = enc_a;
  enc_b.name = "type_b";
  enc_b.frequency_group = "G";
  tw.config.coordinated_encounters.encounters.push_back(enc_b);

  installFrequencyGroup(tw, "G", /*daily_p=*/1.0);
  tw.config.resolve(tw.world);

  resolveEncounters(tw);
  CoordinatedEncounterManager cem(tw.world, tw.config, 0);
  std::vector<EncounterProposal> proposals;
  Steps::generateProposals(cem, 0, proposals, 0);

  // Count proposals per host.
  std::map<PersonId, int> proposals_per_host;
  for (const auto& p : proposals) proposals_per_host[p.host_id]++;

  REQUIRE(proposals.size() > 0);
  for (const auto& [host, count] : proposals_per_host) {
    INFO("Host " << host << " made " << count << " proposals");
    CHECK(count == 1);
  }
}

TEST_CASE("freq_group — daily_probability == 0 produces ZERO proposals") {
  // The csv group's daily rate is the encounter's rate source. daily_p=0
  // means budget-miss for everyone, so no proposals of any type in that
  // group.
  auto tw = buildEncounterWorld(
      4, 1, "pub", "friendships", "type_a", false, "", {"leisure"},
      InviteDistribution{DistributionType::FIXED, 1.0, 0.5, 1},
      /*proposal_prob=*/1.0, /*acceptance_prob=*/1.0);
  addScheduleToAll(tw, "open", {{"all_day", {"leisure", "residence"}}});

  auto& enc_a = tw.config.coordinated_encounters.encounters[0];
  enc_a.frequency_group = "G";
  enc_a.proposal_probability.reset();
  installFrequencyGroup(tw, "G", /*daily_p=*/0.0);
  tw.config.resolve(tw.world);

  resolveEncounters(tw);
  CoordinatedEncounterManager cem(tw.world, tw.config, 0);
  std::vector<EncounterProposal> proposals;
  Steps::generateProposals(cem, 0, proposals, 0);

  CHECK(proposals.empty());
}

TEST_CASE(
    "freq_group — budget resets across days: same person can propose on day "
    "1 and day 2") {
  // Run day 0, record proposals. Call resetDaily. Run day 1. Expect each
  // host to appear in both days' proposal sets.
  auto tw = buildEncounterWorld(
      4, 1, "pub", "friendships", "type_a", false, "", {"leisure"},
      InviteDistribution{DistributionType::FIXED, 1.0, 0.5, 1},
      /*proposal_prob=*/1.0, /*acceptance_prob=*/1.0);
  addScheduleToAll(tw, "open", {{"all_day", {"leisure", "residence"}}});

  auto& enc_a = tw.config.coordinated_encounters.encounters[0];
  enc_a.frequency_group = "G";
  enc_a.proposal_probability.reset();
  installFrequencyGroup(tw, "G", /*daily_p=*/1.0);
  tw.config.resolve(tw.world);

  resolveEncounters(tw);
  CoordinatedEncounterManager cem(tw.world, tw.config, 0);
  std::vector<EncounterProposal> day0, day1;

  Steps::generateProposals(cem, /*current_day=*/0, day0, 0);
  Steps::resetDaily(cem);
  Steps::generateProposals(cem, /*current_day=*/1, day1, 0);

  std::set<PersonId> hosts_day0, hosts_day1;
  for (const auto& p : day0) hosts_day0.insert(p.host_id);
  for (const auto& p : day1) hosts_day1.insert(p.host_id);

  REQUIRE(!hosts_day0.empty());
  REQUIRE(!hosts_day1.empty());
  // After resetDaily, budgets must be independent — the day-1 host set
  // should overlap with day-0 (most people are eligible both days).
  // Without reset, the committed-set would block everyone and day 1 would
  // be empty.
  int overlap = 0;
  for (PersonId h : hosts_day0)
    if (hosts_day1.count(h)) ++overlap;
  CHECK(overlap > 0);
}

// =============================================================================
// SECTION: Slot commitment — host-side + invitee-side + day reset
//
// Existing coverage:
//   8d — invitee rejects 2nd proposal for a committed slot.
//
// These tests extend coverage to host-side slot consumption (a host that has
// used slot S for type_a must not pick slot S again for type_b in the same
// day) and to resetDaily semantics.
// =============================================================================

TEST_CASE(
    "freq_group — encounter types NOT in the same group don't share budget") {
  // A person in group G can still propose encounters whose frequency_group
  // is UNSET (they use proposal_probability instead). The cap is per-group,
  // not per-person. The test needs TWO schedule slots so slot-exhaustion
  // doesn't confound the result (each generated proposal consumes a slot,
  // independently of the frequency-group cap).
  auto tw = buildEncounterWorld(
      4, 1, "pub", "friendships", "type_a", false, "", {"leisure"},
      InviteDistribution{DistributionType::FIXED, 1.0, 0.5, 1},
      /*proposal_prob=*/1.0, /*acceptance_prob=*/1.0);
  addScheduleToAll(tw, "open",
                   {{"slot_a", {"leisure", "residence"}},
                    {"slot_b", {"leisure", "residence"}}});

  tw.world.encounter_type_names.push_back("type_b");
  auto& enc_a = tw.config.coordinated_encounters.encounters[0];
  enc_a.frequency_group = "G";
  enc_a.proposal_probability.reset();

  CoordinatedEncounterDef enc_b = enc_a;
  enc_b.name = "type_b";
  enc_b.frequency_group = std::nullopt;  // not in any frequency group
  enc_b.proposal_probability = 1.0;
  tw.config.coordinated_encounters.encounters.push_back(enc_b);

  installFrequencyGroup(tw, "G", /*daily_p=*/1.0);
  tw.config.resolve(tw.world);

  resolveEncounters(tw);
  CoordinatedEncounterManager cem(tw.world, tw.config, 0);
  std::vector<EncounterProposal> proposals;
  Steps::generateProposals(cem, 0, proposals, 0);

  // Each host should generate one "type_a" (gated by freq group) AND one
  // "type_b" (gated by proposal_probability). Host-proposal count per host
  // depends on slot availability, but type_a and type_b are independent
  // gates, so the same host can appear in both.
  std::map<PersonId, std::set<uint8_t>> types_per_host;
  for (const auto& p : proposals) {
    types_per_host[p.host_id].insert(p.encounter_type_id);
  }
  bool any_host_has_both = false;
  for (const auto& [host, types] : types_per_host) {
    if (types.size() >= 2) any_host_has_both = true;
  }
  CHECK(any_host_has_both);
}

// =============================================================================
// SECTION 10: rate_source: participation
//
// The host's schedule sets the proposal rate: participation[day_type][trigger],
// rolled once per (host, day, encounter) on a stream keyed by the encounter's
// name. Valid slots, daily_max_distribution and the slot loop are unchanged,
// so more valid slots do not mean more chances.
// =============================================================================

namespace {

// Test world activities: residence 0, work 1, leisure 2.
// Test day types: workday 0, rest_day 1.

ScheduleType makeLeisureSchedule(const std::string& name, int slots_per_day,
                                 double workday_rate, double rest_day_rate) {
  ScheduleType sched;
  sched.name = name;
  for (const char* day_type : {"workday", "rest_day"}) {
    for (int slot_idx = 0; slot_idx < slots_per_day; ++slot_idx) {
      TimeSlot ts;
      ts.name = "slot_" + std::to_string(slot_idx);
      ts.start = "00:00";
      ts.end = "23:59";
      ts.allowed_activities = {"leisure", "residence"};
      sched.slots_by_day_type[day_type].push_back(ts);
    }
  }
  sched.participation_by_day_type_id = {{0.0, 0.0, workday_rate},
                                        {0.0, 0.0, rest_day_rate}};
  return sched;
}

// Gives person i schedule schedule_of(i).
void assignSchedules(EncounterTestWorld& tw,
                     const std::vector<ScheduleType>& schedules,
                     const std::function<size_t(PersonId)>& schedule_of) {
  tw.schedule_storage.clear();
  for (const auto& sched : schedules) tw.schedule_storage.push_back(sched);
  for (auto& person : tw.world.people) {
    person.cached_schedule_type_ = &tw.schedule_storage[schedule_of(person.id)];
  }
  resolveTestWorld(tw);
}

EncounterTestWorld buildParticipationWorld(int num_people) {
  auto tw = buildEncounterWorld(
      num_people, 1, "pub", "friendships", "social", false, "", {"leisure"},
      InviteDistribution{DistributionType::FIXED, 1.0, 0.5, 1},
      /*proposal_prob=*/1.0, /*acceptance_prob=*/1.0);
  auto& def = tw.config.coordinated_encounters.encounters[0];
  def.proposal_probability.reset();
  def.rate_from_participation = true;
  tw.config.resolve(tw.world);
  return tw;
}

std::set<PersonId> hostsOnDay(const EncounterTestWorld& tw, int day,
                              int day_type_idx) {
  CoordinatedEncounterManager cem(tw.world, tw.config, 0);
  std::vector<EncounterProposal> proposals;
  Steps::generateProposals(cem, day, proposals, day_type_idx);
  std::set<PersonId> hosts;
  for (const auto& p : proposals) hosts.insert(p.host_id);
  return hosts;
}

}  // namespace

TEST_CASE("10a. participation rate 1 proposes, rate 0 does not") {
  auto tw = buildParticipationWorld(4);
  assignSchedules(tw,
                  {makeLeisureSchedule("on", 1, 1.0, 1.0),
                   makeLeisureSchedule("off", 1, 0.0, 0.0)},
                  [](PersonId id) { return id < 2 ? 0u : 1u; });

  const auto hosts = hostsOnDay(tw, 0, 0);
  CHECK(hosts == std::set<PersonId>{0, 1});
}

TEST_CASE("10b. the rate is read from today's day type") {
  auto tw = buildParticipationWorld(4);
  assignSchedules(tw, {makeLeisureSchedule("weekend", 1, 0.0, 1.0)},
                  [](PersonId) { return 0u; });

  CHECK(hostsOnDay(tw, 0, /*workday*/ 0).empty());
  CHECK(hostsOnDay(tw, 0, /*rest_day*/ 1).size() == 4);
}

TEST_CASE("10c. more valid slots do not mean more chances") {
  // Same seed, same people, rate 0.5: whether a host proposes on a day is
  // one roll, so 1 and 4 valid slots give the same hosts.
  auto one_slot = buildParticipationWorld(10);
  assignSchedules(one_slot, {makeLeisureSchedule("s", 1, 0.5, 0.5)},
                  [](PersonId) { return 0u; });
  auto four_slots = buildParticipationWorld(10);
  assignSchedules(four_slots, {makeLeisureSchedule("s", 4, 0.5, 0.5)},
                  [](PersonId) { return 0u; });

  bool any_host = false, any_idle = false;
  for (int day = 0; day < 5; ++day) {
    const auto hosts = hostsOnDay(one_slot, day, 0);
    CHECK(hosts == hostsOnDay(four_slots, day, 0));
    any_host = any_host || !hosts.empty();
    any_idle = any_idle || hosts.size() < 10;
  }
  CHECK(any_host);
  CHECK(any_idle);
}

TEST_CASE(
    "10d. merchant scenario: each schedule and day type sets its own rate") {
  // Merchants and standard workers are told apart only by schedule, as in
  // the medieval world. Their realised host-day rates must match their own
  // participation rates per day type.
  // Under 100 people: the fixture's home venue ids (= person ids) would
  // otherwise collide with the pub's id 100.
  constexpr int kPeople = 90;
  constexpr int kDays = 200;
  auto tw = buildParticipationWorld(kPeople);
  assignSchedules(tw,
                  {makeLeisureSchedule("standard_worker", 2, 0.01, 0.05),
                   makeLeisureSchedule("merchant", 2, 0.107, 0.3)},
                  [](PersonId id) { return id % 2 == 0 ? 0u : 1u; });

  // [schedule][day_type] -> host-days
  long hits[2][2] = {{0, 0}, {0, 0}};
  for (int day = 0; day < kDays; ++day) {
    for (int day_type = 0; day_type < 2; ++day_type) {
      for (PersonId host : hostsOnDay(tw, day, day_type)) {
        hits[host % 2 == 0 ? 0 : 1][day_type]++;
      }
    }
  }
  const double rates[2][2] = {{0.01, 0.05}, {0.107, 0.3}};
  const double trials = (kPeople / 2) * kDays;
  for (int sched = 0; sched < 2; ++sched) {
    for (int day_type = 0; day_type < 2; ++day_type) {
      const double p = rates[sched][day_type];
      const double sd = std::sqrt(trials * p * (1 - p));
      INFO("schedule " << sched << " day type " << day_type);
      CHECK(std::abs(hits[sched][day_type] - trials * p) < 5 * sd);
    }
  }
}

TEST_CASE("10e. budget-only group: one shared budget, no group roll") {
  auto tw = buildParticipationWorld(4);
  tw.world.encounter_type_names.push_back("social_b");
  auto& def_a = tw.config.coordinated_encounters.encounters[0];
  def_a.frequency_group = "budget";
  CoordinatedEncounterDef def_b = def_a;
  def_b.name = "social_b";
  tw.config.coordinated_encounters.encounters.push_back(def_b);
  FrequencyGroup group;
  group.name = "budget";
  group.budget_only = true;
  tw.config.coordinated_encounters.frequency_groups["budget"] = group;

  SUBCASE("both hit: one proposal per host") {
    assignSchedules(tw, {makeLeisureSchedule("s", 2, 1.0, 1.0)},
                    [](PersonId) { return 0u; });
    resolveEncounters(tw);
    CoordinatedEncounterManager cem(tw.world, tw.config, 0);
    std::vector<EncounterProposal> proposals;
    Steps::generateProposals(cem, 0, proposals, 0);
    std::map<PersonId, int> per_host;
    for (const auto& p : proposals) per_host[p.host_id]++;
    CHECK(per_host.size() == 4);
    for (const auto& [host, count] : per_host) CHECK(count == 1);
  }

  SUBCASE("a miss claims no budget") {
    // The first member (leisure) has rate 0, so the second (work) still
    // proposes on the shared budget.
    tw.config.coordinated_encounters.encounters[1].trigger_slots = {"work"};
    ScheduleType sched = makeLeisureSchedule("s", 1, 0.0, 0.0);
    TimeSlot work_slot = sched.slots_by_day_type["workday"].front();
    work_slot.allowed_activities = {"work"};
    sched.slots_by_day_type["workday"].push_back(work_slot);
    sched.participation_by_day_type_id = {{0.0, 1.0, 0.0}, {0.0, 1.0, 0.0}};
    assignSchedules(tw, {sched}, [](PersonId) { return 0u; });
    resolveEncounters(tw);
    CoordinatedEncounterManager cem(tw.world, tw.config, 0);
    std::vector<EncounterProposal> proposals;
    Steps::generateProposals(cem, 0, proposals, 0);
    REQUIRE(proposals.size() == 4);
    for (const auto& p : proposals) {
      CHECK(p.encounter_type_id ==
            tw.config.coordinated_encounters.plan().types()[1].type_id);
    }
  }
}

TEST_CASE("10f. proposal_probability in a budget-only group still rolls") {
  auto tw = buildEncounterWorld(
      4, 1, "pub", "friendships", "social", false, "", {"leisure"},
      InviteDistribution{DistributionType::FIXED, 1.0, 0.5, 1},
      /*proposal_prob=*/0.0, /*acceptance_prob=*/1.0);
  tw.config.coordinated_encounters.encounters[0].frequency_group = "budget";
  FrequencyGroup group;
  group.name = "budget";
  group.budget_only = true;
  tw.config.coordinated_encounters.frequency_groups["budget"] = group;
  addScheduleToAll(tw, "open", {{"all_day", {"leisure", "residence"}}});

  CHECK(hostsOnDay(tw, 0, 0).empty());
}

TEST_CASE("10g. the participation roll is keyed by name, not def order") {
  auto tw = buildParticipationWorld(10);
  tw.world.encounter_type_names.push_back("other");
  CoordinatedEncounterDef other =
      tw.config.coordinated_encounters.encounters[0];
  other.name = "other";
  other.trigger_slots = {"work"};  // never valid here: proposes nothing
  assignSchedules(tw, {makeLeisureSchedule("s", 1, 0.5, 0.5)},
                  [](PersonId) { return 0u; });
  const auto alone = hostsOnDay(tw, 3, 0);

  auto& encounters = tw.config.coordinated_encounters.encounters;
  encounters.insert(encounters.begin(), other);
  tw.config.resolve(tw.world);
  CHECK(hostsOnDay(tw, 3, 0) == alone);
}

TEST_CASE("10h. a day type offering the trigger needs a participation row") {
  auto tw = buildParticipationWorld(2);
  ScheduleType sched = makeLeisureSchedule("merchant", 1, 0.1, 0.0);
  sched.participation_by_day_type["workday"]["leisure"] = 0.1;
  tw.config.schedule.day_type_cycle = {"workday", "rest_day"};
  tw.config.schedule.day_type_names = {"workday", "rest_day"};
  tw.config.schedule.default_schedule_type = "merchant";

  SUBCASE("missing row for rest_day is a config error") {
    tw.config.schedule.schedule_types = {sched};
    CHECK_THROWS_WITH_AS(tw.config.resolve(tw.world),
                         doctest::Contains("'merchant' offers 'leisure' on "
                                           "day type 'rest_day'"),
                         std::runtime_error);
  }

  SUBCASE("an explicit 0.0 is fine") {
    sched.participation_by_day_type["rest_day"]["leisure"] = 0.0;
    tw.config.schedule.schedule_types = {sched};
    CHECK_NOTHROW(tw.config.resolve(tw.world));
  }

  SUBCASE("a missing row is ignored when the feature is off") {
    tw.config.schedule.schedule_types = {sched};
    tw.config.coordinated_encounters.enabled = false;
    CHECK_NOTHROW(tw.config.resolve(tw.world));
  }

  SUBCASE("a missing row is ignored for a disabled encounter") {
    tw.config.schedule.schedule_types = {sched};
    tw.config.coordinated_encounters.encounters[0].enabled = false;
    CHECK_NOTHROW(tw.config.resolve(tw.world));
  }

  SUBCASE("a coordinated-only offer counts too") {
    for (auto& slot : sched.slots_by_day_type["rest_day"]) {
      slot.allowed_activities = {"residence"};
      slot.coordinated_only_activities = {"leisure"};
    }
    tw.config.schedule.schedule_types = {sched};
    CHECK_THROWS_AS(tw.config.resolve(tw.world), std::runtime_error);
  }

  SUBCASE("encounters without the opt-in are not checked") {
    tw.config.coordinated_encounters.encounters[0].rate_from_participation =
        false;
    tw.config.coordinated_encounters.encounters[0].proposal_probability = 0.5;
    tw.config.schedule.schedule_types = {sched};
    CHECK_NOTHROW(tw.config.resolve(tw.world));
  }
}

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

// A host's slots are tracked in a 64-bit mask. A longer day must stop the run
// when the config resolves, on every rank, not when some host first proposes
// on it.
TEST_CASE("Coordinated encounters - refuse a day longer than 64 slots") {
  auto tw = buildEncounterWorld(
      2, 1, "pub", "friendships", "social_encounters", false, "", {"leisure"},
      InviteDistribution{DistributionType::FIXED, 1.0, 0.5, 1}, 1.0, 1.0);
  ScheduleType sched = makeLeisureSchedule("long_day", 64, 1.0, 1.0);
  auto& ce = tw.config.coordinated_encounters;
  ScheduleConfig schedule;
  schedule.schedule_types = {sched};
  CHECK_NOTHROW(ce.resolve(tw.world, tw.config.contact_matrices, schedule));

  sched.slots_by_day_type["rest_day"].push_back(
      sched.slots_by_day_type["rest_day"].front());
  schedule.schedule_types = {sched};
  CHECK_THROWS_WITH_AS(
      ce.resolve(tw.world, tw.config.contact_matrices, schedule),
      doctest::Contains("65 slots on day type 'rest_day'"),
      std::runtime_error);

  SUBCASE("no encounter runs, so the long day is fine") {
    ce.encounters[0].enabled = false;
    CHECK_NOTHROW(ce.resolve(tw.world, tw.config.contact_matrices, schedule));
  }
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
