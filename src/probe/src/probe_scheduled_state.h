#pragma once

// ============================================================================

//
// Android cr_replay_probe.cpp keeps one RunnerMode for the replay lane:
//
//   * ScheduledReplayAction.mode (:515-539) is stored at registration (:6730)
//     and compared with the live capture identity during the drain
//     (:6331-6338): a mode/generation/state_epoch change fails the row with
//     GenerationChanged.
//   * registration readiness (:6714-6722) is mode specific:
//       NativeRender: manager != 0 && generation != 0 &&
//                     loaded_sequence == generation &&
//                     submitted_sequence == generation
//       Headless    : manager != 0 && generation != 0 &&
//                     (native worker running || resident mode active)
//   * the drain identity is observation_capture_identity_locked (:5638-5653):
//       NativeRender: manager=g_native_render_manager,
//                     generation=g_native_render_request_sequence,
//                     state_epoch=g_native_render_state_epoch
//       Headless    : manager=g_controlled_manager,
//                     generation=g_control_generation,
//                     state_epoch=g_state_epoch
//
// The bridge owns the mode globals and the native reads; these are the pure
// comparisons, so a host test can drive the exact cases that a single-lane
// collapse confuses: a native row consumed by a headless identity, a native
// schedule accepted before the submitted replay JSON has loaded, and a
// headless registration accepted without a running headless lane.
// ============================================================================

#include <cstdint>

namespace crprobe {

enum class ScheduledLane : std::int32_t { Headless = 0, NativeRender = 1 };

struct ScheduledCaptureIdentity {
  ScheduledLane mode = ScheduledLane::Headless;
  std::uint64_t manager = 0;
  std::uint64_t generation = 0;
  std::uint32_t state_epoch = 0;
  std::int32_t tick = -1;
};

struct ScheduledRowIdentity {
  ScheduledLane mode = ScheduledLane::Headless;
  std::uint64_t manager = 0;
  std::uint64_t generation = 0;
  std::uint32_t state_epoch = 0;
};

enum class ScheduledRowAction { Skip, Process, GenerationChanged };

// Android :6316-6330: the capture identity must have a manager, generation and
// epoch, and a readable game tick; otherwise the drain returns without failing
// any row.
inline bool probe_scheduled_capture_current(const ScheduledCaptureIdentity &identity) {
  return identity.manager != 0 && identity.generation != 0 && identity.state_epoch != 0 &&
         identity.tick >= 0;
}

// Android :6331-6338: rows of another manager stay pending; a mode/generation/
// state_epoch change on the same manager fails the row as GenerationChanged.
inline ScheduledRowAction probe_scheduled_row_action(const ScheduledRowIdentity &row,
                                                     const ScheduledCaptureIdentity &identity) {
  if (row.manager != identity.manager) return ScheduledRowAction::Skip;
  if (row.mode != identity.mode || row.generation != identity.generation ||
      row.state_epoch != identity.state_epoch) {
    return ScheduledRowAction::GenerationChanged;
  }
  return ScheduledRowAction::Process;
}

// Android :6714-6722 registration readiness.  `submitted_current` /
// `loaded_current` compare the native submitted/loaded sequences with the
// accepted request sequence (the capture generation); `headless_lane_running`
// is the original (native worker running || resident mode active).
inline bool probe_scheduled_registration_ready(ScheduledLane mode, bool manager_present,
                                               bool generation_nonzero, bool submitted_current,
                                               bool loaded_current, bool headless_lane_running,
                                               std::int32_t tick) {
  if (!manager_present || !generation_nonzero || tick < 0) return false;
  if (mode == ScheduledLane::NativeRender) return submitted_current && loaded_current;
  return headless_lane_running;
}

// ---------------------------------------------------------------------------

//
// The same mode-carrying token feeds the observation verbs:
//   runtime_state_epoch_for_manager_locked (:4704-4716) resolves the observation
//   epoch for the caller's manager — the live owned match first, then the
//   loaded native lane (mode NativeRender, manager match, loaded == generation,
//   non-zero native epoch), else the caller's generation.
//   observation_capture_identity_locked (:5638-5653) selects the mode's
//   manager/generation/state_epoch, and the matcher (:5655-5660) compares
//   mode + manager + generation + state_epoch + tick.
//
// The bridge reads the live globals and these are the pure selections, so a
// host test can drive both modes and the identity transition the old folded
// capture could not represent.
// ---------------------------------------------------------------------------

// Android :4704-4716. `owned_match` is the controlled/live-match identity for
// this manager; `native_match` is the native lane's loaded generation for the
// same manager (the caller includes the mode and manager checks).
inline std::uint64_t probe_runtime_epoch_for_manager(bool owned_match, std::uint64_t owned_epoch,
                                                    bool native_match, std::uint32_t native_epoch,
                                                    std::uint64_t generation) {
  if (owned_match) return owned_epoch;
  if (native_match && native_epoch != 0) return native_epoch;
  return generation;
}

// Android :5638-5653 mode selection. The tick is read by the bridge from the
// selected manager (the original reads it through the same conditional).
inline ScheduledCaptureIdentity probe_capture_identity(bool native_mode, std::uint64_t headless_manager,
                                                      std::uint64_t headless_generation,
                                                      std::uint32_t headless_epoch,
                                                      std::uint64_t native_manager,
                                                      std::uint64_t native_generation,
                                                      std::uint32_t native_epoch) {
  ScheduledCaptureIdentity identity;
  identity.mode = native_mode ? ScheduledLane::NativeRender : ScheduledLane::Headless;
  identity.manager = native_mode ? native_manager : headless_manager;
  identity.generation = native_mode ? native_generation : headless_generation;
  identity.state_epoch = native_mode ? native_epoch : headless_epoch;
  return identity;
}

// Android :5655-5660. The mode is part of the token: a same-manager capture
// from the other lane is a mismatch even when the remaining fields coincide.
inline bool probe_capture_identity_matches(const ScheduledCaptureIdentity &expected,
                                           const ScheduledCaptureIdentity &current) {
  return current.mode == expected.mode && current.manager == expected.manager &&
         current.generation == expected.generation && current.state_epoch == expected.state_epoch &&
         current.tick == expected.tick;
}

}  // namespace crprobe
