#pragma once
#include "probe_resource_types.h"

// ============================================================================
// observe entity face (task-45): enumerate the six inline tower slots from the
// manager and validate every field before it is allowed into the contract.
//
// Enumeration (task-42 evidence, ipa-entities3):
//   manager + kManagerWorldFieldOffset (0xa8)      -> world
//   world   + kWorldEntityListFieldOffset (0x98)   -> X
//   X       + kEntityListContainerFieldOffset (0x150) -> container Y
//   Y       + kTowerArrayInContainerOffset (0xf0)  -> 6 inline 8-byte slots
//            (king0, left0, right0, king1, left1, right1; no count field)
//
// Every read carries its own self-consistency check; a field that fails one is
// reported as null WITH a reason and never as a silent 0. A slot that fails
// validation is reported in `slots[]` and is NOT turned into a contract entity.
// ============================================================================

#include <cstddef>
#include <cstdint>

#include "probe_json.h"
#include "probe_effect_types.h"
#include "probe_native_runtime_views.h"
#include "probe_phase_effective_speed.h"
#include "probe_phase_movement_reader.h"
#include "probe_phase_base_reader.h"
#include "probe_phase_decay_reader.h"

namespace crprobe {

// Android cr_replay_probe.cpp:753 observation ceiling.
constexpr std::uint32_t kMaxEntitySlots = 256;


// tri-state. Collapsing "not a projectile" and "the projectile class is
// corrupt" into one bool hides a broken object; keep them apart.
enum class ObservedProjectileReadStatus : std::int32_t {
  NotApplicable = 0,
  Valid = 1,
  Invalid = 2,
};

// Action-owned runtime summary decoded from the SAME optional queue scan the
// entity pass already performs. Only the exact action data/runtime vtables are
// retained; every field is a bounded read.
struct ObservedActionRuntime {
  bool present = false;
  std::int64_t runtime_vptr_offset = 0;
  bool runtime_vptr_ok = false;
  std::int64_t data_vptr_offset = 0;
  bool data_vptr_ok = false;
  std::uint32_t data_global_id = 0;
  bool data_global_id_ok = false;
  std::int32_t state = 0;
  std::int32_t chain_index = -1;
  bool state_known = false;
  bool chain_index_known = false;
  char name[129] = {};
};

struct EntityRecord {
  std::uint32_t slot = 0;
  bool present = false;         // slot word readable and non-zero
  bool validated = false;       // passed every structural check
  // Android build_observation_json:4890-4896 requires BOTH the identity read
  // and the native-object-id uniqueness check for every non-null slot.
  bool identity_unique = false;
  char invalid_reasons[256] = {};
  // task-66: the validated object's own address. The atomic encoder needs it to
  // read the dataGlobalId candidate (obj + kEntityDataGlobalIdFieldOffset ->
  // + kLogicDataGlobalIdFieldOffset) and to walk EVERY component slot with the
  // ent3 runtime criteria. It is set by the live validator only; 0 means the
  // record carries no address (legacy paths keep the old behaviour).
  std::uint64_t address = 0;

  // identity / position
  bool native_id_ok = false;
  std::int32_t native_object_id = 0;
  bool owner_ok = false;
  std::int32_t owner = -1;
  bool position_ok = false;
  std::int32_t x = 0;
  std::int32_t y = 0;
  char position_reason[48] = {};
  bool target_position_ok = false;
  bool target_reference_read = false, target_reference_validated = false, target_reference_resolved = false;
  std::uint64_t target_reference_address = 0;
  std::int32_t target_reference_owner = -1, target_reference_native_id = 0;

  std::int32_t target_x = 0, target_y = 0;

  // class
  bool vptr_ok = false;
  std::uint64_t vptr = 0;
  bool vptr_in_image = false;
  bool test_only_vtable = false;
  bool class_offset_ok = false;
  std::int64_t class_vptr_offset = 0;
  bool class_family_ok = false;
  std::int32_t class_family = 0;
  char class_reason[64] = {};

  // components / hitpoints
  bool components_ok = false;
  std::uint32_t component_count = 0;
  std::uint32_t component_capacity = 0;
  std::uint32_t hitpoint_slot = 0;
  bool backlink_ok = false;
  bool engine_type_ok = false;
  std::int32_t engine_type = 0;
  std::int64_t hp_component_vptr_offset = 0;
  std::int64_t hp_type_getter_offset = 0;
  std::int64_t auxiliary_vptr[2] = {}, auxiliary_getter[2] = {};
  bool attack_stage_ok = false;
  std::int32_t attack_stage = 0;
  bool effects_header_ok = false;
  std::int32_t effects_count = 0;
  bool effects_children_ok = false;
  bool invisible_count_ok = false;
  std::int32_t invisible_count = 0;
  ObservedEffect effects[kObservedMaxEffects] = {};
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
  
