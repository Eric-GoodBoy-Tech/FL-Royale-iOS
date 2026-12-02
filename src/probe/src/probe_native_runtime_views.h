#pragma once

// G-04 core replay runtime views.
//
// Android authority: FL-Royale/baseline/native_runner/probe/cr_replay_probe.cpp
//   * periodic attack modifier :3587-3590 (phase enum), 3592-3603 (view),
//                               3610-3708 (reader)
//   * capture runtime/target   :3716-3746 (enums/views), 3784-3948 (reader)
//   * threshold relocation     :3956-3971 (phase enum), 3960-3972 (view),
//                               3986-4074 (reader)
//
// The view field set is the exact Android struct. The field OFFSETS the readers
// use are the Android numbers, confirmed on the iOS arm64 image (same engine
// build) by the class constructors and call sites recorded in

//
// No __TEXT write, mprotect, RWX mapping, JIT or trampoline is introduced.

#include <cstddef>
#include <cstdint>

#include "probe_effect_types.h"

namespace crprobe {

// Android cr_replay_probe.cpp:160-166.
constexpr std::size_t kCaptureRuntimeMaximumTargets = 160;
constexpr std::int32_t kCaptureRuntimeMaximumVectorCapacity = 1024;
constexpr std::int32_t kCaptureRuntimeMaximumConfiguredLimit = 1000;
constexpr std::int32_t kThresholdRelocationMaximumThresholds = 16;
constexpr std::int32_t kThresholdRelocationMaximumVectorCapacity = 64;

namespace core_replay_body {

// ---- labels (bodies in probe_engine_bridge.cpp) ---------------------------
// Android cr_replay_probe.cpp:3587-3590 / 3604-3606.
enum class NativePeriodicAttackModifierPhase : std::int32_t {
  SourceAlive = 0,
  SourceDeathLinger = 1,
};
const char *native_periodic_attack_modifier_phase_label(NativePeriodicAttackModifierPhase phase);

// Android cr_replay_probe.cpp:3716-3722 / 3748-3762.
enum class NativeCaptureTargetPhase : std::int32_t {
  AcquiredDelay = 0,
  GrabPause = 1,
  Dragging = 2,
  Contained = 3,
  ReleasePending = 4,
};
const char *native_capture_target_phase_label(NativeCaptureTargetPhase phase);

// Android cr_replay_probe.cpp:3956-3960 / 3974-3984.
enum class NativeThresholdRelocationPhase : std::int32_t {
  WaitingThreshold = 0,
  Relocating = 1,
  Exhausted = 2,
};
const char *native_threshold_relocation_phase_label(NativeThresholdRelocationPhase phase);

// Android cr_replay_probe.cpp:3764-3782. Every field offset is a parameter.
bool read_capture_i32_vector(const void *runtime, std::size_t data_offset, std::size_t capacity_offset,
                             std::size_t count_offset, std::int32_t maximum_capacity, const std::int32_t **data_out,
                             std::int32_t *count_out);

}  // namespace core_replay_body

// ---- periodic attack modifier ---------------------------------------------
// Android cr_replay_probe.cpp:3579-3585 / 3587-3590.
enum class NativePeriodicAttackModifierReadStatus : std::int32_t {
  NotApplicable = 0,
  Valid = 1,
  Invalid = 2,
};

struct NativePeriodicAttackModifierStateView {
  std::uint32_t action_data_global_id = 0;
  core_replay_body::NativePeriodicAttackModifierPhase phase =
      core_replay_body::NativePeriodicAttackModifierPhase::SourceAlive;
  std::int32_t period_attacks = 0;
  std::int32_t completed_attacks = 0;
  std::int32_t added_damage_raw = 0;
  std::int32_t linger_duration_ms = 0;
  std::int32_t linger_remaining_ms = 0;
  std::uint32_t source_native_object_id = 0;
  ObservedReference source;
};

// ---- capture runtime -------------------------------------------------------
// Android cr_replay_probe.cpp:3709-3714 / 3716-3746.
enum class NativeCaptureRuntimeReadStatus : std::int32_t {
  NotApplicable = 0,
  Valid = 1,
  Invalid = 2,
};

struct NativeCaptureTargetStateView {
  std::uint32_t native_object_id = 0;
  ObservedReference entity;
  std::int32_t elapsed_ms = 0;
  std::int32_t phase_budget_remaining_ms = 0;
  bool phase_budget_remaining_known = false;
  core_replay_body::NativeCaptureTargetPhase phase =
      core_replay_body::NativeCaptureTargetPhase::AcquiredDelay;
};

struct NativeCaptureRuntimeStateView {
  std::uint32_t action_data_global_id = 0;
  std::int32_t drag_delay_ms = 0;
  std::int32_t grab_pause_ms = 0;
  std::int32_t capture_drag_time_ms = 0;
  std::int32_t configured_cooldown_ms = 0;
  std::int32_t cooldown_remaining_ms = 0;
  std::int32_t hit_frequency_ms = 0;
  std::int32_t hit_accumulator_ms = 0;
  bool completion_result_current_update = false;
  bool first_capture_handled = false;
  std::int32_t target_count = 0;
  NativeCaptureTargetStateView targets[kCaptureRuntimeMaximumTargets];
};

// ---- threshold relocation --------------------------------------------------
// Android cr_replay_probe.cpp:3950-3954 / 3956-3972.
enum class NativeThresholdRelocationReadStatus : std::int32_t {
  NotApplicable = 0,
  Valid = 1,
  Invalid = 2,
};

struct NativeThresholdRelocationStateView {
  std::uint32_t action_data_global_id = 0;
  core_replay_body::NativeThresholdRelocationPhase phase =
      core_replay_body::NativeThresholdRelocationPhase::WaitingThreshold;
  std::int32_t stage = 0;
  std::int32_t relocation_index = 0;
  std::int32_t threshold_count = 0;
  std::int32_t thresholds[kThresholdRelocationMaximumThresholds] = {};
  std::int32_t hide_duration_ms = 0;
  std::int32_t remaining_ms = 0;
  bool burrowed = false;
};

}  // namespace crprobe
