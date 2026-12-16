#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "core/selection_criterion.h"
#include "core/types.h"

namespace june {

struct ContactMatrixConfig;
struct ScheduleConfig;
struct WorldState;

// =============================================================================
// Coordinated Encounters Configuration
// =============================================================================

// Distribution type for invite counts and daily budgets (uint8_t for fast
// comparison)
enum class DistributionType : uint8_t { POISSON = 0, BINOMIAL, FIXED };

DistributionType parseDistributionType(const std::string& s);
struct InviteDistribution {
  DistributionType type = DistributionType::FIXED;
  double mean = 1.0;  // For poisson: λ (expected number of invites)
  double p = 0.5;     // For binomial: per-friend invite probability
  int count = 1;      // For fixed: exact number of invites
};

// An encounter needs at least this many attendees unless its def says
// otherwise: an encounter with yourself is not an encounter.
inline constexpr int kDefaultMinAttendees = 2;

// A host's slots for one day are tracked in a 64-bit mask, so a day with more
// slots than this is refused when encounters resolve.
inline constexpr int kMaxSlotsPerDay = 64;

// Where an encounter's Proposal Rate comes from: exactly one per def, decided
// once by CoordinatedEncounterConfig::resolve from the three input fields
// (proposal_probability, a csv frequency_group, rate_source: participation).
// Membership of a budget-only group is separate and combines with any source.
enum class ProposalRateSource : uint8_t {
  Probability,     // proposal_probability, rolled per valid slot
  FrequencyGroup,  // the group's csv rate, rolled once per person and day
  Participation,   // the host's participation rate, rolled once per day
};

struct CoordinatedEncounterDef {
  std::string name;
  std::string network;
  std::vector<std::string> trigger_slots;   // e.g., ["leisure", "social"]
  std::vector<std::string> allowed_venues;  // e.g., ["pub", "restaurant"]

  // General Settings
  bool enabled = true;
  int priority = 0;  // Lower = higher precedence (processed first)

  // Per-type daily budget: max encounters of this type per person per day
  // Sampled from distribution, clamped to [0, available_trigger_slots]
  InviteDistribution daily_max_distribution;  // defaults: type="fixed", count=1

  // Probabilities. proposal_probability is one of the three rate sources;
  // unset when another source supplies the rate. The three rate-source
  // fields are input only: read cached_rate_source.
  std::optional<double> proposal_probability;
  InviteDistribution invite_distribution;
  double acceptance_probability = 1.0;

  // Optional: name of a frequency group. A csv group supplies this
  // encounter's per-person daily proposal rate (in place of
  // proposal_probability); encounters sharing it share ONE roll per person
  // per day, so their total realised rate sums to the CSV value. A
  // budget-only group (no csv) only caps its members at one encounter per
  // person per day; the rate comes from elsewhere.
  std::optional<std::string> frequency_group;

  // `rate_source: participation`: the host's proposal rate is its current
  // schedule's participation rate for the (single) trigger activity on
  // today's day type, rolled once per host per day. Excludes
  // proposal_probability and a rate-bearing frequency_group; a budget-only
  // group is allowed.
  bool rate_from_participation = false;

  // Minimum attendees required at injection time (after policy filtering).
  // If fewer than this many participants survive policy checks, the encounter
  // is cancelled and all participants keep their original activity assignments.
  int min_attendees = kDefaultMinAttendees;

  // Virtual Settings
  bool is_virtual = false;
  std::string virtual_contact_matrix = "";

  // Optional temporary schedule an invitee hops onto on going to the
  // encounter (e.g. an overnight stay). Empty = no hop. The host never hops.
  std::string hop_schedule = "";

  // Pre-resolved caches (populated by CoordinatedEncounterConfig::resolve)
  ActivityMask trigger_mask = 0;  // Bitmask of trigger activity indices
  int cached_network_idx = -1;    // Resolved network type index
  uint8_t cached_encounter_type_id =
      kDefaultEncounterTypeId;  // Resolved encounter type ID
  int cached_virtual_venue_type_id =
      kUnknownVenueTypeId;               // Resolved virtual venue type ID
  int16_t cached_hop_schedule_idx = -1;  // hop_schedule; -1 = no hop
  int16_t cached_hop_return_schedule_idx = -1;           // its return_schedule
  int16_t cached_trigger_activity_idx = -1;              // trigger_slots[0]
  std::vector<int16_t> cached_trigger_activity_indices;  // all trigger_slots
  // Resolved for a Participation def: the name-keyed stream of the
  // daily participation roll.
  uint64_t cached_participation_rng_key = 0;
  // Set for every def, switched off or not.
  ProposalRateSource cached_rate_source = ProposalRateSource::Probability;
};

// Raw row from a frequency-group CSV, resolved for fast per-person lookup.
struct FrequencyRow {
  std::vector<SelectionCriterion> criteria;  // matched against Person
  double daily_probability = 0.0;            // rate normalized to per-day
};

// One named frequency domain (e.g. "sexual", "social"). Encounters reference
// this by name via CoordinatedEncounterDef::frequency_group.
struct FrequencyGroup {
  std::string name;
  std::string csv_path;
  std::string rate_column;
  std::string rate_unit;  // "per_day" | "per_week" | "per_month" | "per_year"
  std::vector<FrequencyRow> rows;
  // No csv: the group rolls nothing and only enforces the shared
  // once-a-day budget. Its members take their rate from participation.
  bool budget_only = false;
};

struct CoordinatedEncounterConfig {
  bool enabled = false;
  std::vector<CoordinatedEncounterDef> encounters;
  std::unordered_map<std::string, FrequencyGroup> frequency_groups;

  // Checks every def, however it was built (loader or code), then fills the
  // caches. Every encounter config error is raised here.
  void resolve(WorldState& world, ContactMatrixConfig& contact_matrices,
               const ScheduleConfig& schedule);

  // The def that owns an encounter type id, enabled or not; nullptr if none.
  // Every reader keyed on a type id asks here, so all of them get their
  // answers from the same def.
  const CoordinatedEncounterDef* defFor(uint8_t encounter_type_id) const {
    const int16_t index = def_index_by_type_id[encounter_type_id];
    return index < 0 ? nullptr : &encounters[static_cast<size_t>(index)];
  }

  // Whether a schedule is some def's hop_schedule (enabled or not).
  bool isVisitSchedule(int16_t schedule_idx) const {
    return schedule_idx >= 0 &&
           static_cast<size_t>(schedule_idx) < is_visit_schedule.size() &&
           is_visit_schedule[static_cast<size_t>(schedule_idx)];
  }

  // Filled by resolve. An index into encounters, not a pointer, so a copied
  // config stays valid.
  std::array<int16_t, 256> def_index_by_type_id = makeEmptyDefIndex();
  std::vector<bool> is_visit_schedule;  // indexed by schedule type

 private:
  static std::array<int16_t, 256> makeEmptyDefIndex() {
    std::array<int16_t, 256> index;
    index.fill(-1);
    return index;
  }
};

}  // namespace june