  // NativeProjectileReadStatus). NotApplicable is "this class is not a
  // projectile"; Invalid is "it IS one and its data failed validation".
  ObservedProjectileReadStatus projectile_status = ObservedProjectileReadStatus::NotApplicable;
  ObservedEntityResource resource = {};
  // G-04: the three decoded action-owned runtimes (Android 3610-3708,
  // 3784-3948, 3986-4074). Status keeps NotApplicable (no such runtime in
  // the queue) apart from Invalid (one was found and failed its bounds).
  NativePeriodicAttackModifierStateView periodic_attack_modifier = {};
  NativePeriodicAttackModifierReadStatus periodic_attack_modifier_status =
      NativePeriodicAttackModifierReadStatus::NotApplicable;
  NativeCaptureRuntimeStateView capture_runtime = {};
  NativeCaptureRuntimeReadStatus capture_runtime_status = NativeCaptureRuntimeReadStatus::NotApplicable;
  NativeThresholdRelocationStateView threshold_relocation = {};
  NativeThresholdRelocationReadStatus threshold_relocation_status =
      NativeThresholdRelocationReadStatus::NotApplicable;
  phase_base::Snapshot phase_base = {};
  phase_decay::Snapshot phase_decay = {};
  bool phase_decay_attempted = false;
  phase_movement::Snapshot phase_movement = {};
  phase_effective::Snapshot phase_effective = {};
  ObservedActionRuntime action_runtime = {};
  bool inventory_valid = false, raw_identity_valid = false;
  std::int32_t native_object_index = -1, native_secondary_index = -1;
  std::uint32_t inventory_count = 0, inventory_capacity = 0;
  ObservedComponent inventory[64] = {};
  bool hp_ok = false;
  bool hp_absent_verified = false;
  bool shield_ok = false;
  std::int32_t shield_current = 0, shield_max = 0;
  std::int32_t hp = 0;
  std::int32_t max_hp = 0;
  bool hp_equals_max_hp = false;
  char hp_reason[64] = {};

  // extra evidence fields (nullable)
  bool card_id_ok = false;
  std::int32_t card_id = 0;
  std::int32_t card_id_raw = 0;  // what +0xac really held (diagnostic)
  bool card_id_is_sentinel = false;
  bool card_id_unavailable = false;
  char card_id_reason[128] = {};
  bool data_global_id_ok = false;
  std::int64_t data_global_id = 0;
  char data_global_id_reason[128] = {};
  bool class_discriminator_ok = false;
  std::int32_t class_discriminator = 0;
};

struct EntitySummary {
  std::uint32_t slot_count = 0;       // kTowerArraySlotCount when located
  std::uint32_t slots_read = 0;
  std::uint32_t slots_empty = 0;
  std::uint32_t slots_unreadable = 0;
  std::uint32_t validated = 0;
  bool container_vptr_ok = false;
  bool container_vptr_test_only = false;
  std::int64_t container_vptr_offset = 0;
  bool enumeration_ok = false;
  char enumeration_reason[160] = {};
  bool fixture = false;
  // task-51: the five world candidates are NOT always equivalent (task-44
  // ERRATA 34.1 measured a round where only world+0x238 resolved). The encoder
  // tries them in order and records which one was adopted, plus why each failed.
  std::uint32_t candidates_tried = 0;
  char entry_used[64] = {};                          // e.g. "world+0x98->X+0x150"
  char candidate_reason[5][128] = {};                // per candidate, in order
  // task-65: authoritative `om` enumeration (mgr+0xa8 -> world+0xe0 ->
  // player0+0x10 -> om{+0x08,+0x10,+0x14}). `live` marks this path.
  bool live = false;
  bool om_triple_ok = false;
  std::uint32_t om_count = 0;
  std::uint32_t om_capacity = 0;
  
