// Simulator follow step: hands the slot to the follow rules, logs the new
// bonds, then records the slot's encounter attendance (with the followers it
// gained) for the Contact window. Declared in simulation/simulator.h; the rules
// are in simulation/follow_rules/follow_manager.h.
#include <cstdint>
#include <iostream>
#include <utility>
#include <vector>

#include "simulation/simulator.h"
#ifdef USE_MPI
#include "parallel/mpi_utils.h"
#endif

namespace june {

void Simulator::injectFollowsIntoSlot(int time_slot_index) {
  FollowSlotResult result =
      follow_manager_->placeFollowers(current_simulation_time_, locations_);
  // A follow is a binding, not a negotiated encounter, so it goes to
  // /events/follows. Grouping on (rule_id, host) recovers a host's travel
  // party.
  for (const NewFollow& bond : result.new_follows)
    event_logger_.logFollow(bond.host, bond.follower, current_simulation_time_,
                            bond.rule_id, time_slot_index);
  if (result.loops_refused > 0 && getRank() == 0)
    std::cout << "[follow] day " << static_cast<int>(current_simulation_time_)
              << ": refused " << result.loops_refused
              << " bond(s) that would close a loop\n";
  follow_placed_ = std::move(result.placements);
}

void Simulator::recordEncounterAttendance() {
  if (!response_runner_ || !response_runner_->windowActive()) return;
  bool exchange = false;
#ifdef USE_MPI
  exchange = domain_mgr_ != nullptr && domain_mgr_->getNumRanks() > 1;
#endif
  // Every rank takes the same branches, since both inputs are the same on all
  exchange = exchange && !config_.follows.rules.empty();

  // Followers live on their own rank, and so does the encounter they join, or
  // not: share the placements, then the records that gained a follower.
  std::vector<FollowerPlacement> placed = follow_placed_;
#ifdef USE_MPI
  if (exchange) {
    std::vector<int32_t> flat;
    for (const auto& p : follow_placed_)
      flat.insert(flat.end(), {p.follower, p.root});
    placed.clear();
    const std::vector<int32_t> all = mpi_utils::allgathervInt32(flat);
    for (size_t i = 0; i + 2 <= all.size(); i += 2)
      placed.push_back({all[i], all[i + 1]});
  }
#endif
  const int32_t day = current_day_num_;
  std::vector<EncounterRecord> records =
      attendanceRecords(day, slot_injected_, placed);
#ifdef USE_MPI
  if (exchange) {
    // ponytail: every rank gets every record that gained a follower, routing by
    // rank is the upgrade if this volume ever matters
    std::vector<int32_t> flat;
    for (const auto& r : records) {
      if (r.followers == 0) continue;
      flat.insert(flat.end(), {r.day, r.slot, r.type,
                               static_cast<int32_t>(r.attendees.size())});
      flat.insert(flat.end(), r.attendees.begin(), r.attendees.end());
    }
    const std::vector<int32_t> all = mpi_utils::allgathervInt32(flat);
    for (size_t i = 0; i < all.size();) {
      EncounterRecord r;
      r.day = all[i];
      r.slot = static_cast<uint8_t>(all[i + 1]);
      r.type = static_cast<uint8_t>(all[i + 2]);
      const size_t n = static_cast<size_t>(all[i + 3]);
      r.attendees.assign(all.begin() + i + 4, all.begin() + i + 4 + n);
      r.followers = 1;
      records.push_back(std::move(r));
      i += 4 + n;
    }
    sortUniqueRecords(records);
  }
#endif
  for (auto& r : records) response_runner_->window().add(std::move(r), world_);
  slot_injected_.clear();
  follow_placed_.clear();
}

}  // namespace june
