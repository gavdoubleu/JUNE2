#include "core/types.h"
#include "doctest.h"

using namespace june;

// Isolated unit tests for the ScheduleHop value type. No WorldState, config or
// ActivityManager — the state machine is exercised through its public interface
// alone.

TEST_CASE("begin then advance completes after one full cycle") {
  ScheduleHop hop = ScheduleHop::begin(/*hop_idx=*/2, /*return_idx=*/-1);
  CHECK(hop.isActive());
  const int16_t n = 3;
  CHECK_FALSE(hop.advance(n).ended_trip);  // progress 0 -> 1
  CHECK_FALSE(hop.advance(n).ended_trip);  // 1 -> 2
  CHECK(hop.advance(n).ended_trip);        // 2 -> 3, cycle complete
}

TEST_CASE("repeats_remaining defers completion until exhausted") {
  ScheduleHop hop = ScheduleHop::begin(1, -1, /*repeats=*/2);
  const int16_t n = 2;
  // Cycle 1: completes a full cycle but two repeats remain -> 2 -> 1, no return.
  CHECK_FALSE(hop.advance(n).ended_trip);
  CHECK_FALSE(hop.advance(n).ended_trip);
  CHECK(hop.repeats_remaining == 1);
  // Cycle 2: 1 -> 0, still no return.
  CHECK_FALSE(hop.advance(n).ended_trip);
  CHECK_FALSE(hop.advance(n).ended_trip);
  CHECK(hop.repeats_remaining == 0);
  // Cycle 3: no repeats left -> completes.
  CHECK_FALSE(hop.advance(n).ended_trip);
  CHECK(hop.advance(n).ended_trip);
}

TEST_CASE("single-slot zero-repeat hop completes on first advance") {
  // Regression guard for the immediate-onset n = 1 edge: one advance must
  // report completion, with no spurious repeat decrement.
  ScheduleHop hop = ScheduleHop::begin(0, -1, /*repeats=*/0);
  CHECK(hop.advance(1).ended_trip);
  CHECK(hop.repeats_remaining == 0);
}

TEST_CASE("advance reports the slot that ran and whether the trip ended") {
  // Runs the hop to its end, checking every slot's index on the way.
  auto checkSlots = [](ScheduleHop hop, int16_t n, int first_index,
                       int last_index) {
    for (int index = first_index; index <= last_index; ++index) {
      CAPTURE(index);
      const HopSlot slot = hop.advance(n);
      CHECK(slot.index == index);
      CHECK(slot.ended_trip == (index == last_index));
    }
  };

  SUBCASE("one slot") { checkSlots(ScheduleHop::begin(0, -1), 1, 0, 0); }
  SUBCASE("several slots") { checkSlots(ScheduleHop::begin(0, -1), 3, 0, 2); }
  SUBCASE("repeats: the index runs on through each cycle") {
    checkSlots(ScheduleHop::begin(0, -1, /*repeats=*/2), 2, 0, 5);
  }
  SUBCASE("one slot, repeating") {
    checkSlots(ScheduleHop::begin(0, -1, /*repeats=*/2), 1, 0, 2);
  }
  SUBCASE("slot 0 already consumed") {
    ScheduleHop hop = ScheduleHop::begin(0, -1);
    hop.consumeSlot0();
    checkSlots(hop, 3, 1, 2);
  }
}

TEST_CASE("slotsLeft counts the advances until the hop completes") {
  // Checked against advance itself, at every step.
  auto checkUntilComplete = [](ScheduleHop hop, int16_t n, int expected) {
    CHECK(hop.slotsLeft(n) == expected);
    for (int left = expected; left > 0; --left) {
      CAPTURE(left);
      CHECK(hop.slotsLeft(n) == left);
      CHECK(hop.advance(n).ended_trip == (left == 1));
    }
  };

  SUBCASE("one cycle") { checkUntilComplete(ScheduleHop::begin(0, -1), 4, 4); }
  SUBCASE("repeats, through each cycle boundary") {
    checkUntilComplete(ScheduleHop::begin(0, -1, /*repeats=*/2), 4, 12);
  }
  SUBCASE("slot 0 already consumed") {
    ScheduleHop hop = ScheduleHop::begin(0, -1);
    hop.consumeSlot0();
    checkUntilComplete(hop, 4, 3);
  }
  SUBCASE("one-slot schedule with slot 0 consumed still holds one more") {
    ScheduleHop hop = ScheduleHop::begin(0, -1);
    hop.consumeSlot0();
    checkUntilComplete(hop, 1, 1);
  }
  SUBCASE("swapped to a shorter schedule") {
    ScheduleHop hop = ScheduleHop::begin(0, -1);
    for (int step = 0; step < 5; ++step) hop.advance(8);
    hop.swapTarget(1);
    checkUntilComplete(hop, 4, 3);
  }
}

TEST_CASE("effectiveReturnSchedule falls back to permanent when unset") {
  ScheduleHop implicit = ScheduleHop::begin(1, /*return_idx=*/-1);
  CHECK(implicit.effectiveReturnSchedule(/*permanent=*/7) == 7);

  ScheduleHop explicit_return = ScheduleHop::begin(1, /*return_idx=*/4);
  CHECK(explicit_return.effectiveReturnSchedule(/*permanent=*/7) == 4);
}

TEST_CASE("hopStartDay maps a monotonic slot index back to its start day") {
  const int sim_day = 10;
  const int16_t n = 3;
  CHECK(ScheduleHop::hopStartDay(sim_day, n, 0) == 10);       // first slot, day 0
  CHECK(ScheduleHop::hopStartDay(sim_day, n, n - 1) == 10);   // last slot of day 0
  CHECK(ScheduleHop::hopStartDay(sim_day, n, n) == 9);        // first slot of day 1
  CHECK(ScheduleHop::hopStartDay(sim_day, n, 2 * n - 1) == 9);  // last slot of day 1
}

TEST_CASE("setPermanent activates without touching progress or repeats") {
  ScheduleHop hop;
  hop.setPermanent(5);
  CHECK(hop.isActive());
  CHECK(hop.hopped_schedule_id == 5);
  CHECK(hop.return_schedule_id == -1);
  CHECK(hop.temp_slot_progress == 0);
  CHECK(hop.repeats_remaining == 0);
}

TEST_CASE("clear resets every field to inactive defaults") {
  ScheduleHop hop = ScheduleHop::begin(2, 4, /*repeats=*/3);
  hop.advance(2);  // dirty temp_slot_progress
  hop.clear();
  CHECK_FALSE(hop.isActive());
  CHECK(hop.hopped_schedule_id == -1);
  CHECK(hop.return_schedule_id == -1);
  CHECK(hop.temp_slot_progress == 0);
  CHECK(hop.repeats_remaining == 0);
}
