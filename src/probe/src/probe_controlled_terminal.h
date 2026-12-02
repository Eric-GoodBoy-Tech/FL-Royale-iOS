#pragma once

// Android authority: native_runner/probe/cr_replay_probe.cpp
//   game_state_step_hook :8765-8774 (after the original step: a readable,
//   finalized battle result sets g_control_ended and clears g_step_budget)
//   process_snapshot_operation_on_worker restore :2908-2915 (a restore clears
//   the budget and re-derives g_control_ended from result_readable && finalized)
//
// The iOS controlled lane owns the same two globals. Keeping them in one
// production-owned state object makes the transition explicit and testable;
// the bridge still guards it with the existing control mutex.

#include <cstdint>

namespace crprobe {

struct ControlledTerminalState {
  std::uint64_t step_budget = 0;
  bool control_ended = false;

  // A new manager/generation starts a fresh budget and a non-terminal match
  // (Android :8587/:8660 clear both on load).
  void reset_for_identity() {
    step_budget = 0;
    control_ended = false;
  }

  // One controlled original step completed. Only a readable, finalized result
  // ends the match; an unreadable/half-destroyed world never does.
  void note_step_result(bool result_readable, bool finalized) {
    if (result_readable && finalized) {
      control_ended = true;
      step_budget = 0;
    }
  }

  // Snapshot restore commit: Android :2908-2915 publishes the restored tick
  // together with the budget/ended pair (g_last_controlled_tick = restored_tick;
  // g_step_budget = 0; g_control_ended = result_readable && finalized). Keeping
  // the three in one transition makes a later step result, receipt or capture
  // observe the restored tick, never the pre-restore one. The bridge owns the
  // tick global; the caller holds the control mutex.
  void note_restore_result(std::int32_t restored_tick, bool result_readable, bool finalized,
                           std::int32_t *last_controlled_tick) {
    step_budget = 0;
    control_ended = result_readable && finalized;
    if (last_controlled_tick != nullptr) *last_controlled_tick = restored_tick;
  }
};

}  // namespace crprobe
