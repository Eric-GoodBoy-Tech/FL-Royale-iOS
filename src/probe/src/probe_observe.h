#pragma once
#include "probe_resource_types.h"
#include "probe_effect_types.h"
#include "probe_observe_entities.h"
#include "probe_phase_base_reader.h"
#include "probe_phase_decay_reader.h"
#include "probe_phase_movement_reader.h"
#include "probe_phase_effective_speed.h"
#include "probe_resource_types.h"
#include "probe_effect_types.h"

// ============================================================================
// observe encoder: engine memory -> contract-legal observation JSON.
//
// Field sources, semantics and failure policy come from

//   * a field whose offset is not located => needs_gap; NEVER a silent 0;
//   * required-by-contract fields (tick, players[].owner/crowns,
//     towers entity_id/owner/position/hitpoints/max_hitpoints, terminal
//     consistency) make the whole observe fail loudly;
//   * optional fields are emitted as null;
//   * an out-of-range crown counter is DISCARDED and derived from tower
//     activity -- never clamped into range;
//   * identity is 1e9 + nativeObjectId (never the vector slot);
//   * elixir is elixirRaw / 10000.
//
// Zero hook: everything below is reads through the bridge primitives, which
// already fail without faulting on unmapped memory.
// ============================================================================

#include <cstddef>
#include <cstdint>

namespace crprobe {

// Explicit inputs. A zero means "not supplied": for the vector pair the encoder
// falls back to the manager-relative anchors, for the tick/players it is a
// needs_gap (there is no located zero-hook source for either today).
struct ObserveInputs {
  std::uint64_t manager = 0;        // required
  std::uint64_t vector_begin = 0;   // 0 => manager + kInFrameObjectVectorBeginOffset
  std::uint64_t vector_end = 0;     // 0 => manager + kInFrameObjectVectorEndOffset
  std::uint64_t tick_counter = 0;   // absolute address of a u32/u64 tick counter
  bool tick_counter_u32 = false;  // native GSM int32; standalone fixtures retain u64
  std::uint64_t players_array = 0;  // absolute address of the player block array
  std::uint64_t player_stride = 0;  // bytes between player blocks
  // task-65: non-zero selects the AUTHORITATIVE live path
  // (world -> player+0x10 -> om{+0x08,+0x10,+0x14} plus world-indexed players).
  // Zero keeps the legacy self-built/fixture/vector paths untouched.
  std::uint64_t world = 0;
  // True selects the task-65 live path even when world == 0 (which is then
  // reported as the specific gap `world-null`, never papered over).
  bool live = false;
  // task-65: the live tick source is manager+0x60, a counter the runtime
  // evidence shows strictly increasing (~18/s) but whose tick SEMANTICS are
  // 未证实 (ERRATA §52.5). It is emitted with an explicit marker.
  bool tick_unverified = false;
  std::uint32_t generation = 0;     // probe-local counters
  std::uint32_t state_epoch = 0;
  std::uint64_t steps = 0;
  std::uint32_t snapshot_handles = 0;
};

// Result of one encode attempt.
struct ObserveReport {
  bool ok = false;
  const char *error = "";   // "needs_gap" | "contract-required-missing" | "read-failed" | ...
  char gap[16] = {};        // gap id when error == needs_gap
  char missing[256] = {};   // ';'-joined missing anchors / required fields
  std::uint32_t object_count = 0;
  std::uint32_t returned = 0;
  bool truncated = false;
  bool fixture = false;     // TEST-ONLY path: never real engine data
};

// Serializes a contract-legal observation into `out` (single JSON object, no
// newline). Returns true and fills `report` on success; on failure writes
// {"ok":false,...} and returns false.
bool encode_observe(const ObserveInputs &inputs, char *out, std::size_t capacity, ObserveReport *report);


// (cr_replay_probe.cpp:2626-2644, crowns at :2555-2624). The terminal words
// alone are NOT a readable result: both world player roots must resolve and
// the native tower graph must yield a crown vector. The frame consumer uses
// this predicate before cadence so a half-destroyed world cannot be mistaken
// for a finished battle. Read-only; never runs the encoder.
struct BattleResultRead {
  bool readable = false;
  bool finalized = false;
  std::int32_t world_result_raw = -1;
  std::int32_t crowns_raw[2] = {};
};
bool read_native_crowns(std::uint64_t world, std::int32_t crowns_raw[2]);
bool read_battle_result(std::uint64_t world, BattleResultRead *result);

// The 15 field-map runtime criteria over the last encoded observation, as JSON:
// {"ok":true,"fixture":bool,"passed":N,"total":15,"criteria":[{"gap","name","pass","detail","mandatory"}...]}
bool observe_criteria_json(char *out, std::size_t capacity);

// ===========================================================================
// task-66 observe-atomic support: ONE collect() pass, exposed to the atomic
// encoder as the "ordinary" projection.
//
// This is deliberately NOT a second read path: it runs the very same collect()
// the `observe` verb runs (live handle -> mgr+0xa8 world -> world+0xe0 ->
// player0+0x10 -> om{+0x08,+0x10,+0x14}) and then projects the entity records of
// that same enumeration. `truncation_risk` is set when the enumeration could not
// cover the whole om vector, which the atomic contract cannot express (it forbids
// truncation), so the caller must refuse instead of emitting a short vector.
// ===========================================================================
// Android build_observation_json/rich both bound the object vector at 256

// (kMaxObservedObjects / kMaxRichObservedObjects). The atomic caller uses the

// same 256-object contract; the capture arrays therefore carry 256 entries.

constexpr std::uint32_t kAtomicMaxOrdinaryObjects = 256;

struct AtomicOrdinaryObject {
  std::uint32_t slot = 0;
  std::uint64_t address = 0;  // engine address of the object (for the rich-only reads)
  std::int32_t native_object_id = 0;
  std::int32_t owner = -1;
  std::int32_t object_index = 0;
  std::int32_t secondary_index = -1;
  std::int32_t card_id = -1;
  std::int32_t x = 0;
  std::int32_t y = 0;
  bool target_position_ok = false;
  bool target_reference_read = false, target_reference_validated = false, target_reference_resolved = false;
  std::uint64_t target_reference_address = 0;
  std::int32_t target_reference_owner = -1, target_reference_native_id = 0;