  // CRTF player-runtime reader scans the FULL manager count for its owner-root and
  // ability references (Android read_native_player_runtime), so it needs the real
  // object-manager and vector addresses, not just the 256-record projection.
  std::uint64_t om_address = 0;
  std::uint64_t object_vector = 0;
};

// ============================================================================
// Ported Android code units. Each helper is the exact Android algorithm from
// FirstLight_CR/native_runner/probe/cr_replay_probe.cpp (or the matching
// *_runtime_telemetry.inc) run on the iOS read primitives; nothing is inferred
// from an anchor when the Android original used a fixed field offset.
// ============================================================================


// (zero is rejected AT READ TIME), owner@0x78, objectIndex@0x94,
// secondaryIndex@0x98. Named EntityNativeIdentityView because
// probe_resident_multimatch.h already owns the name NativeEntityIdentityView
// for its host-ops signature; the fields and semantics are identical.
struct EntityNativeIdentityView {
  std::uint32_t native_object_id = 0;
  std::int32_t owner = 0;
  std::int32_t object_index = 0;
  std::int32_t secondary_index = 0;
};
bool read_native_entity_identity(std::uint64_t object, EntityNativeIdentityView *result);


// vector base, so objects[slot] is *(object_vector + slot*8). True only when
// exactly one slot holds `object` AND exactly one slot holds `native_object_id`,
// and every non-null slot exposes a readable non-zero id.
bool native_object_id_is_unique_in_vector(std::uint64_t object, std::uint64_t object_vector,
                                          std::int32_t object_count, std::uint32_t native_object_id);


// range, exact vtable offset, exact kind-getter slot target, and finally
// getter(object) == expected_kind (the result check iOS was missing).
bool validate_exact_game_object_kind(std::uint64_t object, std::size_t readable_size,
                                     std::int64_t expected_vtable_offset,
                                     std::int64_t expected_getter_offset, std::int32_t expected_kind);


// maxHp@+0x14; false unless the vector meta is sane and maxHp >= 0.
bool read_hitpoints(std::uint64_t object, std::int32_t *hitpoints, std::int32_t *maximum_hitpoints);


// an expected slide-free offset parameter (image base is the lower bound).
bool vtable_offset_is(std::uint64_t object, std::int64_t expected_offset);


// the Android reader copies out of an action data object.
struct ActionMovementIdentity {
  std::int64_t action_class_vtable_offset = 0;
  std::uint32_t action_data_global_id = 0;
  std::int32_t action_name_size = 0;
  char action_name[129] = {};
};
bool read_action_movement_identity(std::uint64_t action_data, ActionMovementIdentity *result);


// objectData@0x48 with the Android readability precondition; data global id
// @0x40 with a zero-result rejection.
std::uint64_t remaining_object_data(std::uint64_t object);
bool remaining_data_global_id(std::uint64_t data, std::int32_t *result);

// Enumerates and validates up to kMaxEntitySlots entities reachable from
// `manager`. Returns the number of records written to `out` (which equals
// summary.slot_count when the enumeration chain itself succeeded).
std::uint32_t enumerate_entities(std::uint64_t manager, EntityRecord *out, std::uint32_t max_records,
                                 EntitySummary *summary);

// task-65: the AUTHORITATIVE enumeration (task-56 ruling). Reached from `world`
// only; `mgr` is used for nothing here. Reports world/player/om failures as a
// named enumeration_reason and returns 0 -- never a fabricated entity. The old
// world+0x98 chain above is LEGACY (fixture/explicit vector only).
std::uint32_t enumerate_entities_om(std::uint64_t world, EntityRecord *out, std::uint32_t max_records,
                                    EntitySummary *summary, std::int32_t capture_tick = -1);


// captures world -> om{+0x08 vector, +0x10 cap, +0x14 count} once and then
// enumerates exactly that tuple. Passing the capture here makes the walker
// use the caller's owner instead of reading the manager again; the world
// entry above remains the only graph reader for the collect paths.
struct EntityOmCapture {
  std::uint64_t world = 0;
  std::uint64_t object_manager = 0;
  std::uint64_t objects = 0;
  std::uint32_t capacity = 0;
  std::uint32_t count = 0;
};
std::uint32_t enumerate_entities_om(const EntityOmCapture &capture, EntityRecord *out,
                                    std::uint32_t max_records, EntitySummary *summary,
                                    std::int32_t capture_tick = -1);
// G-04 (Android cr_replay_probe.cpp:3610-3708, 3784-3948, 3986-4074).
// objects is the raw OM vector of the SAME capture; the Android bounded
// entity-reference resolution scans that one vector, never a second capture.
NativePeriodicAttackModifierReadStatus read_native_periodic_attack_modifier_state(
    std::uint64_t object, std::uint64_t objects, std::int32_t object_count,
    NativePeriodicAttackModifierStateView *result);
NativeCaptureRuntimeReadStatus read_native_capture_runtime_state(
    std::uint64_t object, std::uint64_t objects, std::int32_t object_count,
    NativeCaptureRuntimeStateView *result);
NativeThresholdRelocationReadStatus read_native_threshold_relocation_state(
    std::uint64_t object, NativeThresholdRelocationStateView *result);

// The records of the last successful enumeration (for the criteria / JSON).
const EntityRecord *last_entities(std::uint32_t *count);
const EntitySummary *last_entity_summary();

// Serializes the diagnostics view: {"slotCount":..,"validated":..,"slots":[..]}
void write_entity_slots_json(JsonWriter &json, const EntityRecord *records, std::uint32_t count,
                             const EntitySummary &summary);

}  // namespace crprobe