  std::int32_t target_x = 0, target_y = 0;
  bool data_global_id_ok = false;
  std::int64_t data_global_id = 0;
  bool optional_queue_read = false, optional_queue_null = false, optional_queue_header_read = false;
  std::int32_t optional_queue_count = 0, optional_queue_capacity = 0;
  std::int64_t optional_runtime_vptr_candidates[8] = {};
  std::uint32_t optional_runtime_candidates_read = 0;
  std::int64_t optional_runtime_data_getters[8] = {};
  std::uint32_t optional_runtime_data_ids[8] = {};
  char optional_runtime_data_names[8][129] = {};
  bool optional_queue_scan_complete = false;
  bool optional_runtime_not_applicable[3] = {}; // periodic,capture,threshold
  bool resource_not_applicable = false, resource_ability_pointer_read = false, resource_ability_pointer_null = false;
  ObservedProjectile projectile = {};
  ObservedEntityResource resource = {};
  // G-04: same-capture action-owned runtimes (Android 3610-3708/3784-3948/
  // 3986-4074), decoded once in the entity pass and copied here.
  NativePeriodicAttackModifierStateView periodic_attack_modifier = {};
  NativePeriodicAttackModifierReadStatus periodic_attack_modifier_status =
      NativePeriodicAttackModifierReadStatus::NotApplicable;
  NativeCaptureRuntimeStateView capture_runtime = {};
  NativeCaptureRuntimeReadStatus capture_runtime_status = NativeCaptureRuntimeReadStatus::NotApplicable;
  NativeThresholdRelocationStateView threshold_relocation = {};
  NativeThresholdRelocationReadStatus threshold_relocation_status =
      NativeThresholdRelocationReadStatus::NotApplicable;
  char data_identity_diagnostic[128] = {};
  bool inventory_valid = false, raw_identity_valid = false, identity_unique = false;
  std::int32_t native_object_index = -1, native_secondary_index = -1;
  std::uint32_t inventory_count = 0, inventory_capacity = 0;
  ObservedComponent inventory[64] = {};
  bool hp_known = false;
  std::int32_t hp = 0;
  std::int32_t max_hp = 0;
  bool shield_ok = false;
  std::int32_t shield_current = 0, shield_max = 0;
  bool attack_stage_ok = false, effects_empty_verified = false;
  bool effects_valid = false;
  bool invisible_count_ok = false;
  std::int32_t invisible_count = 0;
  std::uint32_t effects_count = 0;
ObservedEffect effects[kObservedMaxEffects] = {};
  std::int32_t attack_stage = 0;
  // The SAME phase snapshots the `observe` verb collected in this pass. They
  // are copied, never re-read: the atomic encoder must not introduce a second
  // observation boundary.
  phase_base::Snapshot phase_base = {};
  phase_decay::Snapshot phase_decay = {};
  phase_movement::Snapshot phase_movement = {};
  phase_effective::Snapshot phase_effective = {};
  ObservedActionRuntime action_runtime = {};
};

struct AtomicOrdinaryCard {
  std::int32_t source_index = -1;  // original hand/cycle vector index (holes skipped)
  std::int32_t deck_slot = -1;
  bool card_id_known = false;
  std::int32_t card_id = -1;
  bool parameter_known = false;
  std::uint32_t parameter = 0;
  std::int32_t command_card_id = -1;
  std::int32_t cost = -1;
  char reason[128] = {};
};
struct AtomicOrdinaryPlayerCards {
  AtomicOrdinaryCard hand[16], cycle[32], deck[32];
  std::uint32_t hand_count = 0, cycle_count = 0, deck_count = 0;
  std::uint32_t raw_hand_count = 0;  // Android player.hand.count (holes included)
  bool deck_ok = false;
};

struct AtomicOrdinary {
  bool ok = false;
  bool truncation_risk = false;
  std::uint32_t om_count = 0;
  std::uint32_t slots_written = 0;
  std::uint32_t rejected_slots = 0;
  char gap[16] = {};
  char missing[384] = {};
  std::uint32_t count = 0;
  std::int64_t tick = 0;
  std::uint64_t steps = 0;
  std::uint32_t generation = 0;
  std::uint32_t state_epoch = 0;
  bool fixture = false;
  bool tick_unverified = false;
  bool players_live = false;
  BattleResultRead battle = {};
  std::int32_t player_elixir_raw[2] = {};
  std::int32_t player_crowns_raw[2] = {};
  std::int64_t player_account_id[2] = {};
  AtomicOrdinaryPlayerCards player_cards[2];
  std::uint32_t snapshot_handles = 0;
  std::int32_t queued_commands = -1;
  AtomicOrdinaryObject objects[kAtomicMaxOrdinaryObjects];
};

bool observe_collect_ordinary(const ObserveInputs &inputs, AtomicOrdinary *out);


// dense validated observation projection and by the CRTF raw-slot capture.
void project_ordinary_object(const EntityRecord &record, AtomicOrdinaryObject *out);

// TEST-ONLY fixture (explicit opt-in, default off). Builds a synthetic manager
// with 6 towers and registers offset overrides. Never enabled implicitly and
// never allowed to make anything report ready.
bool observe_fixture_enabled();
bool observe_fixture_ensure();
bool observe_fixture_inputs(ObserveInputs *out);
bool observe_fixture_status_json(char *out, std::size_t capacity);

// ===========================================================================
// runtime telemetry rings (phase, special/action movement, character state,
// visibility, remaining, tower troop)
// ===========================================================================
// Binds the observation/step producers the rings need. Returns true ONLY when
// every declared iOS anchor is located and attested in the generated table; on
// false `reason` (when provided) carries how many anchors the table locates and
// the first missing one. A ring with an incomplete anchor set reports
// hookSetInstalled=false / capability.status="unavailable" with an empty event
// list -- no fabricated event is ever emitted.
bool install_runtime_telemetry_hooks(char *reason, std::size_t capacity);

}  // namespace crprobe
