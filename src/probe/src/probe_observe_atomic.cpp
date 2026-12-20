// Includes code adapted from FL Royale and FirstLight CR (Apache-2.0).
// Modified for the FL Royale iOS port.

#include "probe_review_scope.h"
#include "probe_observe_atomic.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include "probe_dagger_runtime.h"
#include "probe_dagger_carrier.h"
#include "probe_eta_image_verify.h"

#include "probe_engine_bridge.h"
// C19-B D-11.2: EtaProviderState / eta_provider_state for the epoch-begin
// provider re-read and the remaining install path inside probe_observe_telemetry.inc.
#include "probe_combat_eta.h"  // IWYU pragma: keep (used in probe_observe_telemetry.inc)
#include "probe_local_session.h"  // IWYU pragma: keep (event-delta cursor in probe_observe_telemetry.inc)
#include "probe_image_identity.h"  // IWYU pragma: keep (used in probe_observe_telemetry.inc)
#include "probe_provider_gate.h"  // IWYU pragma: keep (used in probe_observe_telemetry.inc)
#include "probe_log.h"
#include "probe_observe.h"
#include "probe_observe_entities.h"
#include "probe_observe_live.h"
#include "probe_observe_live_fixture.h"
// C11/R-A: the resident host binds the tower-runtime and CRTF accessors that
// live in this TU's anonymous namespace.  Types only; no implementation is
// pulled in by this include.
#include "probe_resident_multimatch.h"
// B05/C01: the granted remaining carrier leaves and the accepted combat
// carrier rows. Included at global scope so the anonymous-namespace fragment
// sees crprobe::remaining_carrier / crprobe::combat_carrier.
#include "probe_remaining_carrier_generated.h"
#include "probe_combat_carrier_generated.h"

namespace crprobe {
namespace {

// ---------------------------------------------------------------------------
// contract literals (cr_native_env.py:51-64)
// ---------------------------------------------------------------------------
constexpr const char *kAtomicSchema = "native-observation-capture.v1";
constexpr const char *kRichSchema = "native-rich-telemetry.v3";
constexpr std::int64_t kMaxObjects = 256;         // MAX_OBSERVATION_OBJECTS
constexpr std::int64_t kMaxComponentSlots = 64;   // MAX_NATIVE_COMPONENT_SLOTS
constexpr std::int64_t kMaxNativeObjectId = 0xFFFFFFFFll;
constexpr std::int32_t kEntityKeyTag = -2;        // NATIVE_OBJECT_ID_ENTITY_KEY_TAG
constexpr std::uint32_t kMaxComponentWalk = 64;   // kMaxComponentsPerObject
// Match the bounded ordinary projection. Larger captures still refuse truncation.
// Effect-bearing scratch objects are heap-owned, not server-thread stack allocations.
constexpr std::uint32_t kMaxAtomicObjects = kAtomicMaxOrdinaryObjects;
constexpr std::int64_t kImageWindow = 0x40000000;

// ent3 runtime family (ERRATA §57.5 / ipa-entities3): the SAME anchors
// validate_object_live() uses, so the two views cannot drift.
constexpr const char *kLiveComponents = "kLiveEntityComponentsOffset";
constexpr const char *kLiveComponentsCap = "kLiveEntityComponentsCapacityOffset";
constexpr const char *kLiveComponentsCount = "kLiveEntityComponentsCountOffset";
constexpr const char *kLiveBacklink = "kLiveComponentBacklinkOffset";
constexpr const char *kLiveHitpointSlot = "kLiveComponentHitpointSlot";
constexpr const char *kLiveEngineTypeSlot = "kLiveComponentEngineTypeVtableOffset";
constexpr const char *kLiveEngineType = "kLiveComponentEngineType";
constexpr const char *kDataGlobalId = "kEntityDataGlobalIdFieldOffset";
constexpr const char *kLogicDataGlobalId = "kLogicDataGlobalIdFieldOffset";
// The four rich status strings (RICH_TELEMETRY_STATUS_ENUM).
constexpr const char *kAuthoritative = "authoritative";
constexpr const char *kDerived = "derived";
constexpr const char *kUnavailable = "unavailable";

struct ComponentView {
  std::uint32_t slot = 0;
  std::uint64_t address = 0;  // component object address (original readers re-check it)
  bool present = false;
  bool backlink_ok = false;
  bool type_valid = false;
  bool slot_matches_type = false;  // Android slotMatchesType: engineType == slot
  std::int32_t engine_type = 0;
  bool vtable_offset_ok = false;
  std::int64_t vtable_libg_offset = 0;
  bool getter_offset_ok = false;
  std::int64_t type_getter_libg_offset = 0;
  char reason[96] = {};
};

struct ObjectView {
  std::uint32_t slot = 0;
  std::uint64_t address = 0;  // engine address, for diagnostics only
  // "ordinary" projection
  std::int32_t native_object_id = 0;
  std::int32_t owner = -1;
  std::int32_t object_index = 0;
  std::int32_t secondary_index = -1;
  std::int32_t card_id = -1;
  // CU-000070: the engine's -1 card sentinel is only meaningful when the word
  // was actually measured. An unread EntityRecord.card_id is also -1, so the
  // read status must travel with the projected value.
  bool card_id_ok = false;
  bool card_id_sentinel = false;
  std::int32_t x = 0;
  std::int32_t y = 0;
  bool hp_known = false;
  std::int32_t hp = 0;
  std::int32_t max_hp = 0;
  // "rich" projection (equal to the ordinary one unless the TEST-ONLY knob breaks it)
  std::int32_t rich_native_object_id = 0;
  std::int32_t rich_owner = -1;
  std::int32_t rich_object_index = 0;
  std::int32_t rich_secondary_index = -1;
  std::int32_t rich_card_id = -1;
  bool target_position_ok = false;
  bool target_reference_read = false, target_reference_validated = false, target_reference_resolved = false;
  std::uint64_t target_reference_address = 0;
  std::int32_t target_reference_owner = -1, target_reference_native_id = 0;

  std::int32_t target_x = 0, target_y = 0;
  bool shield_ok = false, attack_stage_ok = false, effects_valid = false;
  bool invisible_count_ok = false;
  std::int32_t invisible_count = 0;
  std::int32_t shield_current = 0, shield_max = 0, attack_stage = 0;
  std::uint32_t effects_count = 0;
  ObservedEffect effects[kObservedMaxEffects] = {};
  ObservedProjectile projectile = {};
  ObservedEntityResource resource = {};
  // G-04: decoded runtimes (null is emitted unless the status is Valid, the
  // same predicate Android's item_json.optional uses).
  NativePeriodicAttackModifierStateView periodic_attack_modifier = {};
  NativePeriodicAttackModifierReadStatus periodic_attack_modifier_status =
      NativePeriodicAttackModifierReadStatus::NotApplicable;
  NativeCaptureRuntimeStateView capture_runtime = {};
  NativeCaptureRuntimeReadStatus capture_runtime_status = NativeCaptureRuntimeReadStatus::NotApplicable;
  NativeThresholdRelocationStateView threshold_relocation = {};
  NativeThresholdRelocationReadStatus threshold_relocation_status =
      NativeThresholdRelocationReadStatus::NotApplicable;
  bool runtime_paths_verified = false;
  bool has_global_id = false;
  std::int64_t data_global_id = 0;
  bool components_valid = false;
  std::uint32_t component_count = 0;
  std::uint32_t component_capacity = 0;
  std::uint32_t components_walked = 0;
  char components_reason[96] = {};
  ComponentView components[kMaxComponentWalk];
  // Phase snapshots measured by the SAME collect() pass (probe_observe.cpp).
  phase_base::Snapshot phase_base = {};
  phase_decay::Snapshot phase_decay = {};
  phase_movement::Snapshot phase_movement = {};
  phase_effective::Snapshot phase_effective = {};
  // Static class identity, from the object vptr against the generated table.
  bool object_vptr_ok = false;
  std::int64_t object_vptr_offset = 0;
  bool object_kind_known = false;
  std::int32_t object_kind = 0;
  // LogicCharacter state field (proved by the StateSetter disassembly).
  bool character_state_known = false;
  std::int32_t character_state = 0;
  // Value-owned projection of a validated source-ID ring record, never an
  // Entity pointer reinterpreted as an Action. Filled before serialization.
  bool tower_record_present = false;
  std::int32_t tower_record_tick = -1;
  bool dagger_ok = false;
  std::int32_t dagger_charge_count = 0, dagger_max_charge_count = 0;
  std::int32_t dagger_recharge_elapsed_ms = 0, dagger_recharge_duration_ms = 0;
  bool chef_ok = false;
  std::int32_t chef_start_delay_remaining_ms = 0, chef_start_delay_duration_ms = 0;
  std::int32_t chef_cooking_contribution = 0, chef_contribution_needed = 0;
  std::int32_t chef_throw_delay_remaining_ms = 0;
  bool chef_target_known = false;
  std::int32_t chef_target_native_object_id = 0;
  // Action-owned runtime summary from the entity pass optional queue scan.
  ObservedActionRuntime action_runtime = {};
  // Type-0 attack component: address and measured dash cooldown (+0x40).
  bool special_component_ok = false;
  std::uint64_t special_component_address = 0;
  bool special_cooldown_ok = false;
  std::int32_t special_cooldown_ms = 0;
};

struct Capture {
  const char* combat_event_json = nullptr; // scoped heap owned by encoder
  std::uint64_t manager = 0;
  std::uint64_t world = 0;
  std::int64_t tick = 0;
  std::uint64_t steps = 0;
  std::int64_t generation = 0;
  std::int64_t state_epoch = 0;
  bool fixture = false;
  bool tick_unverified = false;
  bool players_live = false;
  std::int32_t player_elixir_raw[2] = {};
  std::int32_t player_crowns_raw[2] = {};
  std::int64_t player_account_id[2] = {};
  AtomicOrdinaryPlayerCards player_cards[2];
  std::uint32_t om_count = 0;
  std::uint32_t snapshot_handles = 0;
  std::int32_t queued_commands = -1;
  std::uint32_t count = 0;
  std::uint32_t slots_rejected = 0;
  ObjectView objects[kMaxAtomicObjects];
  // TEST-ONLY breaking switches (never set outside the armed live fixture).
  bool break_drop_rich = false;
  bool break_status = false;
  bool break_mismatch = false;
  // A5: measured combat-envelope facts that will be written, so the honesty
  // self-check evaluates the REAL payload (shape A defaults, or the producer).
  // CU-000406 tower envelope facts are read from the live tower globals inside
  // write_tower_envelope, matching the Android write-time read; they are not
  // frozen into this capture.
  bool combat_installed = false;
  bool combat_attested = false;
  bool combat_complete = true;
  bool combat_events_empty = true;
  unsigned long long combat_rejected = 0;
  // Engine battle-result words, rooted on the SAME world object the Android
  // reference reads (cr_replay_probe.cpp:2631-2632 read_battle_result):
  //   finalized        = *(u8)(world+0x1e0) != 0
  //   world_result_raw = *(i32)(world+0x1b8)   (-1 == the engine ended with no winner)
  // Emitted on the ordinary projection so the AI terminal contract
  // (native_runner/battle_env.py:1417 _terminal) can see the engine's own end.
  bool battle_result_readable = false;
  bool battle_finalized = false;
  std::int32_t world_result_raw = -1;
};

struct SelfCheckResult {
  const char *name;
  bool pass;
  char detail[192];
};

constexpr std::uint32_t kMaxChecks = 24;
SelfCheckResult g_checks[kMaxChecks] = {};
std::uint32_t g_check_count = 0;
bool g_last_ok = false;
char g_last_failure[64] = {};
char g_last_break[32] = {};

void record_check(const char *name, bool pass, const char *detail) {
  if (g_check_count >= kMaxChecks) return;
  SelfCheckResult &entry = g_checks[g_check_count++];
  entry.name = name;
  entry.pass = pass;
  std::snprintf(entry.detail, sizeof(entry.detail), "%s", detail != nullptr ? detail : "");
}

void note_failure(const char *name) {
  if (g_last_failure[0] == '\0') std::snprintf(g_last_failure, sizeof(g_last_failure), "%s", name);
}

// ---------------------------------------------------------------------------
// declaration tables -- the two "declaration faces". Both must be REPRODUCED
// literally (cr_native_env.py:1996-2098); neither is cross-checked against any
// engine reading (:2068-2070), which is exactly why the truth has to live in
// source/validation/confidence/failClosed, not in the status string.
// ---------------------------------------------------------------------------
struct Decl {
  const char *name;
  const char *status;
  const char *source;
  const char *validation;
  const char *confidence;
  bool fail_closed;  // retained for the declaration table; wire failClosed is always true
};

const Decl kCapabilities[] = {
    {"entityCore", kAuthoritative,
     "om vector + nativeObjectId@+0x08/owner@+0x78/x@+0x7c/y@+0x80 (ent3 runtime family)",
     "read in the same capture pass that produced ordinary; five-tuple cross-checked",
     "high: runtime-evidenced offsets", false},
    {"targetCoordinates", kAuthoritative, "native base entity independent84/88", "ctor/setter61d9bc; independent moving-unit runtime; same collect", "high: measured native source", false},
    {"targetEntity", kAuthoritative, "verified type0 class14288e8 component10", "null or pointer/nativeID unique in same vector; Giant null to enemy tower runtime", "high: measured native source", false},
    {"hitpoints", kAuthoritative,
     "components[hitpointSlot]+0x10/+0x14 after the backlink+getter triple check",
     "hp/maxHp emitted as a pair, 0<=hp<=maxHp", "high", false},
    {"componentInventory", kAuthoritative,
     "object+0x18 array / +0x20 capacity / +0x24 count (ent3 runtime family)",
     "count<=capacity<=64, slots contiguous, per-slot backlink == object", "high", false},
    {"shield", kAuthoritative, "verified HP type2 current28/max2c", "DarkPrince150->42/max150 while HP750; no unknown HP class accepted", "high: measured native source", false},
    {"attackSequenceStage", kAuthoritative, "verified type0 component20", "native sequence0..255; InfernoDragon0->1->2", "high: measured native source", false},
    {"buffs", kAuthoritative, "verified type3 component18/20/24 and Buff child8/18/38", "bounded64; exact Buff class; measured UTF8/time/unique source; Freeze+Invisibility expiry", "high: measured native source", false},
    {"debuffs", kUnavailable, "contract-declared", "the v3 validator requires unavailable", "declared", true},
    {"slow", kDerived, "phaseRuntime observation producer (objects[].phaseRuntime; phase events)",
     "derived only from the same-collect phase snapshot and measured phase edges", "high: measured phase state", false},
    {"rage", kDerived, "phaseRuntime observation producer (objects[].phaseRuntime; phase events)",
     "derived only from the same-collect phase snapshot and measured phase edges", "high: measured phase state", false},
    {"stun", kDerived, "phaseRuntime observation producer (objects[].phaseRuntime; phase events)",
     "derived only from the same-collect phase snapshot and measured phase edges", "high: measured phase state", false},
    {"freeze", kDerived, "phaseRuntime observation producer (objects[].phaseRuntime; phase events)",
     "derived only from the same-collect phase snapshot and measured phase edges", "high: measured phase state", false},
    {"attackPhase", kDerived, "phaseRuntime observation producer (objects[].phaseRuntime; phase events)",
     "derived only from the same-collect phase snapshot and measured phase edges", "high: measured phase state", false},
    {"deployPhase", kDerived, "phaseRuntime observation producer (objects[].phaseRuntime; phase events)",
     "derived only from the same-collect phase snapshot and measured phase edges", "high: measured phase state", false},
    {"chargeStage", kDerived, "phaseRuntime observation producer (objects[].phaseRuntime; phase events)",
     "derived only from the same-collect phase snapshot and measured phase edges", "high: measured phase state", false},
    {"sourceEntity", kUnavailable, "contract-declared", "the v3 validator requires unavailable", "declared", true},
    {"projectile", kDerived, "verified kind4 class1423740 + measured native telemetry", "null iff not-projectile; matching projectile fully read or refusal", "measured conditional path", false},
    {"impact", kUnavailable, "contract-declared", "the v3 validator requires unavailable", "declared", true},
    {"visibility", kUnavailable, "contract-declared", "the v3 validator requires unavailable", "declared", true},
    {"invisibility", kAuthoritative, "verified type3 component34", "counter0..active count; native add/remove conditional Buff108; Ghost1->0", "high: measured native source", false},
    {"abilityRuntime", kDerived, "original bounded controller reader and same-vector capture",
     "original controller/charges/cooldown/member schema; invalid reads remain null", "none: declared", true},
    {"evolutionRuntime", kDerived, "same-collect original evolution slot reader", "original eight-slot decoder; invalid reads remain null",
     "none: declared", true},
    // Derived describes the wire contract, not producer readiness. The
    // envelope remains uninstalled until a post-original carrier is present.
    {"towerTroopRuntime", kDerived, "validated source-ID ring record owned by this capture",
     "unique entity identity and epoch; no native reread in serializer", "post-original producer not installed", false},
};
constexpr std::uint32_t kCapabilityCount = sizeof(kCapabilities) / sizeof(kCapabilities[0]);

// Android build_rich_observation_json writes the two declaration faces in
// this literal order (cr_replay_probe.cpp:4974-5248). The tables above keep
// their one-entry-per-declaration grouping; this order array is the wire
// ordering the original body actually emits.
constexpr const char *kCapabilityOrder[] = {
    "entityCore", "targetCoordinates", "hitpoints", "componentInventory", "shield",
    "attackSequenceStage", "buffs", "debuffs", "slow", "rage", "stun", "freeze",
    "attackPhase", "deployPhase", "chargeStage", "targetEntity", "sourceEntity",
    "projectile", "impact", "visibility", "invisibility", "abilityRuntime",
    "evolutionRuntime", "towerTroopRuntime",
};

const Decl kProvenance[] = {
    {"entityKey", kDerived, "original key [native owner,-2,nativeObjectId]", "unique measured native identity; no compacted-slot key", "high: deterministic identity projection", false},
    {"slot", kDerived, "object-vector-index", "bounded-object-vector", "high", true},
    {"nativeObjectId", kAuthoritative, "object+0x08 (ent3 runtime family)", "read for every emitted object", "high",
     false},
    {"dataGlobalId", kAuthoritative, "verified entity48 to LogicData40", "proved class/data type cross-check; same collect, never candidate scalar", "high: measured native source", false},
    {"owner", kAuthoritative, "object+0x78 (ent3 runtime family)", "read for every emitted object; five-tuple cross-checked",
     "high: measured native source", false},
    {"cardId", kAuthoritative, "object+0xac (ent3 runtime family)", "read for every emitted object; the engine's -1 sentinel preserved",
     "high: measured native source", false},
    {"x", kAuthoritative, "object+0x7c (ent3 runtime family)", "read for every emitted object", "high: measured native source",
     false},
    {"y", kAuthoritative, "object+0x80 (ent3 runtime family)", "read for every emitted object", "high: measured native source",
     false},
    {"targetX", kAuthoritative, "object+0x84 (ent3 runtime family)", "coordinate-only; not a target entity",
     "high: measured native source", false},
    {"targetY", kAuthoritative, "object+0x88 (ent3 runtime family)", "coordinate-only; not a target entity",
     "high: measured native source", false},
    {"targetEntityKey", kAuthoritative, "verified type0 component10", "original [owner,-2,nativeID]; unique current-vector identity", "high: measured native source", false},
    {"targetEntityValidated", kDerived, "derived from measured target reference", "true for read null or unique validated member, false for absent/invalid path", "high: measured native source", false},
    {"objectIndex", kAuthoritative, "object+0x94 (ent3 runtime family)", "read for every emitted object",
     "high: measured native source", false},
    {"secondaryIndex", kAuthoritative, "object+0x98 (ent3 runtime family)", "read for every emitted object",
     "high: measured native source", false},
    {"hp", kAuthoritative, "type2 component+0x10 after backlink+getter triple check",
     "emitted only as a pair with maxHp; 0<=hp<=maxHp", "high", false},
    {"maxHp", kAuthoritative, "type2 component+0x14 after backlink+getter triple check",
     "emitted only as a pair with hp; nonnegative", "high", false},
    {"shield.current", kAuthoritative, "verified type2 component28", "known type/backlink and measured current/max", "high: measured native source", false},
    {"shield.max", kAuthoritative, "verified type2 component2c", "known class and original max initializer", "high: measured native source", false},
    {"attackSequenceStage", kAuthoritative, "verified type0 component20", "actual0..255, unreads null", "high: measured native source", false},
    {"activeEffects", kAuthoritative, "verified type3 entries", "all children decoded or entire array null; legitimate empty only count0", "high: measured native source", false},
    {"activeEffects.buffGlobalId", kAuthoritative, "verified Buff asset40", "exact vptr1408940 and getter4e0e30; nonzero ID", "high: measured native source", false},
    {"activeEffects.name", kAuthoritative, "verified Buff asset28 LibgString", "byte length4; inline threshold8; original UTF8; explicit JSON byte length", "high: measured native source", false},
    {"activeEffects.remainingMs", kAuthoritative, "verified child8", "native decrement50; measured five-step delta250; -1 preserved", "high: measured native source", false},
    {"activeEffects.sourceEntityKey", kAuthoritative, "verified child38 reference", "pointer/ID unique in same collect; actual both owner sources", "high: measured native source", false},
    {"activeEffects.sourceEntityValidated", kDerived, "derived same-vector reference validation", "null validated true; unresolved false; nonnull key only with validated identity", "high: measured native source", false},
    {"invisibleCount", kAuthoritative, "verified type3 counter34", "read0..entryCount; add/remove under Buff108; Ghost1->0", "high: measured native source", false},
    {"visibilityState", kDerived, "derived from measured invisibleCount", "invisible iff count>0; no observer-relative render claim", "high: measured native source", false},
    {"components.container", kAuthoritative, "object+0x18 array / +0x20 capacity / +0x24 count (ent3 runtime family)",
     "count-capacity-pointer bounds", "high", false},
    {"components.slots.present", kAuthoritative, "component-vector-entry", "bounded-component-vector", "high",
     false},
    {"components.slots.ownerBacklinkValid", kAuthoritative, "component+0x08", "equals-containing-object", "high",
     false},
    {"components.slots.vtableLibgOffset", kAuthoritative, "component vptr - image base (ent3 runtime family)",
     "emitted for every readable component", "medium: libg-base equality unverified", false},
    {"components.slots.typeGetterLibgOffset", kAuthoritative, "vtable+0x20 value - image base",
     "emitted for every readable component", "medium: libg-base equality unverified", false},
    {"components.slots.engineType", kAuthoritative, "([comp]+0x20)(comp) == 2 triple check",
     "engineType=2 only where the getter returned 2 AND the slot is the evidence hitpoint slot",
     "high for slot 2", false},
    {"components.slots.typeValid", kDerived, "engineType-validation", "all guards passed", "high", false},
    {"components.slots.slotMatchesType", kDerived, "slot-equals-engineType", "only when typeValid", "high", false},
    {"projectile", kDerived, "verified projectile class/kind4, data type10 and native fields100/108/110/120/124/170/189", "same-vector identity; drag sentinel only after measured data1b0<=0; invalid read refuses", "native runtime verified for ordinary arrows", false},
    {"projectile.projectileDataGlobalId", kDerived, "verified projectile class/kind4, data type10 and native fields100/108/110/120/124/170/189", "same-vector identity; drag sentinel only after measured data1b0<=0; invalid read refuses", "native runtime verified for ordinary arrows", false},
    {"projectile.sourceEntityKey", kDerived, "verified projectile class/kind4, data type10 and native fields100/108/110/120/124/170/189", "same-vector identity; drag sentinel only after measured data1b0<=0; invalid read refuses", "native runtime verified for ordinary arrows", false},
    {"projectile.targetEntityKey", kDerived, "verified projectile class/kind4, data type10 and native fields100/108/110/120/124/170/189", "same-vector identity; drag sentinel only after measured data1b0<=0; invalid read refuses", "native runtime verified for ordinary arrows", false},
    {"projectile.homingTargetEntityKey", kDerived, "verified projectile class/kind4, data type10 and native fields100/108/110/120/124/170/189", "same-vector identity; drag sentinel only after measured data1b0<=0; invalid read refuses", "native runtime verified for ordinary arrows", false},
    {"projectile.destination", kDerived, "verified projectile class/kind4, data type10 and native fields100/108/110/120/124/170/189", "same-vector identity; drag sentinel only after measured data1b0<=0; invalid read refuses", "native runtime verified for ordinary arrows", false},
    {"projectile.terminal", kDerived, "verified projectile class/kind4, data type10 and native fields100/108/110/120/124/170/189", "same-vector identity; drag sentinel only after measured data1b0<=0; invalid read refuses", "native runtime verified for ordinary arrows", false},
    {"projectile.nativePhase", kDerived, "verified projectile class/kind4, data type10 and native fields100/108/110/120/124/170/189", "same-vector identity; drag sentinel only after measured data1b0<=0; invalid read refuses", "native runtime verified for ordinary arrows", false},
    {"projectile.dragStage", kAuthoritative, "verified projectile class/kind4, data type10 and native fields100/108/110/120/124/170/189", "same-vector identity; drag sentinel only after measured data1b0<=0; invalid read refuses", "native runtime verified for ordinary arrows", false},
    {"entityResourceRuntime", kAuthoritative, "known Character entity48/config710, measured Ability1408830 and native104/108/entity1f0", "null only after original NotApplicable predicates; bounded valid resource emitted, failed read refused", "measured conditional path", false},
    {"periodicAttackModifierRuntime", kAuthoritative, "same-collect periodic-attack runtime/action-data vtables and measured field decoders", "owner-backlink;period/lifecycle/source/linger decoded; invalid read stays null", "high: measured native source", false},
    {"captureRuntime", kAuthoritative, "same-collect capture runtime/action-data vtables and measured vector decoders", "owner-backlink;bounded active/completed/elapsed vectors; invalid read stays null", "high: measured native source", false},
    {"thresholdRelocationRuntime", kAuthoritative, "same-collect threshold-relocation runtime/action-data vtables and measured field decoders", "owner-backlink;bounded thresholds; stage from threshold count; invalid read stays null", "high: measured native source", false},
    {"players.ownerRoot", kDerived, "canonical world player roots plus same-vector identity",
     "original validated owner-root key or verified nonmember null", "native owner-root and identity ABI", true},
    {"players.abilityRuntime", kDerived, "same-collect original champion-controller reader", "native bounds/owner/identity; invalid unavailable", "native controller ABI", true},
    {"players.abilityRuntime.buttonState", kDerived, "same-collect original champion-controller reader", "native bounds/owner/identity; invalid unavailable", "native controller ABI", true},
    {"players.abilityRuntime.cooldown", kDerived, "same-collect original champion-controller reader", "native bounds/owner/identity; invalid unavailable", "native controller ABI", true},
    {"players.abilityRuntime.charges", kDerived, "same-collect original champion-controller reader", "native bounds/owner/identity; invalid unavailable", "native controller ABI", true},
    {"players.evolutionRuntime", kDerived, "same-collect original evolution slot reader", "native progress2e8 and candidate284/2a8", "native evolution ABI", true},
    {"players.evolutionRuntime.cycle", kDerived, "native player2e8 progress and candidate284 requirement", "original bounded cycle arithmetic and ready predicate", "native evolution ABI", true},
    {"players.evolutionRuntime.playedForm", kUnavailable, "contract-declared", "validator requires unavailable",
     "declared", true},
    {"towerTroopRuntime", kDerived, "validated source-ID ring record owned by this capture",
     "original record tick; absent record stays null", "post-original producer not installed", false},
};
constexpr std::uint32_t kProvenanceCount = sizeof(kProvenance) / sizeof(kProvenance[0]);

// Original provenance emission order (cr_replay_probe.cpp:4988-5240).
constexpr const char *kProvenanceOrder[] = {
    "slot", "nativeObjectId", "entityKey", "owner", "cardId", "dataGlobalId", "x", "y",
    "targetX", "targetY", "targetEntityKey", "targetEntityValidated", "objectIndex",
    "secondaryIndex", "hp", "maxHp", "shield.current", "shield.max",
    "attackSequenceStage", "activeEffects", "activeEffects.buffGlobalId",
    "activeEffects.name", "activeEffects.remainingMs", "activeEffects.sourceEntityKey",
    "activeEffects.sourceEntityValidated", "invisibleCount", "visibilityState",
    "components.container", "components.slots.present", "components.slots.ownerBacklinkValid",
    "components.slots.vtableLibgOffset", "components.slots.typeGetterLibgOffset",
    "components.slots.engineType", "components.slots.typeValid",
    "components.slots.slotMatchesType", "projectile", "projectile.projectileDataGlobalId",
    "projectile.sourceEntityKey", "projectile.targetEntityKey",
    "projectile.homingTargetEntityKey", "projectile.destination", "projectile.terminal",
    "projectile.nativePhase", "projectile.dragStage", "entityResourceRuntime",
    "periodicAttackModifierRuntime", "captureRuntime", "thresholdRelocationRuntime",
    "players.ownerRoot", "players.abilityRuntime", "players.abilityRuntime.buttonState",
    "players.abilityRuntime.cooldown", "players.abilityRuntime.charges",
    "players.evolutionRuntime", "players.evolutionRuntime.cycle",
    "players.evolutionRuntime.playedForm", "towerTroopRuntime",
};

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------
bool anchor_value(const char *name, std::uint64_t *value) {
  const char *gap = "";
  return offset_lookup(name, value, &gap);
}

bool image_offset(std::uint64_t address, std::int64_t *offset) {
  EngineImage image;
  std::memset(&image, 0, sizeof(image));
  engine_image(&image);
  if (!image.located || address < image.base) return false;
  const std::int64_t value = static_cast<std::int64_t>(address - image.base);
  if (value < 0 || value >= kImageWindow) return false;
  if (offset != nullptr) *offset = value;
  return true;
}

// B-26/CU-000083: Android read_native_component_inventory requires PF_R on
// the vtable and PF_X on the type getter (FL-Royale/baseline/native_runner/
// probe/cr_replay_probe.cpp:3167-3177) before it dereferences either.
// image_offset() only proves the address is inside the image window; these
// queries are the iOS equivalents of PF_R/PF_X (read-only vm_region calls, no
// text write).
bool image_segment_readable(std::uint64_t address) {
  bool mapped = false;
  bool readable = false;
  return address_region_facts(address, &mapped, &readable, nullptr, nullptr) && mapped && readable;
}

bool image_segment_executable(std::uint64_t address) {
  bool mapped = false;
  bool executable = false;
  return address_region_facts(address, &mapped, nullptr, nullptr, &executable) && mapped && executable;
}

// Runtime telemetry rings (phase/special/action/character/visibility/remaining/
// tower-troop). Lives in its own .inc so the ring declarations, the honest
// envelope writer and the producer binding stay one unit.
#include "probe_observe_telemetry.inc"

// Reads obj+0x48 -> +0x10 and keeps the value only inside the contract window.
bool read_data_global_id(std::uint64_t object, std::int64_t *out, char *reason, std::size_t reason_size) {
  const char *why = "";
  std::uint64_t logic_data = 0;
  std::uint64_t raw = 0;
  if (!read_field(object, kDataGlobalId, 8, &logic_data, &why) || logic_data == 0) {
    std::snprintf(reason, reason_size, "object+0x48 logic-data pointer unreadable or null (%s)", why);
    return false;
  }
  if (!read_field(logic_data, kLogicDataGlobalId, 4, &raw, &why)) {
    std::snprintf(reason, reason_size, "*(logicData+0x10) unreadable (%s)", why);
    return false;
  }
  const std::int64_t value = static_cast<std::int64_t>(static_cast<std::int32_t>(static_cast<std::uint32_t>(raw)));
  if (value < 1 || value > kMaxNativeObjectId) {
    std::snprintf(reason, reason_size, "raw value %lld is outside 1..0xFFFFFFFF", static_cast<long long>(value));
    return false;
  }
  *out = value;
  std::snprintf(reason, reason_size, "candidate 0x48/0x10 (UNVERIFIED, ERRATA 57.5)");
  return true;
}

// Per-slot walk with the ent3 runtime criteria (backlink + typeGetter==2).
void read_component_slots(std::uint64_t object_address, std::uint64_t component_array, ObjectView *out) {
  std::uint64_t backlink_off = 0;
  std::uint64_t getter_slot = 0;
  std::uint64_t expected_type = 0;
  std::uint64_t hitpoint_slot = 0;
  if (!anchor_value(kLiveBacklink, &backlink_off) || !anchor_value(kLiveEngineTypeSlot, &getter_slot) ||
      !anchor_value(kLiveEngineType, &expected_type) || !anchor_value(kLiveHitpointSlot, &hitpoint_slot)) {
    std::snprintf(out->components_reason, sizeof(out->components_reason), "component-anchor-missing");
    return;
  }
  const std::uint32_t walked = out->component_count < kMaxComponentWalk ? out->component_count : kMaxComponentWalk;
  for (std::uint32_t index = 0; index < walked; ++index) {
    ComponentView &slot = out->components[index];
    slot.slot = index;
    std::uint64_t pointer = 0;
    if (!read_u64(component_array + static_cast<std::uint64_t>(index) * 8, &pointer) || pointer == 0) {
      std::snprintf(slot.reason, sizeof(slot.reason), "component-pointer-unreadable-or-null");
      continue;
    }
    slot.present = true;
    slot.address = pointer;
    std::uint64_t vptr = 0;
    std::uint64_t backlink = 0;
    if (read_u64(pointer, &vptr) && vptr != 0 && read_u64(pointer + backlink_off, &backlink) &&
        backlink == object_address) {
      slot.backlink_ok = true;
    } else {
      std::snprintf(slot.reason, sizeof(slot.reason), "component-backlink-mismatch");
    }
    std::int64_t vptr_offset = 0;
    // Android :3167-3171: the vtable must be a readable segment before its
    // +0x20 getter slot is dereferenced (PF_R).
    if (vptr != 0 && image_offset(vptr, &vptr_offset) && image_segment_readable(vptr)) {
      slot.vtable_offset_ok = true;
      slot.vtable_libg_offset = vptr_offset;
    }
    std::uint64_t getter = 0;
    // PF_R is the precondition for touching vtable+0x20: a vtable word that is
    // outside the image or not readable is never dereferenced (Android :3167-3173).
    if (slot.vtable_offset_ok && read_u64(vptr + getter_slot, &getter) && getter != 0) {
      std::int64_t getter_offset = 0;
      // Android :3173-3177: the getter must be executable before it becomes
      // typeGetterValid, and no virtual is invoked without that PF_X proof;
      // the direct-value short-circuit uses the same gate, so a non-code
      // vtable word can never become engineType.
      if (image_offset(getter, &getter_offset) && image_segment_executable(getter)) {
        slot.getter_offset_ok = true;
        slot.type_getter_libg_offset = getter_offset;
      }
      std::int32_t type = -1;
      std::uint32_t direct = 0;
      if (slot.getter_offset_ok && read_u32(vptr + getter_slot, &direct)) type = static_cast<std::int32_t>(direct);
      if (slot.getter_offset_ok && type != static_cast<std::int32_t>(expected_type)) {
        std::uint64_t result = 0;
        const char *call_reason = "";
        if (call_at(getter, CallShape::kU64OneArg, pointer, 0, &result, &call_reason)) {
          type = static_cast<std::int32_t>(result);
        }
      }
      // Android cr_replay_probe.cpp:3156-3185 read_native_component_inventory:
      // the engine's own component hash asserts the getter value is below 32, so
      // EVERY slot with a valid owner backlink, readable vtable and executable
      // getter that returns 0..31 is typeValid. slotMatchesType is the separate
      // (engineType == slot) projection, not part of the validity gate.
      if (type >= 0 && type < 32) {
        slot.engine_type = type;
        if (slot.backlink_ok && slot.vtable_offset_ok && slot.getter_offset_ok) {
          slot.type_valid = true;
          slot.slot_matches_type = type == static_cast<std::int32_t>(index);
          slot.reason[0] = '\0';
        } else if (slot.reason[0] == '\0') {
          std::snprintf(slot.reason, sizeof(slot.reason), "component-guards-incomplete");
        }
      } else if (slot.reason[0] == '\0') {
        std::snprintf(slot.reason, sizeof(slot.reason), "engine-type-out-of-range (getter=%d want 0..31)", type);
      }
    } else if (slot.reason[0] == '\0') {
      std::snprintf(slot.reason, sizeof(slot.reason), "engine-type-getter-unreadable");
    }
  }
  out->components_walked = walked;
  if (walked < out->component_count) {
    std::snprintf(out->components_reason, sizeof(out->components_reason),
                  "count=%u exceeds the local walk bound %u; container reported invalid", out->component_count,
                  kMaxComponentWalk);
  }
}

// ---------------------------------------------------------------------------
// self-check -- the gate that runs BEFORE anything reaches the wire
// ---------------------------------------------------------------------------
void self_check(const Capture &capture) {
  g_check_count = 0;
  g_last_failure[0] = '\0';
  char detail[192] = {};

  {
    std::snprintf(detail, sizeof(detail), "tick=%lld generation=%lld stateEpoch=%lld maxObjects=%lld schema=%s",
                  static_cast<long long>(capture.tick), static_cast<long long>(capture.generation),
                  static_cast<long long>(capture.state_epoch), static_cast<long long>(kMaxObjects), kAtomicSchema);
    const bool pass = capture.tick >= -1 && capture.generation >= 0 && capture.state_epoch >= 0;
    record_check("capture-identity", pass, detail);
    if (!pass) note_failure("capture-identity");
  }
  {
    const std::uint32_t rich_count =
        capture.break_drop_rich && capture.count > 0 ? capture.count - 1 : capture.count;
    std::snprintf(detail, sizeof(detail), "ordinary=%u rich=%u objects=%u truncated=false (bound %lld)",
                  capture.count, rich_count, capture.count, static_cast<long long>(kMaxObjects));
    const bool pass = capture.count == rich_count && capture.count <= static_cast<std::uint32_t>(kMaxObjects) &&
                      capture.count <= kMaxAtomicObjects;
    record_check("ordinary-rich-counts", pass, detail);
    if (!pass) note_failure("ordinary-rich-counts");
  }
  {
    bool contiguous = true;
    bool aligned = true;
    char first_bad[160] = {};
    for (std::uint32_t index = 0; index < capture.count; ++index) {
      const ObjectView &object = capture.objects[index];
      if (object.slot != index) contiguous = false;
      if (object.rich_native_object_id != object.native_object_id || object.rich_owner != object.owner ||
          object.rich_object_index != object.object_index ||
          object.rich_secondary_index != object.secondary_index || object.rich_card_id != object.card_id) {
        aligned = false;
        std::snprintf(first_bad, sizeof(first_bad),
                      "slot%u ordinary(nativeObjectId=%d owner=%d objectIndex=%d secondaryIndex=%d cardId=%d) vs "
                      "rich(nativeObjectId=%d owner=%d objectIndex=%d secondaryIndex=%d cardId=%d)",
                      index, object.native_object_id, object.owner, object.object_index, object.secondary_index,
                      object.card_id, object.rich_native_object_id, object.rich_owner, object.rich_object_index,
                      object.rich_secondary_index, object.rich_card_id);
      }
    }
    char span[64] = {};
    std::snprintf(span, sizeof(span), "slots 0..%u", capture.count == 0 ? 0 : capture.count - 1);
    record_check("slots-contiguous", contiguous, span);
    if (!contiguous) note_failure("slots-contiguous");
    record_check("identity-quintuple-aligned", aligned,
                 aligned ? "nativeObjectId/owner/objectIndex/secondaryIndex/cardId equal per slot" : first_bad);
    if (!aligned) note_failure("identity-quintuple-aligned");
  }
  {
    bool unique = true;
    char bad[160] = {};
    for (std::uint32_t i = 0; i < capture.count && unique; ++i) {
      const ObjectView &a = capture.objects[i];
      if (a.native_object_id < 1) {
        unique = false;
        std::snprintf(bad, sizeof(bad), "slot%u nativeObjectId=%d is not >= 1", i, a.native_object_id);
        break;
      }
      for (std::uint32_t j = i + 1; j < capture.count; ++j) {
        const ObjectView &b = capture.objects[j];
        if (a.native_object_id == b.native_object_id) {
          unique = false;
          std::snprintf(bad, sizeof(bad), "nativeObjectId=%d repeated at slots %u and %u", a.native_object_id, i, j);
          break;
        }
        if (a.owner == b.owner && a.native_object_id == b.native_object_id) {
          unique = false;
          std::snprintf(bad, sizeof(bad), "entityKey repeated at slots %u and %u", i, j);
          break;
        }
      }
    }
    record_check("identity-unique", unique, unique ? "nativeObjectId and entityKey are globally unique" : bad);
    if (!unique) note_failure("identity-unique");
  }
  {
    bool pair_ok = true;
    bool gid_ok = true;
    char bad[160] = {};
    for (std::uint32_t index = 0; index < capture.count; ++index) {
      const ObjectView &object = capture.objects[index];
      if (object.hp_known && (object.max_hp < 0 || object.hp < 0 || object.hp > object.max_hp)) {
        pair_ok = false;
        std::snprintf(bad, sizeof(bad), "slot%u hp=%d maxHp=%d", index, object.hp, object.max_hp);
      }
      if (!object.has_global_id || object.data_global_id < 1 || object.data_global_id > kMaxNativeObjectId) {
        gid_ok = false;
        std::snprintf(bad, sizeof(bad), "slot%u dataGlobalId missing or out of range", index);
      }
    }
    record_check("hitpoints-paired", pair_ok, pair_ok ? "hp/maxHp are both null or a valid measured pair" : bad);
    if (!pair_ok) note_failure("hitpoints-paired");
    record_check("dataGlobalId-in-range", gid_ok,
                 gid_ok ? "every object carries an int in 1..0xFFFFFFFF (candidate offset, marked unverified)" : bad);
    if (!gid_ok) note_failure("dataGlobalId-in-range");
  }
  {
    bool ok = true;
    char bad[160] = {};
    for (std::uint32_t index = 0; index < capture.count; ++index) {
      const ObjectView &object = capture.objects[index];
      if (object.components_valid) {
        if (!(object.component_count <= object.component_capacity &&
              object.component_capacity <= static_cast<std::uint32_t>(kMaxComponentSlots) &&
              object.components_walked == object.component_count)) {
          ok = false;
          std::snprintf(bad, sizeof(bad), "slot%u count=%u capacity=%u walked=%u", index, object.component_count,
                        object.component_capacity, object.components_walked);
        }
      } else if (object.components_walked != 0) {
        ok = false;
        std::snprintf(bad, sizeof(bad), "slot%u invalid container exposed %u slots", index, object.components_walked);
      }
    }
    record_check("component-container-bounds", ok, ok ? "0<=count<=capacity<=64 and len(slots)==count" : bad);
    if (!ok) note_failure("component-container-bounds");
  }
  {
    // ERRATA §56.1 predicate evaluated on the envelope that will actually be
    // written: measured values for the producer path, shape A otherwise. A ring
    // that is installed-but-unattested or incomplete fails its own gate here.
    const bool installed = capture.combat_installed;
    const bool attested = capture.combat_attested;
    const bool complete = capture.combat_complete;
    const bool events_empty = capture.combat_events_empty;
    const bool rejected_zero = capture.combat_rejected == 0;
    const char *status = capture.break_status ? kDerived : (installed ? kDerived : kUnavailable);
    const bool pass = (!installed || attested) && complete && std::strcmp(status, installed ? kDerived : kUnavailable) == 0 &&
                      (installed || events_empty) && rejected_zero;
    std::snprintf(detail, sizeof(detail), "installed=%d attested=%d status=%s complete=%d rejected=%llu events%s",
                  installed ? 1 : 0, attested ? 1 : 0, status, complete ? 1 : 0,
                  static_cast<unsigned long long>(capture.combat_rejected), events_empty ? "=[]" : "!=[]");
    record_check("combat-envelope-honest", pass, detail);
    if (!pass) note_failure("combat-envelope-honest");
  }
  {
    std::snprintf(detail, sizeof(detail), "%u capabilities", kCapabilityCount);
    record_check("capabilities-24", kCapabilityCount == 24, detail);
    if (kCapabilityCount != 24) note_failure("capabilities-24");
    std::snprintf(detail, sizeof(detail), "%u provenance names", kProvenanceCount);
    record_check("provenance-57", kProvenanceCount == 57, detail);
    if (kProvenanceCount != 57) note_failure("provenance-57");
    bool decl_ok = true;
    for (std::uint32_t index = 0; index < kCapabilityCount; ++index) {
      const Decl &decl = kCapabilities[index];
      if (decl.status == nullptr || decl.status[0] == '\0' || decl.source[0] == '\0' || decl.validation[0] == '\0' ||
          decl.confidence[0] == '\0') {
        decl_ok = false;
      }
    }
    for (std::uint32_t index = 0; index < kProvenanceCount; ++index) {
      const Decl &decl = kProvenance[index];
      if (decl.status == nullptr || decl.status[0] == '\0' || decl.source[0] == '\0' || decl.validation[0] == '\0' ||
          decl.confidence[0] == '\0') {
        decl_ok = false;
      }
    }
    record_check("declaration-records-complete", decl_ok,
                 decl_ok ? "every record carries non-empty status/source/validation/confidence + failClosed"
                         : "a declaration record is incomplete");
    if (!decl_ok) note_failure("declaration-records-complete");
  }
  {
    // Every emitted runtime ring must be the honest unavailable shape, and the
    // two rings that cannot be written (phase / tower troop) must stay
    // declared-unavailable rather than silently promoted.
    char ring_detail[192] = {};
    const bool ring_honest = runtime_telemetry_rings_honest(ring_detail, sizeof(ring_detail));
    record_check("runtime-rings-honest", ring_honest, ring_detail);
    if (!ring_honest) note_failure("runtime-rings-honest");
    // Declaration completeness for the ring table, and the anchor audit that
    // the response exposes: a ring without a schema/capacity/note is not a
    // declaration, and an omitted ring must say why it is omitted.
    bool audit_ok = true;
    char anchor_detail[192] = {};
    std::uint32_t located_total = 0;
    std::uint32_t declared_total = 0;
    for (std::uint32_t index = 0; index < kTelemetryRingCount; ++index) {
      const TelemetryRingSpec &spec = kTelemetryRings[index];
      const TelemetryRingAudit audit = telemetry_ring_audit(spec);
      located_total += audit.located;
      declared_total += spec.anchor_count;
      if (spec.schema == nullptr || spec.schema[0] == '\0' || spec.capacity <= 0 || spec.note == nullptr ||
          spec.note[0] == '\0') {
        audit_ok = false;
      }
      if (!spec.emitted && std::strstr(spec.note, "not emitted") == nullptr) audit_ok = false;
    }
    std::snprintf(anchor_detail, sizeof(anchor_detail), "%u rings declared, %u/%u ios anchors located",
                  kTelemetryRingCount, located_total, declared_total);
    record_check("runtime-ring-anchors", audit_ok && located_total <= declared_total, anchor_detail);
    if (!(audit_ok && located_total <= declared_total)) note_failure("runtime-ring-anchors");
  }
  g_last_ok = g_last_failure[0] == '\0';
}

// ---------------------------------------------------------------------------
// serialisation
// ---------------------------------------------------------------------------
// Android cr_replay_probe.cpp:4988-5240 fixed the declaration face to the
// wire enum {high,medium,none} and failClosed=true for every entry. The
// explanatory prose lives in source/validation; the wire value never carries
// it. This table preserves the exact original per-key value so a consumer that
// validates the enum sees the reference contract.
const char *decl_confidence_enum(const Decl &decl) {
  struct OriginalConfidence { const char *name; const char *value; };
  static const OriginalConfidence kOriginal[] = {
      {"slot", "high"}, {"nativeObjectId", "high"}, {"entityKey", "high"}, {"owner", "high"},
      {"cardId", "high"}, {"dataGlobalId", "high"}, {"x", "high"}, {"y", "high"},
      {"targetX", "high"}, {"targetY", "high"}, {"targetEntityKey", "high"},
      {"targetEntityValidated", "high"}, {"objectIndex", "high"}, {"secondaryIndex", "high"},
      {"hp", "high"}, {"maxHp", "high"}, {"shield.current", "high"}, {"shield.max", "high"},
      {"attackSequenceStage", "high"}, {"activeEffects", "high"},
      {"activeEffects.buffGlobalId", "high"}, {"activeEffects.name", "high"},
      {"activeEffects.remainingMs", "high"}, {"activeEffects.sourceEntityKey", "high"},
      {"activeEffects.sourceEntityValidated", "high"}, {"invisibleCount", "high"},
      {"visibilityState", "high"}, {"components.container", "high"},
      {"components.slots.present", "high"}, {"components.slots.ownerBacklinkValid", "high"},
      {"components.slots.vtableLibgOffset", "high"},
      {"components.slots.typeGetterLibgOffset", "high"},
      {"components.slots.engineType", "high"}, {"components.slots.typeValid", "high"},
      {"components.slots.slotMatchesType", "high"}, {"projectile", "medium"},
      {"projectile.projectileDataGlobalId", "medium"}, {"projectile.sourceEntityKey", "medium"},
      {"projectile.targetEntityKey", "medium"}, {"projectile.homingTargetEntityKey", "medium"},
      {"projectile.destination", "medium"}, {"projectile.terminal", "medium"},
      {"projectile.nativePhase", "medium"}, {"projectile.dragStage", "high"},
      {"entityResourceRuntime", "high"}, {"periodicAttackModifierRuntime", "high"},
      {"captureRuntime", "high"}, {"thresholdRelocationRuntime", "high"},
      {"players.ownerRoot", "medium"}, {"players.abilityRuntime", "medium"},
      {"players.abilityRuntime.buttonState", "medium"},
      {"players.abilityRuntime.cooldown", "medium"},
      {"players.abilityRuntime.charges", "medium"},
      {"players.evolutionRuntime", "medium"}, {"players.evolutionRuntime.cycle", "medium"},
      {"players.evolutionRuntime.playedForm", "none"}, {"towerTroopRuntime", "high"},
      {"entityCore", "high"}, {"targetCoordinates", "high"}, {"hitpoints", "high"},
      {"componentInventory", "high"}, {"shield", "high"}, {"buffs", "high"},
      {"debuffs", "none"}, {"slow", "high"}, {"rage", "high"}, {"stun", "medium"},
      {"freeze", "medium"}, {"attackPhase", "high"}, {"deployPhase", "high"},
      {"chargeStage", "high"}, {"targetEntity", "high"}, {"sourceEntity", "none"},
      {"impact", "none"}, {"visibility", "none"}, {"invisibility", "high"},
      {"abilityRuntime", "medium"}, {"evolutionRuntime", "medium"},
  };
  for (const OriginalConfidence &entry : kOriginal) {
    if (std::strcmp(entry.name, decl.name) == 0) return entry.value;
  }
  // No unlisted name is emitted; fail closed to the weakest valid enum.
  return "none";
}

void write_decl(JsonWriter &json, const Decl &decl) {
  json.field("status", decl.status);
  json.field("source", decl.source);
  json.field("validation", decl.validation);
  json.field("confidence", decl_confidence_enum(decl));
  // Android 4988-5240: every declaration is failClosed=true. The former
  // 'status is contract-forced' meaning is not this wire field.
  json.field("failClosed", true);
}

const Decl *find_decl(const Decl *table, std::uint32_t count, const char *name) {
  for (std::uint32_t index = 0; index < count; ++index) {
    if (std::strcmp(table[index].name, name) == 0) return &table[index];
  }
  return nullptr;
}

// Android build_rich_observation_json declaration faces are emitted in the
// source's literal order, not the table's grouping order.
void write_decl_face(JsonWriter &json, const Decl *table, std::uint32_t count, const char *const *order,
                     std::uint32_t order_count) {
  for (std::uint32_t index = 0; index < order_count; ++index) {
    const Decl *decl = find_decl(table, count, order[index]);
    if (decl == nullptr) continue;
    json.begin_object(decl->name);
    write_decl(json, *decl);
    json.end_object();
  }
}

bool write_combat_events(JsonWriter &json, const Capture &capture) {
  if (capture.combat_event_json != nullptr) return json.append("%s", capture.combat_event_json);
  // No precomputed body: the ring is still the only source. The original
  // never substitutes a fabricated 1/1/1/0/0 window when the eta boundary is
  // unavailable; it reports the real cursor and iterates only on identity.
  char *body = combat_events_ring_json(capture.manager, static_cast<std::uint32_t>(capture.generation),
                                       static_cast<std::uint32_t>(capture.state_epoch),
                                       static_cast<std::int32_t>(capture.tick), 1024 * 1024);
  if (body == nullptr) return false;
  const bool encoded = json.append("%s", body);
  std::free(body);
  return encoded;
}

void write_component(JsonWriter &json, const ComponentView &component) {
  json.element_object();
  json.field("slot", static_cast<long long>(component.slot));
  json.field("present", component.present);
  if (component.present) {
    json.field("ownerBacklinkValid", component.backlink_ok);
  } else {
    json.field("ownerBacklinkValid", nullptr);
  }
  if (component.vtable_offset_ok) {
    json.field("vtableLibgOffset", static_cast<long long>(component.vtable_libg_offset));
  } else {
    json.field("vtableLibgOffset", nullptr);
  }
  if (component.getter_offset_ok) {
    json.field("typeGetterLibgOffset", static_cast<long long>(component.type_getter_libg_offset));
  } else {
    json.field("typeGetterLibgOffset", nullptr);
  }
  if (component.type_valid) {
    json.field("engineType", static_cast<long long>(component.engine_type));
    json.field("typeValid", true);
    json.field("slotMatchesType", component.slot_matches_type);
  } else {
    json.field("engineType", nullptr);
    json.field("typeValid", false);
    json.field("slotMatchesType", nullptr);
  }
  json.end_object();
}

void write_components(JsonWriter &json, const ObjectView &object) {
  json.begin_object("components");
  json.field("valid", object.components_valid);
  json.field("count", static_cast<long long>(object.component_count));
  json.field("capacity", static_cast<long long>(object.component_capacity));
  json.begin_array("slots");
  if (object.components_valid) {
    for (std::uint32_t index = 0; index < object.components_walked; ++index) {
      write_component(json, object.components[index]);
    }
  }
  json.end_array();
  json.end_object();
}

// ===========================================================================
// G-04 serializers. Android cr_replay_probe.cpp:4549-4566 (periodic),
// 4464-4496 (capture), 4499-4517 (threshold relocation). Field order, labels
// and bounds are the Android ones; the only iOS-specific choice is the
// 3-word [owner, -2, nativeObjectId] entity key this file already emits for
// every other rich reference.
// ===========================================================================
bool append_native_periodic_attack_modifier_json(char *response, std::size_t response_size, std::size_t *used,
                                                 const NativePeriodicAttackModifierStateView &modifier) {
  JsonWriter json(response, response_size, used);
  json.begin_object();
  json.field("schema", "native-periodic-attack-modifier-runtime.v1");
  json.field("actionDataGlobalId", modifier.action_data_global_id);
  json.field("phase", core_replay_body::native_periodic_attack_modifier_phase_label(modifier.phase));
  json.field("periodAttacks", modifier.period_attacks);
  json.field("completedAttacks", modifier.completed_attacks);
  json.field("addedDamageRaw", modifier.added_damage_raw);
  json.field("lingerDurationMs", modifier.linger_duration_ms);
  json.field("lingerRemainingMs", modifier.linger_remaining_ms);
  json.field("sourceNativeObjectId", modifier.source_native_object_id);
  write_observed_reference(json, "sourceEntityKey", modifier.source);
  json.field("sourceResolved", modifier.source.validated && modifier.source.resolved);
  json.field("status", "authoritative");
  return json.end_object();
}

bool append_native_capture_runtime_json(char *response, std::size_t response_size, std::size_t *used,
                                        const NativeCaptureRuntimeStateView &capture) {
  JsonWriter json(response, response_size, used);
  json.begin_object();
  json.field("schema", "native-capture-runtime.v1");
  json.field("actionDataGlobalId", capture.action_data_global_id);
  json.field("phase", capture.target_count > 0            ? "active"
                      : capture.cooldown_remaining_ms > 0 ? "release_cooldown"
                                                          : "idle");
  json.field("dragDelayMs", capture.drag_delay_ms);
  json.field("grabPauseMs", capture.grab_pause_ms);
  json.field("captureDragTimeMs", capture.capture_drag_time_ms);
  json.field("configuredCooldownMs", capture.configured_cooldown_ms);
  json.field("cooldownRemainingMs", capture.cooldown_remaining_ms);
  json.field("hitFrequencyMs", capture.hit_frequency_ms);
  json.field("hitAccumulatorMs", capture.hit_accumulator_ms);
  json.field("completionResultCurrentUpdate", capture.completion_result_current_update);
  json.field("firstCaptureHandled", capture.first_capture_handled);
  json.begin_array("targets");
  for (std::int32_t index = 0; json.good() && index < capture.target_count; ++index) {
    const NativeCaptureTargetStateView &target = capture.targets[index];
    json.object_element();
    json.field("targetNativeObjectId", target.native_object_id);
    write_observed_reference(json, "targetEntityKey", target.entity);
    json.field("targetResolved", target.entity.validated && target.entity.resolved);
    json.field("phase", core_replay_body::native_capture_target_phase_label(target.phase));
    json.field("elapsedMs", target.elapsed_ms);
    json.nullable("phaseBudgetRemainingMs", target.phase_budget_remaining_ms, target.phase_budget_remaining_known);
    json.end_object();
  }
  json.end_array();
  json.field("status", "authoritative");
  return json.end_object();
}

bool append_native_threshold_relocation_json(char *response, std::size_t response_size, std::size_t *used,
                                             const NativeThresholdRelocationStateView &relocation) {
  JsonWriter json(response, response_size, used);
  json.begin_object();
  json.field("schema", "native-threshold-relocation-runtime.v1");
  json.field("actionDataGlobalId", relocation.action_data_global_id);
  json.field("phase", core_replay_body::native_threshold_relocation_phase_label(relocation.phase));
  json.field("stage", relocation.stage);
  json.field("relocationIndex", relocation.relocation_index);
  json.field("hideDurationMs", relocation.hide_duration_ms);
  json.field("remainingMs", relocation.remaining_ms);
  json.field("burrowed", relocation.burrowed);
  json.begin_array("thresholdsPercent");
  for (std::int32_t index = 0; json.good() && index < relocation.threshold_count; ++index) {
    json.element(relocation.thresholds[index]);
  }
  json.end_array();
  json.field("status", "authoritative");
  return json.end_object();
}

// The v3 live-object keys plus the phaseRuntime snapshot (and towerTroopRuntime
// only for decoded tower-troop objects): no "null" marker for unrelated fields.
void write_rich_object(JsonWriter &json, const ObjectView &object, std::int64_t tick,
                        std::uint64_t generation, std::uint64_t state_epoch) {
  json.element_object();
  json.field("slot", static_cast<long long>(object.slot));
  json.field("nativeObjectId", static_cast<long long>(object.rich_native_object_id));
  json.begin_array("entityKey");
  json.element(static_cast<long long>(object.rich_owner));
  json.element(static_cast<long long>(kEntityKeyTag));
  json.element(static_cast<long long>(object.rich_native_object_id));
  json.end_array();
  json.field("owner", static_cast<long long>(object.rich_owner));
  json.field("cardId", static_cast<long long>(object.rich_card_id));
  json.field("dataGlobalId", static_cast<long long>(object.data_global_id));
  json.field("x", static_cast<long long>(object.x));
  json.field("y", static_cast<long long>(object.y));
  // Android cr_replay_probe.cpp:5310-5320 prints the raw int32 target
  // coordinates; an unread extreme is still a value, not null.
  json.field("targetX", object.target_x); json.field("targetY", object.target_y);
  if (object.target_reference_resolved) {
    json.begin_array("targetEntityKey"); json.element(object.target_reference_owner); json.element(-2); json.element(object.target_reference_native_id); json.end_array();
  } else json.field("targetEntityKey", nullptr);
  json.field("targetEntityValidated", object.target_reference_validated);
  json.field("objectIndex", static_cast<long long>(object.rich_object_index));
  json.field("secondaryIndex", static_cast<long long>(object.rich_secondary_index));
  if (object.hp_known) {
    json.field("hp", static_cast<long long>(object.hp));
    json.field("maxHp", static_cast<long long>(object.max_hp));
  } else {
    json.field("hp", nullptr);
    json.field("maxHp", nullptr);
  }
  if (object.shield_ok) {
    json.begin_object("shield"); json.field("current", object.shield_current); json.field("max", object.shield_max); json.field("status", "authoritative"); json.end_object();
  } else json.field("shield", nullptr);
  if (object.attack_stage_ok) json.field("attackSequenceStage", object.attack_stage);
  else json.field("attackSequenceStage", nullptr);
  if (object.invisible_count_ok) {
    json.field("invisibleCount", object.invisible_count);
    json.field("visibilityState", object.invisible_count > 0 ? "invisible" : "visible");
  } else { json.field("invisibleCount", nullptr); json.field("visibilityState", nullptr); }
  write_observed_projectile(json, object.projectile);
  if (object.resource.valid) {
    const ObservedEntityResource &resource=object.resource;
    json.begin_object("entityResourceRuntime");json.field("kind","extra_spawn_accumulator");
    json.field("currentRaw",resource.current_raw);json.field("capacityRaw",resource.capacity_raw);
    json.field("baseRaw",resource.base_raw);json.field("limitRaw",resource.limit_raw);
    json.field_double9("normalized",static_cast<double>(resource.current_raw)/resource.capacity_raw);
    json.field("status","authoritative");json.end_object();
  } else {json.field("entityResourceRuntime",nullptr);}
  json.optional("periodicAttackModifierRuntime",
                object.periodic_attack_modifier_status == NativePeriodicAttackModifierReadStatus::Valid,
                append_native_periodic_attack_modifier_json, object.periodic_attack_modifier);
  json.optional("captureRuntime", object.capture_runtime_status == NativeCaptureRuntimeReadStatus::Valid,
                append_native_capture_runtime_json, object.capture_runtime);
  json.optional("thresholdRelocationRuntime",
                object.threshold_relocation_status == NativeThresholdRelocationReadStatus::Valid,
                append_native_threshold_relocation_json, object.threshold_relocation);
  {
    NativePhaseSnapshot phase_snapshot;
    if (read_native_phase_snapshot(object, generation, state_epoch, static_cast<std::int32_t>(tick),
                                   &phase_snapshot)) {
      append_native_phase_snapshot_json(json, "phaseRuntime", phase_snapshot);
    } else {
      // Android item_json.optional("phaseRuntime", has_phase_snapshot, ...).
      json.field("phaseRuntime", nullptr);
    }
  }
  if (object.dagger_ok || object.chef_ok) append_tower_troop_runtime_object_json(json, object, tick);
  else json.field("towerTroopRuntime", nullptr);  // envelope present: explicit absence, not a missing key
  // Android emits the effect array and components after phase/tower.
  write_observed_effects(json, object.effects_valid, object.effects_count, object.effects);
  write_components(json, object);
  json.end_object();
}

// CU-000120: the nested ordinary is the ORIGINAL build_observation_json body
// (cr_replay_probe.cpp:4719-4947), not the C04 reduced projection. It reads the
// SAME entity records the rich half projects (one collect) and emits the
// original key order, null slots, raw target coordinates, vector count,
// returned count and truncation flag. An unreadable live battle result fails
// the ordinary body exactly as the original does; the test-only fixture keeps
// the measured-null diagnostic shape.
bool write_ordinary(JsonWriter &json, const Capture &capture) {
  const std::int32_t count = static_cast<std::int32_t>(capture.om_count);
  constexpr std::int32_t kObjectBound = 256;
  const bool truncated = count > kObjectBound;
  const std::int32_t limit = count < kObjectBound ? count : kObjectBound;
  std::uint32_t entity_count = 0;
  const EntityRecord *records = last_entities(&entity_count);
  if (!capture.battle_result_readable && !capture.fixture) return false;
  json.begin_object("ordinary");
  json.field("ok", true);
  json.field("generation", static_cast<unsigned long long>(capture.generation));
  json.field("stateEpoch", static_cast<unsigned long long>(capture.state_epoch));
  json.field("tick", static_cast<long long>(capture.tick));
  json.field("steps", static_cast<unsigned long long>(capture.steps));
  if (capture.battle_result_readable) {
    json.field("ended", capture.battle_finalized || probe_control_ended_for_manager(capture.manager));
    json.field("finalized", capture.battle_finalized);
    if (capture.battle_finalized) {
      json.field("worldResult", static_cast<long long>(capture.world_result_raw));
    } else {
      json.field("worldResult", nullptr);
    }
    json.field("worldResultRaw", static_cast<long long>(capture.world_result_raw));
    if (capture.battle_finalized && (capture.world_result_raw == 0 || capture.world_result_raw == 1)) {
      json.field("winner", static_cast<long long>(capture.world_result_raw));
    } else {
      json.field("winner", nullptr);
    }
  } else {
    json.field("ended", nullptr);
    json.field("finalized", nullptr);
    json.field("worldResult", nullptr);
    json.field("worldResultRaw", nullptr);
    json.field("winner", nullptr);
  }
  json.begin_array("crownsRaw");
  json.element(static_cast<long long>(capture.player_crowns_raw[0]));
  json.element(static_cast<long long>(capture.player_crowns_raw[1]));
  json.end_array();
  json.field("snapshotHandles", capture.snapshot_handles);
  json.field("count", count);
  json.field("queuedCommands", capture.queued_commands);
  json.begin_array("players");
  for (int owner = 0; owner < 2; ++owner) {
    const std::uint64_t account_id = static_cast<std::uint64_t>(capture.player_account_id[owner]);
    const AtomicOrdinaryPlayerCards &cards = capture.player_cards[owner];
    json.element_object();
    json.field("owner", owner);
    json.field("accountId", account_id);
    json.field("accountIdHigh", static_cast<unsigned long long>(account_id >> 32));
    json.field("accountIdLow", static_cast<unsigned long long>(account_id & 0xffffffffull));
    json.field("elixirRaw", capture.player_elixir_raw[owner]);
    json.field_fixed4("elixir", static_cast<double>(capture.player_elixir_raw[owner]) / 10000.0);
    json.field("crownsRaw", capture.player_crowns_raw[owner]);
    json.begin_array("hand");
    for (std::uint32_t index = 0; index < cards.hand_count; ++index) {
      const AtomicOrdinaryCard &card = cards.hand[index];
      json.element_object();
      json.field("handIndex", card.source_index);
      json.field("deckSlot", card.deck_slot);
      json.field("cardId", card.card_id);
      if (card.parameter_known) {
        json.field("commandCardId", card.command_card_id);
        json.field("cardParameter", card.parameter);
        json.field("cost", card.cost);
      } else {
        json.field("cardParameter", nullptr);
        json.field("cost", nullptr);
      }
      json.end_object();
    }
    json.end_array();
    json.begin_array("cycle");
    for (std::uint32_t index = 0; index < cards.cycle_count; ++index) {
      const AtomicOrdinaryCard &card = cards.cycle[index];
      json.element_object();
      json.field("cycleIndex", card.source_index);
      json.field("deckSlot", card.deck_slot);
      json.field("cardId", card.card_id);
      json.end_object();
    }
    json.end_array();
    if (cards.cycle_count == 0) {
      json.field("nextCard", nullptr);
    } else {
      json.begin_object("nextCard");
      json.field("deckSlot", cards.cycle[0].deck_slot);
      json.field("cardId", cards.cycle[0].card_id);
      json.end_object();
    }
    json.begin_array("deck");
    for (std::uint32_t index = 0; index < cards.deck_count; ++index) {
      const AtomicOrdinaryCard &card = cards.deck[index];
      json.element_object();
      json.field("deckSlot", card.deck_slot);
      json.field("cardId", card.card_id);
      json.field("commandCardId", card.command_card_id);
      json.field("cardParameter", card.parameter);
      json.field("cost", card.cost);
      json.end_object();
    }
    json.end_array();
    json.end_object();
  }
  json.end_array();
  std::int32_t returned = 0;
  json.begin_array("objects");
  for (std::int32_t index = 0; index < limit; ++index) {
    const bool present = index < static_cast<std::int32_t>(entity_count) && records[index].present;
    if (!present) {
      json.element_object();
      json.field("slot", index);
      json.field("null", true);
      json.end_object();
      ++returned;
      continue;
    }
    const EntityRecord &record = records[index];
    std::int32_t hitpoints = 0, maximum_hitpoints = 0;
    bool has_hitpoints = record.hp_ok;
    if (has_hitpoints) {
      hitpoints = record.hp;
      maximum_hitpoints = record.max_hp;
    } else if (read_hitpoints(record.address, &hitpoints, &maximum_hitpoints)) {
      has_hitpoints = true;
    }
    json.element_object();
    json.field("slot", index);
    json.field("nativeObjectId", record.native_object_id);
    json.field("owner", record.owner);
    json.field("cardId", record.card_id_ok ? record.card_id : record.card_id_raw);
    json.field("x", record.x);
    json.field("y", record.y);
    json.field("targetX", record.target_x);
    json.field("targetY", record.target_y);
    json.field("objectIndex", record.native_object_index);
    json.field("secondaryIndex", record.native_secondary_index);
    if (has_hitpoints) {
      json.field("hp", hitpoints);
      json.field("maxHp", maximum_hitpoints);
    } else {
      json.field("hp", nullptr);
      json.field("maxHp", nullptr);
    }
    json.end_object();
    ++returned;
  }
  json.end_array();
  json.field("returned", returned);
  json.field("truncated", truncated);
  json.end_object();
  return json.good();
}
bool (rich_project_object)(const EntityRecord &record, std::uint64_t objects, std::int32_t object_count,
                           std::uint32_t slot, std::uint64_t object, std::uint64_t generation,
                           std::uint64_t state_epoch, std::int64_t tick, ObjectView *view,
                           const char **named_error);

// CU-000120: the original build_atomic_observation_json_locked (5662-5751) is
// the fourth caller of the FULL build_rich_observation_json. The nested rich
// is the complete 117 body over the SAME captured vector (null slots, vector
// count, all declarations/players/combat/rings), never a validated-count
// projection and never a second collect.
bool write_rich(JsonWriter &json, const Capture &capture, const char **error_out,
                std::uint32_t *slot_out, const char **stage_out) {
  if (error_out != nullptr) *error_out = nullptr;
  if (slot_out != nullptr) *slot_out = 0;
  if (stage_out != nullptr) *stage_out = nullptr;
  std::uint32_t entity_count = 0;
  const EntityRecord *records = last_entities(&entity_count);
  const EntitySummary *summary = last_entity_summary();
  std::int32_t vector_count = summary != nullptr ? static_cast<std::int32_t>(summary->om_count)
                                                : static_cast<std::int32_t>(capture.count);
  if (vector_count < 0) vector_count = 0;
  std::uint64_t king_tower = 0, object_manager = 0, objects = 0;
  if (capture.world == 0 || !read_u64(capture.world + 0xe0, &king_tower) || king_tower == 0 ||
      !read_u64(king_tower + 0x10, &object_manager) || object_manager == 0 ||
      !read_u64(object_manager + 0x08, &objects)) {
    if (stage_out != nullptr) *stage_out = "objects";
    return false;
  }
  constexpr std::uint32_t kBound = 256;
  std::uint32_t limit = static_cast<std::uint32_t>(vector_count) < kBound
                           ? static_cast<std::uint32_t>(vector_count)
                           : kBound;
  bool truncated = static_cast<std::uint32_t>(vector_count) > kBound;
  if (capture.break_drop_rich && limit > 0) { --limit; truncated = true; }
  json.begin_object("rich");
  json.field("ok", true);
  json.field("schema", kRichSchema);
  json.begin_array("statusEnum");
  json.element(kAuthoritative);
  json.element(kDerived);
  json.element("pending");
  json.element(kUnavailable);
  json.end_array();
  json.field("generation", static_cast<long long>(capture.generation));
  json.field("stateEpoch", static_cast<long long>(capture.state_epoch));
  json.field("tick", static_cast<long long>(capture.tick));
  json.begin_object("provenance");
  write_decl_face(json, kProvenance, kProvenanceCount, kProvenanceOrder,
                  sizeof(kProvenanceOrder) / sizeof(kProvenanceOrder[0]));
  json.end_object();
  json.begin_object("capabilities");
  write_decl_face(json, kCapabilities, kCapabilityCount, kCapabilityOrder,
                  sizeof(kCapabilityOrder) / sizeof(kCapabilityOrder[0]));
  json.end_object();
  json.field("count", static_cast<long long>(vector_count));
  json.begin_array("objects");
  for (std::uint32_t index = 0; index < limit; ++index) {
    std::uint64_t object = 0;
    if (!read_u64(objects + static_cast<std::uint64_t>(index) * sizeof(std::uint64_t), &object)) {
      if (stage_out != nullptr) *stage_out = "objects";
      return false;
    }
    if (object == 0) {
      json.element_object();
      json.field("slot", static_cast<long long>(index));
      json.field("null", true);
      json.end_object();
      continue;
    }
    if (index >= entity_count) {
      if (stage_out != nullptr) *stage_out = "objects";
      return false;
    }
    const EntityRecord &record = records[index];
    if (!record.present || record.address != object) {
      if (stage_out != nullptr) *stage_out = "objects";
      return false;
    }
    if (!record.raw_identity_valid || !record.identity_unique) {
      if (error_out != nullptr) *error_out = "native object identity failed validation";
      if (slot_out != nullptr) *slot_out = index;
      return false;
    }
    ObjectView view;
    const char *named_error = nullptr;
    if (!rich_project_object(record, objects, vector_count, index, object,
                             static_cast<std::uint64_t>(capture.generation),
                             static_cast<std::uint64_t>(capture.state_epoch), capture.tick, &view,
                             &named_error)) {
      if (named_error != nullptr) {
        if (error_out != nullptr) *error_out = named_error;
        if (slot_out != nullptr) *slot_out = index;
        return false;
      }
      if (stage_out != nullptr) *stage_out = "objects";
      return false;
    }
    if (capture.break_mismatch && index == 0) view.rich_card_id = 999;
    write_rich_object(json, view, capture.tick, static_cast<std::uint64_t>(capture.generation),
                      static_cast<std::uint64_t>(capture.state_epoch));
  }
  json.end_array();
  // Android :5514-5520 writes both player runtimes directly into the outer
  // response; the iOS bridge therefore writes into the same destination span,
  // not a fixed 32 KiB scratch buffer.
  if (!json.append(",\"players\":")) {
    if (stage_out != nullptr) *stage_out = "objects-close";
    return false;
  }
  const std::size_t remaining = json.capacity() > json.used() ? json.capacity() - json.used() : 0;
  std::size_t player_written = 0;
  int failed_owner = -1;
  if (remaining < 1024 ||
      !engine_observed_hero_players(capture.world, object_manager, objects, vector_count,
                                    json.data() + json.used(), remaining, &failed_owner, &player_written)) {
    if (stage_out != nullptr) *stage_out = failed_owner == 1 ? "player-1-runtime" : "player-0-runtime";
    return false;
  }
  if (!json.advance(player_written)) {
    if (stage_out != nullptr) *stage_out = failed_owner == 1 ? "player-1-runtime" : "player-0-runtime";
    return false;
  }
  if (!json.append(",\"combatEvents\":")) {
    if (stage_out != nullptr) *stage_out = "combat-events-label";
    return false;
  }
  if (!write_combat_events(json, capture)) {
    if (stage_out != nullptr) *stage_out = "combat-events";
    return false;
  }
  const char *ring_stage = nullptr;
  if (!write_runtime_telemetry_rings(json, capture, &ring_stage)) {
    if (stage_out != nullptr) *stage_out = ring_stage != nullptr ? ring_stage : "footer";
    return false;
  }
  json.field("returned", static_cast<long long>(limit));
  json.field("truncated", truncated);
  json.end_object();
  return json.good();
}
void write_self_check_json(JsonWriter &json) {
  json.begin_object("atomicChecks");
  std::uint32_t passed = 0;
  for (std::uint32_t index = 0; index < g_check_count; ++index) {
    if (g_checks[index].pass) ++passed;
  }
  json.field("passed", static_cast<long long>(passed));
  json.field("total", static_cast<long long>(g_check_count));
  json.begin_array("checks");
  for (std::uint32_t index = 0; index < g_check_count; ++index) {
    json.element_object();
    json.field("name", g_checks[index].name);
    json.field("pass", g_checks[index].pass);
    json.field("detail", g_checks[index].detail);
    json.end_object();
  }
  json.end_array();
  json.end_object();
}
void write_failure(char *out, std::size_t capacity, JsonWriter &json, const AtomicReport &report, bool fixture,
                   const AtomicOrdinary *verified_subset = nullptr) {
  json.begin_object();
  json.field("ok", false);
  json.field("error", report.error[0] != '\0' ? report.error : "needs_gap");
  json.field("gap", report.gap);
  json.field("missing", report.missing);
  json.field("missingCount", 1);
  if (report.check[0] != '\0') json.field("failedCheck", report.check);
  json.field("method", "observe-atomic");
  json.field("fixture", fixture);
  if (g_last_break[0] != '\0') json.field("testOnlyBreak", g_last_break);
  json.field("captureSource",
            "one collect() pass: live handle -> mgr+0xa8 world -> world+0xe0 player0+0x10 -> "
            "om{+0x08,+0x10,+0x14}; ordinary and rich are two projections of the SAME entity records");
  const LiveHandle *handle = last_live_handle();
  if (handle != nullptr) write_live_handle_json(json, *handle);
  if (report.check[0] != '\0') write_self_check_json(json);
  if (verified_subset != nullptr) {
    const AtomicOrdinary &subset = *verified_subset;
    json.begin_object("diagnosticProjection");
    json.field("aiInputAccepted", false); json.field("singleCollect", true);
    json.field("tick", subset.tick); json.field("steps", subset.steps);
    json.field("generation", subset.generation); json.field("stateEpoch", subset.state_epoch);
    json.field("count", subset.count); json.field("omCount", subset.om_count);
    json.field("rejected", subset.rejected_slots); json.field("truncationRisk", subset.truncation_risk);
    json.begin_array("objects");
    for (std::uint32_t i = 0; i < subset.count; ++i) {
      const AtomicOrdinaryObject &object = subset.objects[i];
      json.element_object(); json.field("nativeObjectId", object.native_object_id); json.field("owner", object.owner);
      if (object.target_reference_resolved) {
        json.begin_array("targetEntityKey"); json.element(object.target_reference_owner); json.element(-2); json.element(object.target_reference_native_id); json.end_array();
      } else json.field("targetEntityKey", nullptr);
      json.field("targetEntityValidated", object.target_reference_validated);
      write_observed_projectile(json, object.projectile);
      json.field("projectileNotApplicable", object.projectile.not_applicable);
      json.field("dataIdentityDiagnostic",object.data_identity_diagnostic);
      json.begin_object("entityResourceApplicabilityRead");
      json.field("notApplicable", object.resource_not_applicable);
      json.field("abilityPointerRead", object.resource_ability_pointer_read);
      json.field("abilityPointerNull", object.resource_ability_pointer_null);
      json.field("matchingAbilityDecoded", object.resource.valid || object.resource.not_applicable);
      json.field("valid", object.resource.valid);
      json.field("abilityClassRead", object.resource.ability_class_read);
      json.field("abilityClassMatches", object.resource.ability_class_matches);
      json.field("parametersRead", object.resource.parameters_read);
      if(object.resource.ability_class_read)json.field("abilityVptrOffset",object.resource.ability_vptr_offset);else json.field("abilityVptrOffset",nullptr);
      if(object.resource.parameters_read){json.field("baseRaw",object.resource.base_raw);json.field("limitRaw",object.resource.limit_raw);}else{json.field("baseRaw",nullptr);json.field("limitRaw",nullptr);}
      if(object.resource.valid){json.field("currentRaw",object.resource.current_raw);json.field("capacityRaw",object.resource.capacity_raw);}else{json.field("currentRaw",nullptr);json.field("capacityRaw",nullptr);}
      json.end_object();
      json.begin_object("optionalRuntimeQueueRead");
      json.field("pointerRead", object.optional_queue_read); json.field("pointerNull", object.optional_queue_null);
      json.field("headerRead", object.optional_queue_header_read);
      if (object.optional_queue_header_read) { json.field("count", object.optional_queue_count); json.field("capacity", object.optional_queue_capacity); }
      json.begin_array("vtableCandidates");
      for (std::uint32_t ri = 0; ri < object.optional_runtime_candidates_read; ++ri) json.element(object.optional_runtime_vptr_candidates[ri]);
      json.end_array();
      json.begin_array("dataCandidates");
      for (std::uint32_t ri = 0; ri < object.optional_runtime_candidates_read; ++ri) {
        json.element_object(); json.field("idCandidate", object.optional_runtime_data_ids[ri]);
        json.field("nameCandidate", object.optional_runtime_data_names[ri]); json.field("classGetterCandidate", object.optional_runtime_data_getters[ri]);
        json.field("verified", false); json.end_object();
      }
      json.end_array();
      json.field("emptyQueueConditionRead", object.optional_queue_read &&
          (object.optional_queue_null || (object.optional_queue_header_read && object.optional_queue_count == 0)));
      json.field("specialRuntimeTypesIdentified", object.optional_queue_scan_complete);
      json.field("scanComplete", object.optional_queue_scan_complete);
      json.begin_object("applicability");
      const char *runtime_names[3] = {"periodicAttackModifierRuntime", "captureRuntime", "thresholdRelocationRuntime"};
      // G-04: a decoded runtime is authoritative, not merely "identified".
      for (int kind = 0; kind < 3; ++kind) {
        const bool decoded =
            kind == 0 ? object.periodic_attack_modifier_status == NativePeriodicAttackModifierReadStatus::Valid
            : kind == 1 ? object.capture_runtime_status == NativeCaptureRuntimeReadStatus::Valid
                        : object.threshold_relocation_status == NativeThresholdRelocationReadStatus::Valid;
        json.field(runtime_names[kind], decoded ? "authoritative"
                                     : object.optional_runtime_not_applicable[kind]
                                         ? "not_applicable"
                                         : "requires_verified_decoder");
      }
      json.end_object();
      json.end_object();
      if (object.hp_known) { json.field("hp", object.hp); json.field("maxHp", object.max_hp); }
      else { json.field("hp", nullptr); json.field("maxHp", nullptr); }
      if (object.data_global_id_ok) json.field("dataGlobalId", object.data_global_id);
      else json.field("dataGlobalId", nullptr);
      if (object.invisible_count_ok) {
        json.field("invisibleCount", object.invisible_count); json.field("visibilityState", object.invisible_count > 0 ? "invisible" : "visible");
      } else { json.field("invisibleCount", nullptr); json.field("visibilityState", nullptr); }
      write_observed_effects(json, object.effects_valid, object.effects_count, object.effects);
      json.end_object();
    }
    json.end_array(); json.end_object();
  }
  json.end_object();
  if (!json.good()) std::snprintf(out, capacity, "{\"ok\":false,\"error\":\"response-buffer-overflow\"}");
}
// ===========================================================================
// C11 / block R-A — resident host accessor boundary
//
// probe_observe_telemetry.inc owns the tower-troop runtime ring (anonymous
// namespace) and this TU owns the one observation capture.  Both resident
// accessors below forward to those exact helpers.  This adds no new named
// anchor, offset-table entry, hook or reader subsystem; it adds only the
// world+0x1e0 / world+0x1b8 / manager-queue read call sites in
// resident_capture_begin and one singleton capture context.  The CRTF source is
// pull-based, like Android's ResidentCaptureSource: the resident module asks
// for one record at a time and the host projects the same collect() object it
// already decodes for observe-atomic.  A record the collectors could not
// validate fails the callback instead of inventing a value.
// ===========================================================================
struct ResidentCaptureContext {
  bool active = false;
  AtomicOrdinary ordinary;
  std::uint64_t manager = 0;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int32_t tick = -1;
  // B22/CU-000620: the ring window published by combat_tail for this capture.
  // combat_event only reads inside it, so header/tail/event share one identity
  // and one next sequence (resident_multimatch.inc:1207-1289).
  std::uint64_t combat_next_sequence = 0;
  bool combat_tail_ready = false;
  std::int32_t object_limit = 0;
  // B22/C01: the raw object-manager vector read by the same collect pass.
  // The CRTF object table is written by original slot (null rows included):
  // object_limit is min(count, 256) and truncated is count > object_limit.
  const EntityRecord *entity_records = nullptr;
  std::uint32_t entity_record_count = 0;
  std::int32_t object_count = 0;
  std::int32_t object_capacity = 0;
  std::uint64_t world = 0;
  std::uint64_t object_manager = 0;
  std::uint64_t object_vector = 0;
  bool battle_finalized = false;
  std::int32_t world_result_raw = -1;
  // B22/CU-000620: the same read_battle_result crowns the Android header writes
  // (resident_multimatch.inc:797-812); not the raw player counter.
  std::int32_t crowns_raw[2] = {};
  std::int32_t queued_commands = -1;
  void *object_pointers[256] = {};
};
ResidentCaptureContext g_resident_capture;
std::int32_t resident_capture_slot_for_address(const ResidentCaptureContext &context, std::uint64_t address) {
  if (address == 0) return -1;
  for (std::int32_t slot = 0; slot < context.object_limit; ++slot) {
    if (reinterpret_cast<std::uint64_t>(context.object_pointers[slot]) == address) return slot;
  }
  return -1;
}
bool resident_capture_header(void *context, ResidentCaptureHeader *out) {
  if (context == nullptr || out == nullptr) return false;
  const ResidentCaptureContext &capture = *static_cast<const ResidentCaptureContext *>(context);
  *out = ResidentCaptureHeader{};
  if (!capture.ordinary.ok) return false;
  out->valid = true;
  out->tick = capture.tick;
  out->generation = capture.generation;
  out->state_epoch = capture.state_epoch;
  out->completed_steps = capture.ordinary.steps;
  out->world_result_raw = capture.world_result_raw;
  out->crowns_raw[0] = capture.crowns_raw[0];
  out->crowns_raw[1] = capture.crowns_raw[1];
  out->queued_commands = capture.queued_commands;
  out->object_count = capture.object_count;
  out->object_capacity = capture.object_capacity;
  out->object_limit = capture.object_limit;
  out->truncated = capture.object_count > capture.object_limit;
  out->ended = capture.battle_finalized;
  out->battle_finalized = capture.battle_finalized;
  return true;
}
bool resident_capture_player(void *context, std::int32_t owner, ResidentCapturePlayer *out) {
  if (context == nullptr || out == nullptr || owner < 0 || owner >= 2) return false;
  const ResidentCaptureContext &capture = *static_cast<const ResidentCaptureContext *>(context);
  *out = ResidentCapturePlayer{};
  if (!capture.ordinary.players_live) return false;
  const AtomicOrdinaryPlayerCards &cards = capture.ordinary.player_cards[owner];
  const std::int64_t account = capture.ordinary.player_account_id[owner];
  out->valid = true;
  out->owner = owner;
  out->elixir_raw = capture.ordinary.player_elixir_raw[owner];
  out->crowns_raw = capture.ordinary.player_crowns_raw[owner];
  out->account_id_high = static_cast<std::uint32_t>(static_cast<std::uint64_t>(account) >> 32);
  out->account_id_low = static_cast<std::uint32_t>(static_cast<std::uint64_t>(account) & 0xffffffffu);
  // B22/C01: publish the real Android read_native_player_runtime values. The
  // body is hero_snapshot_source::read_native_player_runtime (the same reader
  // behind the rich observer); this is the by-value export over the raw
  // object-manager vector captured in begin_capture. A false return is the
  // Android null-result failure; every unreadable input is a valid=false
  // section, never a section failure.
  ProbeNativePlayerRuntimeView runtime{};
  if (!probe_read_native_player_runtime(capture.world, capture.object_manager, capture.object_vector,
                                        capture.object_count, owner, &runtime)) {
    return false;
  }
  out->owner_root_valid = runtime.owner_root_valid;
  out->owner_root.validated = runtime.owner_root_validated;
  out->owner_root.has_value = runtime.owner_root_has_value;
  out->owner_root.slot = runtime.owner_root_slot;
  out->owner_root.owner = runtime.owner_root_owner;
  out->owner_root.object_index = runtime.owner_root_object_index;
  out->owner_root.secondary_index = runtime.owner_root_secondary_index;
  out->owner_root.native_object_id = runtime.owner_root_native_object_id;
  out->ability_runtime_valid = runtime.ability_runtime_valid;
  out->ability_count = runtime.ability_runtime_valid
                           ? (runtime.ability_count > 2 ? 2 : runtime.ability_count)
                           : 0;
  out->evolution_runtime_valid = runtime.evolution_runtime_valid;
  out->evolution_count = runtime.evolution_runtime_valid
                             ? (runtime.evolution_slot_count > 8 ? 8 : runtime.evolution_slot_count)
                             : 0;
  for (std::int32_t index = 0; index < out->ability_count; ++index) {
    const ProbeNativeAbilityRuntime &source = runtime.abilities[index];
    ResidentCaptureAbility &target = out->abilities[index];
    target.controller_slot = source.controller_slot;
    target.action_data_global_id = source.action_data_global_id;
    target.selected_character_global_id = source.selected_character_global_id;
    target.remaining_cooldown_ms = source.remaining_cooldown_ms;
    target.configured_cooldown_ms = source.configured_cooldown_ms;
    target.remaining_charges_raw = source.remaining_charges_raw;
    target.max_charges = source.max_charges;
    target.button_state = source.button_state;
    target.action_data_name_size = source.action_data_name_size;
    target.champion_count = source.champion_count;
    std::memcpy(target.action_data_name, source.action_data_name, sizeof(target.action_data_name));
    std::memcpy(target.champion_slots, source.champion_slots, sizeof(target.champion_slots));
  }
  for (std::int32_t index = 0; index < out->evolution_count; ++index) {
    const ProbeNativeEvolutionRuntime &source = runtime.evolution_slots[index];
    ResidentCaptureEvolution &target = out->evolution[index];
    target.deck_slot = source.deck_slot;
    target.card_id = source.card_id;
    target.base_spell_global_id = source.base_spell_global_id;
    target.evolvable = source.evolvable;
    target.evolution_form_global_id = source.evolution_form_global_id;
    target.progress = source.progress;
    target.cycle_required = source.cycle_required;
    target.cycle_remaining = source.cycle_remaining;
    target.ready = source.ready;
  }
  // Keep the raw vector counts for the module's Android bounds gate
  // (resident_multimatch.inc:850-859: hand>4 / cycle>8 / deck>8 reject the
  // capture).  Only the copy loops are bounded by the fixed record arrays;
  // capping the counts here would turn an invalid engine state into a
  // silently truncated capture.
  out->raw_hand_count = static_cast<std::int32_t>(cards.raw_hand_count);
  out->cycle_count = static_cast<std::int32_t>(cards.cycle_count);
  out->deck_count = static_cast<std::int32_t>(cards.deck_count);
  std::int32_t hand_count = 0;
  const std::uint32_t hand_copy = cards.hand_count > 4 ? 4 : cards.hand_count;
  const std::uint32_t cycle_copy = cards.cycle_count > 8 ? 8 : cards.cycle_count;
  const std::uint32_t deck_copy = cards.deck_count > 8 ? 8 : cards.deck_count;
  for (std::uint32_t index = 0; index < hand_copy; ++index) {
    const AtomicOrdinaryCard &card = cards.hand[index];
    ResidentCaptureHandCard &target = out->hand[index];
    target.source_index = card.source_index;
    target.deck_slot = card.deck_slot;
    if (target.deck_slot >= 0) ++hand_count;
    target.card_id = card.card_id_known ? card.card_id : 0;
    target.command_card_id = card.parameter_known ? card.command_card_id : target.card_id;
    target.card_parameter = card.parameter_known ? card.parameter : UINT32_MAX;
    target.cost = card.parameter_known ? card.cost : -1;
    target.selection_valid = card.parameter_known;
  }
  for (std::uint32_t index = 0; index < cycle_copy; ++index) {
    const AtomicOrdinaryCard &card = cards.cycle[index];
    out->cycle[index].deck_slot = card.deck_slot;
    out->cycle[index].card_id = card.card_id_known ? card.card_id : 0;
  }
  for (std::uint32_t index = 0; index < deck_copy; ++index) {
    const AtomicOrdinaryCard &card = cards.deck[index];
    out->deck[index].deck_slot = card.deck_slot;
    out->deck[index].card_id = card.card_id_known ? card.card_id : 0;
  }
  out->hand_count = hand_count;
  return true;
}
// B22/C01: the Android object-loop slot decision (resident_multimatch.inc:989-1000).
// A null manager slot is a null row; a present slot must pass the bounded
// identity read and the full-vector uniqueness check or the capture fails.
enum class ResidentCaptureSlotAction { kNullRow, kReject, kPresent };
ResidentCaptureSlotAction resident_capture_slot_action(const EntityRecord &record) {
  if (!record.present) return ResidentCaptureSlotAction::kNullRow;
  if (!record.raw_identity_valid || !record.identity_unique) return ResidentCaptureSlotAction::kReject;
  return ResidentCaptureSlotAction::kPresent;
}

// Defined later in this TU (the rich/ordinary per-slot component walk); the
// CU-000620 object projection needs the same faithful inventory now.
bool rich_fill_components(std::uint64_t object, ObjectView *view);

// B22/C02 - CU-000620 object per-field gates.
//
// Android resident_multimatch.inc:1002-1195 reads the object body directly:
// the component inventory is read once and every field is gated by that
// inventory (type-2 for hp/shield, type-0 for attack/target/phase-base), not
// by the observation dense table's validated/exact-class projection
// (probe_observe.cpp:1554-1563, project_ordinary_object). The helpers below
// read the same gates for the raw OM slot; they do not alter the observation
// projection or the 112/113 reader bodies.
bool resident_620_component_type_valid(const ObjectView &view, std::uint32_t slot,
                                       std::int32_t engine_type) {
  if (!view.components_valid || slot >= view.component_count || slot >= view.component_capacity ||
      slot >= static_cast<std::uint32_t>(kMaxComponentWalk)) {
    return false;
  }
  const ComponentView &component = view.components[slot];
  return component.present && component.backlink_ok && component.type_valid &&
         component.engine_type == engine_type;
}

bool resident_620_type_two_valid(const ObjectView &view) {
  return resident_620_component_type_valid(view, 2, 2);
}

// Android :4653-4678 (read_shield): component slot 2, owner backlink, the
// bounded 0x30 window, current@0x28 / max@0x2c and 0<=current<=max.
bool resident_620_read_shield(std::uint64_t object, std::int32_t *shield,
                              std::int32_t *maximum_shield) {
  if (object == 0 || shield == nullptr || maximum_shield == nullptr) return false;
  std::uint64_t components = 0;
  std::uint32_t capacity_raw = 0, count_raw = 0;
  if (!read_u64(object + cr_phase_runtime::kObjectComponentsOffset, &components) ||
      !read_u32(object + cr_phase_runtime::kObjectComponentCapacityOffset, &capacity_raw) ||
      !read_u32(object + cr_phase_runtime::kObjectComponentCountOffset, &count_raw)) {
    return false;
  }
  const std::int32_t capacity = static_cast<std::int32_t>(capacity_raw);
  const std::int32_t count = static_cast<std::int32_t>(count_raw);
  if (count <= 2 || capacity < count || capacity > static_cast<std::int32_t>(kMaxComponentWalk) ||
      components == 0) {
    return false;
  }
  std::uint64_t component = 0;
  std::uint64_t backlink = 0;
  if (!read_u64(components + 2 * sizeof(std::uint64_t), &component) || component == 0 ||
      !read_u64(component + cr_phase_runtime::kComponentOwnerOffset, &backlink) || backlink != object) {
    return false;
  }
  std::uint32_t current_raw = 0, maximum_raw = 0;
  if (!read_u32(component + 0x28, &current_raw) || !read_u32(component + 0x2c, &maximum_raw)) {
    return false;
  }
  *shield = static_cast<std::int32_t>(current_raw);
  *maximum_shield = static_cast<std::int32_t>(maximum_raw);
  return *maximum_shield >= 0 && *shield >= 0 && *shield <= *maximum_shield;
}

// Android :3306-3326 (read_attack_sequence_stage): inventory slot 0 must be
// present/backlinked/type-valid with engine_type 0; stage@+0x20 in 0..255.
bool resident_620_read_attack_stage(const ObjectView &view, std::int32_t *stage) {
  if (stage == nullptr || !resident_620_component_type_valid(view, 0, 0)) return false;
  const std::uint64_t component = view.components[0].address;
  std::uint32_t raw = 0;
  if (component == 0 || !read_u32(component + cr_phase_runtime::kAttackSequenceStageOffset, &raw)) {
    return false;
  }
  *stage = static_cast<std::int32_t>(raw);
  return *stage >= 0 && *stage <= 255;  // kMaxAttackSequenceStage
}

// Android :3338-3384 (resolve_native_target_entity): inventory slot 0 must be
// the type-0 component; target@+0x10 resolves by pointer inside the FULL raw
// OM vector and must carry a unique native id. A null target validates with
// has_target=false; a missing/failed identity leaves validated=false. Every
// resolver failure branch below (identity, not-found, unreadable component
// target word, unreadable OM vector element) returns true with this default
// view: the original caller ignores resolve_native_target_entity's false
// return (resident_multimatch.inc:1005) and still writes the default target
// row. Slots outside object_limit are rejected by the caller, as original.
bool resident_620_resolve_target(const ResidentCaptureContext &capture, const ObjectView &view,
                                 bool *validated, bool *has_target, std::int32_t *target_slot) {
  if (validated == nullptr || has_target == nullptr || target_slot == nullptr) return false;
  *validated = false;
  *has_target = false;
  *target_slot = -1;
  if (!resident_620_component_type_valid(view, 0, 0)) return true;
  const std::uint64_t component = view.components[0].address;
  if (component == 0) return true;
  std::uint64_t target = 0;
  // cr_replay_probe.cpp:3351-3353 fails the resolver when the component's
  // 0x18 range is unreadable; the type gate above already proved +0x00/+0x08
  // readable, so a failed +0x10 read here is exactly that 0x18 precheck.
  if (!read_u64(component + cr_phase_runtime::kAttackTargetOffset, &target)) return true;
  if (target == 0) {
    *validated = true;
    return true;
  }
  if (capture.object_vector == 0 || capture.object_count <= 0) return true;
  for (std::int32_t slot = 0; slot < capture.object_count; ++slot) {
    std::uint64_t candidate = 0;
    // The original indexes the live object vector directly (:3365-3366); an
    // unreadable element cannot prove a match, so keep the default target
    // view rather than failing the whole capture.
    if (!read_u64(capture.object_vector + static_cast<std::uint64_t>(slot) * sizeof(std::uint64_t),
                  &candidate)) {
      return true;
    }
    if (candidate != target) continue;
    EntityNativeIdentityView identity = {};
    if (!read_native_entity_identity(target, &identity) ||
        !native_object_id_is_unique_in_vector(target, capture.object_vector, capture.object_count,
                                              identity.native_object_id)) {
      return true;
    }
    *validated = true;
    *has_target = true;
    *target_slot = slot;
    return true;
  }
  return true;
}

// Android :569-578: the bound presentation getter is the only input the
// Android snapshot reads outside the object bytes. Resolve the same anchor on
// iOS and prove mapped/readable/executable before taking its address.
phase_effective::Getter resident_620_effective_speed_getter() {
  std::uint64_t offset = 0;
  if (!anchor_value("kEffectiveMovementSpeedOffset", &offset) || offset != 0x60fe28) return nullptr;
  EngineImage image = {};
  engine_image(&image);
  if (!image.located || image.base == 0) return nullptr;
  bool mapped = false, readable = false, executable = false;
  if (!address_region_facts(image.base + offset, &mapped, &readable, nullptr, &executable) || !mapped ||
      !readable || !executable) {
    return nullptr;
  }
  return reinterpret_cast<phase_effective::Getter>(image.base + offset);
}

// Android :463-581 (read_native_phase_snapshot) over the raw OM slot. The
// component gates are the original inventory predicates (type 0/1/3), not the
// observation exact-class/dense-table gate. All 28 wire fields + 3 flags come
// from the same NativePhaseSnapshot defaults (INT_MIN / tick -1).
bool resident_620_read_phase(const ResidentCaptureContext &capture, std::uint64_t object,
                             ObjectView *view, NativePhaseSnapshot *result) {
  if (view == nullptr || result == nullptr) return false;
  view->address = object;
  if (resident_620_component_type_valid(*view, 0, 0)) {
    const std::uint64_t attack_component = view->components[0].address;
    view->phase_base = phase_base::capture(
        object, read_bytes, [attack_component](std::uint64_t component) {
          return component != 0 && component == attack_component;
        });
  }
  if (!view->phase_base.valid) return false;
  view->phase_decay = phase_decay::capture(
      object + cr_phase_runtime::kRuntimeVariableMapOffset, view->phase_base.stage, read_bytes);
  if (view->phase_decay.status == phase_decay::Status::Invalid) return false;
  if (resident_620_component_type_valid(*view, 1, 1)) {
    const std::uint64_t movement_component = view->components[1].address;
    view->phase_movement = phase_movement::capture(
        object, read_bytes, [movement_component](std::uint64_t component) {
          return component != 0 && component == movement_component;
        });
  }
  // The Android CU-000620 snapshot has neither a telemetry-ring identity
  // precondition nor a phase-cache refresh side effect; only the shared
  // field builder is reused here.
  if (!read_native_phase_snapshot(*view, capture.generation, capture.state_epoch, capture.tick, result,
                                  /*require_phase_ring_identity=*/false,
                                  /*update_effective_speed_cache=*/false)) {
    return false;
  }
  // Android :569-578: the cache values are copied first (inside the shared
  // builder); the bound getter then overrides them for the current
  // observation tick when it returns 0..100000.
  if (result->movement_validated) {
    phase_effective::Getter getter = resident_620_effective_speed_getter();
    if (getter != nullptr && capture.tick >= 0) {
      const std::int32_t effective = getter(reinterpret_cast<void *>(object));
      if (effective >= 0 && effective <= 100000) {
        result->effective_movement_speed = effective;
        result->effective_movement_speed_tick = capture.tick;
      }
    }
  }
  return true;
}

void resident_620_map_phase(const NativePhaseSnapshot &phase, ResidentCapturePhase *out) {
  if (out == nullptr) return;
  out->attack_validated = phase.attack_validated;
  out->movement_validated = phase.movement_validated;
  out->buffs_validated = phase.buffs_validated;
  out->attack_sequence_stage = phase.attack_sequence_stage;
  out->attack_timeline_ms = phase.attack_timeline_ms;
  out->load_remaining_ms = phase.load_remaining_ms;
  out->deploy_remaining_ms = phase.deploy_remaining_ms;
  out->deploy_previous_ms = phase.deploy_previous_ms;
  out->configured_deploy_time_ms = phase.configured_deploy_time_ms;
  out->hit_speed_ms = phase.hit_speed_ms;
  out->attack_dash_time_ms = phase.attack_dash_time_ms;
  out->base_movement_speed = phase.base_movement_speed;
  out->charge_speed_multiplier = phase.charge_speed_multiplier;
  out->classic_charge_progress = phase.classic_charge_progress;
  out->speed_positive_percent = phase.speed_positive_percent;
  out->speed_negative_magnitude = phase.speed_negative_magnitude;
  out->hit_speed_positive_percent = phase.hit_speed_positive_percent;
  out->hit_speed_negative_magnitude = phase.hit_speed_negative_magnitude;
  out->attack_step_input = phase.attack_step_input;
  out->attack_step_output = phase.attack_step_output;
  out->attack_step_tick = phase.attack_step_tick;
  out->movement_step_input = phase.movement_step_input;
  out->movement_step_output = phase.movement_step_output;
  out->movement_step_tick = phase.movement_step_tick;
  out->deploy_step_input = phase.deploy_step_input;
  out->deploy_step_output = phase.deploy_step_output;
  out->deploy_step_tick = phase.deploy_step_tick;
  out->effective_movement_speed = phase.effective_movement_speed;
  out->effective_movement_speed_tick = phase.effective_movement_speed_tick;
  out->movement_delta = phase.movement_delta;
  out->movement_delta_tick = phase.movement_delta_tick;
}

bool resident_capture_object(void *context, std::int32_t slot, ResidentCaptureObject *out) {
  if (context == nullptr || out == nullptr || slot < 0) return false;
  const ResidentCaptureContext &capture = *static_cast<const ResidentCaptureContext *>(context);
  if (slot >= capture.object_limit) return false;
  *out = ResidentCaptureObject{};
  if (capture.entity_records == nullptr ||
      slot >= static_cast<std::int32_t>(capture.entity_record_count)) {
    return false;
  }
  const EntityRecord &record = capture.entity_records[slot];
  out->slot = slot;
  switch (resident_capture_slot_action(record)) {
    case ResidentCaptureSlotAction::kNullRow:
      // Android resident_multimatch.inc:989-996 writes a null row for a null
      // object-manager slot and keeps the original slot index.
      out->present = false;
      return true;
    case ResidentCaptureSlotAction::kReject:
      // Android :997-1000: every non-null slot must pass the bounded identity
      // read and the full-vector uniqueness check.
      return false;
    case ResidentCaptureSlotAction::kPresent:
      break;
  }
  AtomicOrdinaryObject projected{};
  project_ordinary_object(record, &projected);
  const AtomicOrdinaryObject &source = projected;
  out->present = true;
  out->native_object_id = static_cast<std::uint32_t>(source.native_object_id);
  out->owner = source.owner;
  out->object_index = source.object_index;
  out->secondary_index = source.secondary_index;
  // Android :1076-1080 writes 0xac/0x7c/0x80/0x84/0x88 as unconditional raw
  // field reads; target-position readability never selects a substitute.
  std::uint32_t raw_ac = 0, raw_7c = 0, raw_80 = 0, raw_84 = 0, raw_88 = 0;
  if (!read_u32(record.address + 0xac, &raw_ac) ||
      !read_u32(record.address + 0x7c, &raw_7c) ||
      !read_u32(record.address + 0x80, &raw_80) ||
      !read_u32(record.address + 0x84, &raw_84) ||
      !read_u32(record.address + 0x88, &raw_88)) {
    return false;
  }
  out->field_ac = static_cast<std::int32_t>(raw_ac);
  out->field_7c = static_cast<std::int32_t>(raw_7c);
  out->field_80 = static_cast<std::int32_t>(raw_80);
  out->field_84 = static_cast<std::int32_t>(raw_84);
  out->field_88 = static_cast<std::int32_t>(raw_88);
  // B22/C02: read the faithful component inventory once, then apply the
  // original object-body gates (type-2/type-0/type-1) below.
  ObjectView object_view{};
  object_view.address = record.address;
  // Android resident_multimatch.inc:1003 ignores read_native_component_inventory's
  // return: an unreadable inventory leaves valid=false and every gated field
  // keeps its default while the row is still written. Lower a failed inventory
  // read to that same default here; the rich builder keeps its own fail-closed
  // contract at its own callsite.
  if (!rich_fill_components(record.address, &object_view)) {
    object_view = ObjectView{};
    object_view.address = record.address;
  }
  out->identity_valid = record.raw_identity_valid;
  out->unique_identity = record.identity_unique;
  // Android resident_multimatch.inc:1038-1042: object_data@0x48, then the
  // original remaining_data_global_id (CU-000479) must return a nonzero
  // LogicData global id; a failed read fails the capture.
  std::int32_t signed_data_global_id = 0;
  if (!remaining_data_global_id(remaining_object_data(record.address), &signed_data_global_id)) return false;
  out->data_global_id = static_cast<std::uint32_t>(signed_data_global_id);
  // Android :1002-1005, :3338-3384: target resolves through the type-0
  // component, not the observation exact-class fast path.
  if (!resident_620_resolve_target(capture, object_view, &out->target_validated, &out->has_target,
                                   &out->target_slot)) {
    return false;
  }
  const ObservedProjectile &projectile = source.projectile;
  out->projectile_invalid = !projectile.not_applicable && !projectile.valid;
  out->projectile_valid = projectile.valid;
  if (projectile.valid) {
    out->projectile_data_global_id = projectile.data_global_id;
    const ObservedReference *references[3] = {&projectile.refs[0], &projectile.refs[1], &projectile.refs[2]};
    bool *validated[3] = {&out->projectile_source_validated, &out->projectile_target_validated,
                         &out->projectile_homing_validated};
    bool *has_value[3] = {&out->projectile_source_has_value, &out->projectile_target_has_value,
                          &out->projectile_homing_has_value};
    std::int32_t *target_slot[3] = {&out->projectile_source_slot, &out->projectile_target_slot,
                                    &out->projectile_homing_slot};
    for (int index = 0; index < 3; ++index) {
      *validated[index] = references[index]->validated;
      *has_value[index] = references[index]->resolved;
      if (references[index]->resolved) {
        *target_slot[index] = resident_capture_slot_for_address(capture, references[index]->address);
      }
    }
    out->projectile_destination_x = projectile.destination_x;
    out->projectile_destination_y = projectile.destination_y;
    out->projectile_terminal = projectile.terminal;
  }
  const bool type_two_valid = resident_620_type_two_valid(object_view);
  std::int32_t hitpoints = 0, maximum_hitpoints = 0;
  out->has_hitpoints =
      type_two_valid && read_hitpoints(record.address, &hitpoints, &maximum_hitpoints);
  out->hitpoints = out->has_hitpoints ? hitpoints : 0;
  out->maximum_hitpoints = out->has_hitpoints ? maximum_hitpoints : 0;
  std::int32_t shield = 0, maximum_shield = 0;
  out->has_shield =
      type_two_valid && resident_620_read_shield(record.address, &shield, &maximum_shield);
  out->shield = out->has_shield ? shield : 0;
  out->maximum_shield = out->has_shield ? maximum_shield : 0;
  std::int32_t attack_stage = 0;
  out->has_attack_stage = resident_620_read_attack_stage(object_view, &attack_stage);
  out->attack_stage = attack_stage;
  out->effects_header_valid = source.invisible_count_ok;
  out->invisible_count = source.invisible_count_ok ? source.invisible_count : 0;
  if (source.effects_valid) {
    if (source.effects_count > kMaxActiveEffects) return false;
    out->effects_active_valid = true;
    out->effect_count = static_cast<std::int32_t>(source.effects_count);
    for (std::uint32_t index = 0; index < source.effects_count; ++index) {
      const ObservedEffect &effect = source.effects[index];
      if (effect.name_size <= 0 || effect.name_size > 128) return false;
      ResidentCaptureEffect &target = out->effects[index];
      target.buff_global_id = effect.buff_global_id;
      target.remaining_ms = effect.remaining_ms;
      target.source_native_object_id = static_cast<std::uint32_t>(effect.source_native_id);
      target.source_entity_resolved = effect.source_resolved;
      target.source_entity_validated = effect.source_validated;
      target.name_size = effect.name_size;
      std::memcpy(target.name, effect.name, static_cast<std::size_t>(effect.name_size));
    }
  }
  // Android :1041-1042, :1113-1151: the full 28-field snapshot, with the
  // NativePhaseSnapshot defaults (INT_MIN / tick -1) preserved for every field
  // that was not measured. The previous partial adapter copied only the base,
  // movement and effective subsets and sourced buffs_validated from decay.
  NativePhaseSnapshot phase_snapshot = {};
  out->has_phase = resident_620_read_phase(capture, record.address, &object_view, &phase_snapshot);
  if (out->has_phase) resident_620_map_phase(phase_snapshot, &out->phase);
  TowerTroopRuntimeRecord tower;
  if (source.native_object_id > 0 &&
      latest_tower_troop_runtime(capture.generation, capture.state_epoch, capture.tick,
                                 static_cast<std::uint32_t>(source.native_object_id), &tower)) {
    out->tower_present = true;
    out->tower.kind = static_cast<std::uint8_t>(tower.kind);
    out->tower.tick = tower.tick;
    out->tower.charge_count = tower.charge_count;
    out->tower.max_charge_count = tower.max_charge_count;
    out->tower.recharge_elapsed_ms = tower.recharge_elapsed_ms;
    out->tower.recharge_duration_ms = tower.recharge_duration_ms;
    out->tower.start_delay_remaining_ms = tower.start_delay_remaining_ms;
    out->tower.start_delay_duration_ms = tower.start_delay_duration_ms;
    out->tower.cooking_contribution = tower.cooking_contribution;
    out->tower.contribution_needed = tower.contribution_needed;
    out->tower.throw_delay_remaining_ms = tower.throw_delay_remaining_ms;
    out->tower.target_native_object_id = tower.target_native_object_id;
  }
  return true;
}
bool resident_capture_object_pointer(void *context, std::int32_t slot, const void **out) {
  if (context == nullptr || out == nullptr) return false;
  const ResidentCaptureContext &capture = *static_cast<const ResidentCaptureContext *>(context);
  if (slot < 0 || slot >= capture.object_limit) return false;
  *out = capture.object_pointers[slot];
  return true;
}
bool resident_capture_combat_event(void *context, std::uint64_t sequence, ResidentCaptureCombatEvent *out) {
  if (context == nullptr || out == nullptr) return false;
  const ResidentCaptureContext &capture = *static_cast<const ResidentCaptureContext *>(context);
  *out = ResidentCaptureCombatEvent{};
  if (!capture.active || !capture.combat_tail_ready || sequence >= capture.combat_next_sequence) return false;
  AtomicCombatRecord record{};
  if (!eta_atomic_combat_record(capture.manager, static_cast<std::uint32_t>(capture.generation),
                                static_cast<std::uint32_t>(capture.state_epoch), capture.tick,
                                capture.combat_next_sequence, sequence, &record)) {
    CRPROBE_LOGI("resident capture: combat record unavailable sequence=%llu",
                 static_cast<unsigned long long>(sequence));
    return false;
  }
  const auto map_fact = [](const AtomicCombatFact &source, ResidentCaptureCombatFact *target) {
    target->present = source.present;
    target->validated = source.validated;
    target->visibility_validated = source.visibility_validated;
    target->native_object_id = source.native_object_id;
    target->owner = source.owner;
    target->object_index = source.object_index;
    target->secondary_index = source.secondary_index;
    target->card_id = source.card_id;
    target->object_kind = source.object_kind;
    target->position_x = source.position_x;
    target->position_y = source.position_y;
    target->invisible_count = source.invisible_count;
  };
  out->valid = true;
  out->sequence = record.sequence;
  out->generation = record.generation;
  out->state_epoch = record.state_epoch;
  out->tick = record.tick;
  out->kind = record.kind;
  out->pool = record.pool;
  out->terminal_reason = record.terminal_reason;
  out->lethal = record.lethal;
  out->caller_present = record.caller_offset != 0;
  out->cause_present = record.cause_sequence != 0;
  out->hook_offset = record.hook_offset;
  out->caller_offset = record.caller_offset;
  out->cause_sequence = record.cause_sequence;
  out->requested_amount = record.requested_amount;
  out->actual_amount = record.actual_amount;
  out->pre_hp = record.pre_hp;
  out->post_hp = record.post_hp;
  out->pre_builtin_shield = record.pre_builtin_shield;
  out->post_builtin_shield = record.post_builtin_shield;
  out->pre_buff_shield = record.pre_buff_shield;
  out->post_buff_shield = record.post_buff_shield;
  out->deployment.validated = record.deployment.validated;
  out->deployment.generation = record.deployment.generation;
  out->deployment.state_epoch = record.deployment.state_epoch;
  out->deployment.deployment_sequence = record.deployment.deployment_sequence;
  out->deployment.owner = record.deployment.owner;
  out->deployment.played_card_global_id = record.deployment.played_card_global_id;
  out->deployment.effective_card_global_id = record.deployment.effective_card_global_id;
  out->deployment.card_parameter = record.deployment.card_parameter;
  out->deployment.deck_slot = record.deployment.deck_slot;
  out->deployment.cost = record.deployment.cost;
  out->deployment.form_code = record.deployment.form_code;
  map_fact(record.target, &out->target);
  map_fact(record.immediate_source, &out->immediate_source);
  map_fact(record.source, &out->source);
  map_fact(record.projectile, &out->projectile);
  return true;
}
bool resident_capture_combat_tail(void *context, ResidentCaptureCombatTail *out) {
  if (context == nullptr || out == nullptr) return false;
  ResidentCaptureContext &capture = *static_cast<ResidentCaptureContext *>(context);
  *out = ResidentCaptureCombatTail{};
  std::int32_t tick = -1;
  std::uint64_t next = 0;
  if (!eta_atomic_boundary(capture.manager, static_cast<std::uint32_t>(capture.generation),
                           static_cast<std::uint32_t>(capture.state_epoch), &tick, &next) ||
      tick != capture.tick) {
    CRPROBE_LOGI("resident capture: combat boundary unavailable for manager=0x%llx",
                 static_cast<unsigned long long>(capture.manager));
    return false;
  }
  AtomicCombatFacts facts{};
  if (!eta_atomic_combat_facts(capture.manager, static_cast<std::uint32_t>(capture.generation),
                               static_cast<std::uint32_t>(capture.state_epoch), tick, next, &facts)) {
    CRPROBE_LOGI("resident capture: combat facts unavailable for manager=0x%llx",
                 static_cast<unsigned long long>(capture.manager));
    return false;
  }
  out->identity = facts.identity_matches;
  out->attested = facts.attested;
  out->installed = facts.installed;
  out->next = facts.next_sequence;
  out->epoch_first = facts.epoch_first_sequence;
  out->overflow = facts.overflow_count;
  out->rejected = facts.rejected_capture_count;
  capture.combat_next_sequence = facts.next_sequence;
  capture.combat_tail_ready = true;
  return true;
}
bool resident_capture_phase_tail(void *context, ResidentCapturePhaseTail *out) {
  if (context == nullptr || out == nullptr) return false;
  const ResidentCaptureContext &capture = *static_cast<const ResidentCaptureContext *>(context);
  *out = ResidentCapturePhaseTail{};
  out->identity = observationEvents().phase_ring.identity(capture.generation, capture.state_epoch);
  out->attested = g_ring_attested[5];
  out->installed = g_ring_installed[5];
  out->next = observationEvents().phase_ring.next_sequence.load(std::memory_order_acquire);
  out->rejected = out->identity ? observationEvents().phase_ring.rejected.load(std::memory_order_acquire) : 0;
  return true;
}
bool resident_capture_tower_tail(void *context, ResidentCaptureTowerTail *out) {
  if (context == nullptr || out == nullptr) return false;
  const ResidentCaptureContext &capture = *static_cast<const ResidentCaptureContext *>(context);
  *out = ResidentCaptureTowerTail{};
  out->identity = towerEvents().generation.load(std::memory_order_acquire) == capture.generation &&
                  towerEvents().state_epoch.load(std::memory_order_acquire) == capture.state_epoch;
  out->attested = g_tower_troop_runtime_hooks_attested.load(std::memory_order_acquire);
  out->installed = g_tower_troop_runtime_hooks_installed.load(std::memory_order_acquire);
  out->rejected = towerEvents().rejected_count.load(std::memory_order_acquire);
  return true;
}
// ===========================================================================
// CU-000117 projection helpers. The original rich builder reads raw object
// fields/readers directly for EVERY non-null vector slot; these helpers keep
// that one rendering body per slot, including the slots the stricter ordinary
// validation rejects.
// ===========================================================================
bool rich_read_i32(std::uint64_t address, std::int32_t *out) {
  std::uint32_t raw = 0;
  if (!read_u32(address, &raw)) return false;
  *out = static_cast<std::int32_t>(raw);
  return true;
}
bool rich_fill_components(std::uint64_t object, ObjectView *view) {
  std::uint64_t components_off = 0, capacity_off = 0, count_off = 0;
  if (!anchor_value(kLiveComponents, &components_off) ||
      !anchor_value(kLiveComponentsCap, &capacity_off) ||
      !anchor_value(kLiveComponentsCount, &count_off)) {
    return false;
  }
  std::uint32_t count = 0, capacity = 0;
  if (!read_u32(object + count_off, &count) || !read_u32(object + capacity_off, &capacity)) return false;
  view->component_count = count;
  view->component_capacity = capacity;
  if (count > capacity || capacity > static_cast<std::uint32_t>(kMaxComponentWalk)) return true;
  std::uint64_t array = 0;
  if (count == 0) {
    view->components_valid = true;
    return true;
  }
  if (!read_u64(object + components_off, &array) || array == 0) return true;
  // The same owned reader the entity pass uses: vtable PF_R, getter PF_X,
  // backlink==object and a 0..31 engine type.
  read_component_slots(object, array, view);
  view->components_valid = true;
  return true;
}
void rich_fill_tower(ObjectView *view, std::uint64_t generation, std::uint64_t state_epoch,
                     std::int64_t tick) {
  if (view->rich_native_object_id <= 0) return;
  TowerTroopRuntimeRecord tower;
  if (!latest_tower_troop_runtime(generation, state_epoch, tick,
                                  static_cast<std::uint32_t>(view->rich_native_object_id), &tower)) {
    return;
  }
  view->tower_record_present = true;
  view->tower_record_tick = tower.tick;
  if (tower.kind == TowerTroopRuntimeKind::DaggerDuchess) {
    view->dagger_ok = true;
    view->dagger_charge_count = tower.charge_count;
    view->dagger_max_charge_count = tower.max_charge_count;
    view->dagger_recharge_elapsed_ms = tower.recharge_elapsed_ms;
    view->dagger_recharge_duration_ms = tower.recharge_duration_ms;
  } else if (tower.kind == TowerTroopRuntimeKind::RoyalChef) {
    view->chef_ok = true;
    view->chef_start_delay_remaining_ms = tower.start_delay_remaining_ms;
    view->chef_start_delay_duration_ms = tower.start_delay_duration_ms;
    view->chef_cooking_contribution = tower.cooking_contribution;
    view->chef_contribution_needed = tower.contribution_needed;
    view->chef_throw_delay_remaining_ms = tower.throw_delay_remaining_ms;
    view->chef_target_known = tower.target_native_object_id != 0;
    view->chef_target_native_object_id = static_cast<std::int32_t>(tower.target_native_object_id);
  }
}
// Android cr_replay_probe.cpp:5270-5505 per-slot body. Returns false with the
// original named error when a candidate exists but fails validation; returns
// false with *named_error == nullptr only for an unreadable raw field (the
// original would fault; iOS refuses the section instead).
bool rich_project_object(const EntityRecord &record, std::uint64_t objects, std::int32_t object_count,
                         std::uint32_t slot, std::uint64_t object, std::uint64_t generation,
                         std::uint64_t state_epoch, std::int64_t tick, ObjectView *view,
                         const char **named_error) {
  *named_error = nullptr;
  *view = ObjectView{};
  view->slot = slot;
  view->address = object;
  EntityNativeIdentityView identity = {};
  if (!read_native_entity_identity(object, &identity)) {
    *named_error = "native object identity failed validation";
    return false;
  }
  view->rich_native_object_id = static_cast<std::int32_t>(identity.native_object_id);
  view->rich_owner = identity.owner;
  view->rich_object_index = identity.object_index;
  view->rich_secondary_index = identity.secondary_index;
  view->native_object_id = view->rich_native_object_id;
  view->owner = identity.owner;
  view->object_index = identity.object_index;
  view->secondary_index = identity.secondary_index;
  std::int32_t card_id = -1;
  if (!rich_read_i32(object + 0xac, &card_id) || !rich_read_i32(object + 0x7c, &view->x) ||
      !rich_read_i32(object + 0x80, &view->y) || !rich_read_i32(object + 0x84, &view->target_x) ||
      !rich_read_i32(object + 0x88, &view->target_y)) {
    return false;
  }
  view->rich_card_id = card_id;
  view->card_id = card_id;
  view->card_id_ok = true;
  view->card_id_sentinel = card_id == -1;
  if (!rich_fill_components(object, view)) return false;
  const bool type_two_valid =
      view->components_valid && view->component_count > 2 && view->components[2].present &&
      view->components[2].backlink_ok && view->components[2].type_valid && view->components[2].engine_type == 2;
  if (type_two_valid) {
    std::int32_t hitpoints = 0, maximum_hitpoints = 0;
    if (read_hitpoints(object, &hitpoints, &maximum_hitpoints)) {
      view->hp_known = true;
      view->hp = hitpoints;
      view->max_hp = maximum_hitpoints;
    }
    const std::uint64_t hitpoint_component = view->components[2].address;
    std::uint32_t shield_raw = 0, maximum_shield_raw = 0;
    std::uint64_t shield_backlink = 0;
    if (hitpoint_component != 0 && read_u64(hitpoint_component + 0x08, &shield_backlink) &&
        shield_backlink == object && read_u32(hitpoint_component + 0x28, &shield_raw) &&
        read_u32(hitpoint_component + 0x2c, &maximum_shield_raw)) {
      const std::int32_t shield = static_cast<std::int32_t>(shield_raw);
      const std::int32_t maximum_shield = static_cast<std::int32_t>(maximum_shield_raw);
      if (maximum_shield >= 0 && shield >= 0 && shield <= maximum_shield) {
        view->shield_ok = true;
        view->shield_current = shield;
        view->shield_max = maximum_shield;
      }
    }
  }
  if (view->components_valid && view->component_count > 0 && view->components[0].present &&
      view->components[0].backlink_ok && view->components[0].type_valid &&
      view->components[0].engine_type == 0) {
    const std::uint64_t attack_component = view->components[0].address;
    std::int32_t stage = 0;
    if (attack_component != 0 && rich_read_i32(attack_component + 0x20, &stage) && stage >= 0 && stage <= 255) {
      view->attack_stage_ok = true;
      view->attack_stage = stage;
    }
  }
  const bool gate_class =
      record.class_offset_ok &&
      (record.class_vptr_offset == 0x1423000 || record.class_vptr_offset == 0x1423c08 ||
       record.class_vptr_offset == 0x1423740 || record.class_vptr_offset == 0x1422e00);
  if (gate_class) {
    // The entity pass decoded these under the exact class gate; reuse the
    // SAME capture values, never a second enumeration.
    if (record.projectile_status == ObservedProjectileReadStatus::Invalid) {
      *named_error = "exact projectile candidate failed validation";
      return false;
    }
    view->projectile = record.projectile;
    if (!record.resource_not_applicable && !record.resource.valid) {
      *named_error = "exact entity resource candidate failed validation";
      return false;
    }
    view->resource = record.resource;
    view->resource.not_applicable = record.resource_not_applicable;
    view->effects_valid = record.effects_header_ok && record.effects_children_ok;
    view->effects_count = static_cast<std::uint32_t>(record.effects_count);
    std::memcpy(view->effects, record.effects, sizeof(view->effects));
    view->invisible_count_ok = record.effects_header_ok;
    view->invisible_count = record.invisible_count;
    view->target_reference_read = record.target_reference_read;
    view->target_reference_validated = record.target_reference_validated;
    view->target_reference_resolved = record.target_reference_resolved;
    view->target_reference_owner = record.target_reference_owner;
    view->target_reference_native_id = record.target_reference_native_id;
  } else {
    // Not a projectile/character: the original readers return
    // NotProjectile/NotApplicable for these classes.
    view->projectile = ObservedProjectile{};
    view->projectile.not_applicable = true;
    view->resource = ObservedEntityResource{};
    view->resource.not_applicable = true;
  }
  // Android read_native_type_three_state is gated by the slot-3 engine type,
  // not by a four-class allowlist. The entity pass already decoded the same
  // vector under that type gate; copy it for every class so a type-3 object
  // outside the four project-readable classes still emits its effects.
  view->effects_valid = record.effects_header_ok && record.effects_children_ok;
  view->effects_count = static_cast<std::uint32_t>(record.effects_count);
  std::memcpy(view->effects, record.effects, sizeof(view->effects));
  view->invisible_count_ok = record.effects_header_ok;
  view->invisible_count = record.invisible_count;
  // Android resolve_native_target_entity: type-0 component +0x10, then the
  // SAME bounded vector identity. Read it directly for every class instead
  // of trusting the stricter ordinary validation gate.
  view->target_reference_read = false;
  view->target_reference_validated = false;
  view->target_reference_resolved = false;
  view->target_reference_owner = -1;
  view->target_reference_native_id = 0;
  if (view->components_valid && view->component_count > 0 && view->components[0].present &&
      view->components[0].backlink_ok && view->components[0].type_valid &&
      view->components[0].engine_type == 0) {
    std::uint64_t target = 0;
    if (view->components[0].address != 0 && read_u64(view->components[0].address + 0x10, &target)) {
      view->target_reference_read = true;
      if (target == 0) {
        view->target_reference_validated = true;
      } else {
        for (std::int32_t slot = 0; slot < object_count; ++slot) {
          std::uint64_t candidate = 0;
          if (!read_u64(objects + static_cast<std::uint64_t>(slot) * sizeof(std::uint64_t), &candidate) ||
              candidate != target) {
            continue;
          }
          EntityNativeIdentityView target_identity = {};
          if (!read_native_entity_identity(target, &target_identity) ||
              !native_object_id_is_unique_in_vector(target, objects, object_count,
                                                    target_identity.native_object_id)) {
            break;
          }
          view->target_reference_validated = true;
          view->target_reference_resolved = true;
          view->target_reference_owner = target_identity.owner;
          view->target_reference_native_id = static_cast<std::int32_t>(target_identity.native_object_id);
          break;
        }
      }
    }
  }
  view->periodic_attack_modifier_status =
      read_native_periodic_attack_modifier_state(object, objects, object_count, &view->periodic_attack_modifier);
  if (view->periodic_attack_modifier_status == NativePeriodicAttackModifierReadStatus::Invalid) {
    *named_error = "exact periodic attack modifier failed validation";
    return false;
  }
  view->capture_runtime_status =
      read_native_capture_runtime_state(object, objects, object_count, &view->capture_runtime);
  if (view->capture_runtime_status == NativeCaptureRuntimeReadStatus::Invalid) {
    *named_error = "exact capture runtime failed validation";
    return false;
  }
  view->threshold_relocation_status = read_native_threshold_relocation_state(object, &view->threshold_relocation);
  if (view->threshold_relocation_status == NativeThresholdRelocationReadStatus::Invalid) {
    *named_error = "exact threshold relocation runtime failed validation";
    return false;
  }
  std::int32_t signed_global_id = 0;
  const std::uint64_t logic_data = remaining_object_data(object);
  if (!remaining_data_global_id(logic_data, &signed_global_id)) {
    *named_error = "live object lacks exact LogicData identity";
    return false;
  }
  view->data_global_id = static_cast<std::uint32_t>(signed_global_id);
  view->has_global_id = true;
  view->phase_base = record.phase_base;
  view->phase_decay = record.phase_decay;
  view->phase_movement = record.phase_movement;
  view->phase_effective = record.phase_effective;
  rich_fill_tower(view, generation, state_epoch, tick);
  return true;
}
}  // namespace
bool dagger_prepare_owned_load(const MatchState& owner) { return dagger_bind_and_begin(owner); }
void dagger_begin_analysis_epoch(const MatchState& state) {
  if (replay::detached && g_dagger_runtime_installed && g_chef_runtime_installed)
    daggerEvents().dagger_state.begin({state.manager, state.world, state.generation, state.state_epoch});
}
void dagger_end_owned_epoch() {
  std::lock_guard<std::recursive_mutex> lock(daggerEvents().dagger_state.mutex);
  // Owner/token invalidation is the port's mechanism for the reference's
  // combat-context close. The tower ring, next sequence, rejected counter,
  // identity and installation flags belong to begin/install, not to end
  // (Android tower_troop_runtime_telemetry.inc:62-69 has no end path).
  daggerEvents().dagger_state.reset();
  // A detached world owns the token above, not the live carrier bindings.
  if (replay::detached) return;
  g_dagger_runtime_installed=false;
  g_chef_runtime_installed=false;
}
const char *const kAtomicBreakEnv = "CRPROBE_ATOMIC_BREAK";
// CU-000117: Android build_rich_observation_json (cr_replay_probe.cpp:4950-5624).
// One standalone response over every slot of the SAME object vector; the
// ordinary/atomic projections do not substitute for it.
bool encode_rich_observation(std::uint64_t manager, std::uint64_t generation, char *out,
                             std::size_t capacity, bool *complete_out, std::uint64_t capture_epoch) {
  if (complete_out != nullptr) *complete_out = false;
  if (manager == 0 || out == nullptr || capacity < 4096) return false;
  const auto fail_graph = [&](const char *error) -> bool {
    std::snprintf(out, capacity, "{\"ok\":false,\"schema\":\"%s\",\"error\":\"%s\"}", kRichSchema, error);
    return false;
  };
  const auto fail_named = [&](const char *error, std::uint32_t slot) -> bool {
    std::snprintf(out, capacity,
                  "{\"ok\":false,\"schema\":\"%s\",\"error\":\"%s\",\"slot\":%u}",
                  kRichSchema, error, slot);
    return false;
  };
  const auto fail_stage = [&](const char *stage, std::size_t bytes_used) -> bool {
    std::snprintf(out, capacity,
                  "{\"ok\":false,\"schema\":\"%s\",\"error\":\"rich observation section failed to "
                  "encode\",\"stage\":\"%s\",\"bytesUsed\":%llu,\"capacity\":%llu}",
                  kRichSchema, stage, static_cast<unsigned long long>(bytes_used),
                  static_cast<unsigned long long>(capacity));
    return false;
  };
  std::uint64_t world = 0, king_tower = 0, object_manager = 0;
  if (!read_u64(manager + 0xa8, &world) || world == 0 || !read_u64(world + 0xe0, &king_tower) ||
      king_tower == 0 || !read_u64(king_tower + 0x10, &object_manager) || object_manager == 0) {
    return fail_graph("active object graph is not ready");
  }
  std::uint64_t objects = 0;
  std::uint32_t capacity_raw = 0, count_raw = 0;
  if (!read_u64(object_manager + 0x08, &objects) || !read_u32(object_manager + 0x10, &capacity_raw) ||
      !read_u32(object_manager + 0x14, &count_raw)) {
    return fail_graph("active object vector is invalid");
  }
  const std::int32_t vector_count = static_cast<std::int32_t>(count_raw);
  const std::int32_t vector_capacity = static_cast<std::int32_t>(capacity_raw);
  if (vector_count < 0 || vector_capacity < vector_count || vector_capacity > 100000 ||
      (vector_count != 0 && objects == 0)) {
    return fail_graph("active object vector is invalid");
  }
  std::int32_t tick = -1;
  std::uint32_t tick_raw = 0;
  if (read_u32(manager + 0x60, &tick_raw) && tick_raw <= static_cast<std::uint32_t>(INT32_MAX)) {
    tick = static_cast<std::int32_t>(tick_raw);
  }
  const std::uint64_t state_epoch =
      capture_epoch != 0 ? capture_epoch : probe_runtime_state_epoch(manager, generation);
  constexpr std::uint32_t kRichObjectBound = 256;
  const std::uint32_t limit =
      static_cast<std::uint32_t>(vector_count) < kRichObjectBound ? static_cast<std::uint32_t>(vector_count)
                                                                  : kRichObjectBound;
  std::unique_ptr<EntityRecord, decltype(&std::free)> record_storage(
      static_cast<EntityRecord *>(std::calloc(kRichObjectBound, sizeof(EntityRecord))), &std::free);
  if (!record_storage) return fail_stage("objects", 0);
  EntityRecord *records = record_storage.get();
  EntitySummary summary = {};
  // Android :4958-4977,:5253. Enumerate the tuple this builder already read;
  // the entity walk must never re-sample the manager-owned vector.
  const EntityOmCapture entity_capture{world, object_manager, objects, capacity_raw, count_raw};
  const std::uint32_t written =
      enumerate_entities_om(entity_capture, records, kRichObjectBound, &summary, tick);
  if (!summary.enumeration_ok) {
    if (std::strncmp(summary.enumeration_reason, "world-null", 10) == 0 ||
        std::strncmp(summary.enumeration_reason, "world-player-null", 17) == 0 ||
        std::strncmp(summary.enumeration_reason, "object-manager-null", 19) == 0) {
      return fail_graph("active object graph is not ready");
    }
    if (std::strncmp(summary.enumeration_reason, "object-vector-", 14) == 0) {
      return fail_graph("active object vector is invalid");
    }
    return fail_stage("objects", 0);
  }
  std::size_t used = 0;
  JsonWriter json(out, capacity, used);
  json.begin_object();
  json.field("ok", true);
  json.field("schema", kRichSchema);
  json.begin_array("statusEnum");
  json.element(kAuthoritative);
  json.element(kDerived);
  json.element("pending");
  json.element(kUnavailable);
  json.end_array();
  json.field("generation", static_cast<long long>(generation));
  json.field("stateEpoch", static_cast<long long>(state_epoch));
  json.field("tick", static_cast<long long>(tick));
  json.begin_object("provenance");
  write_decl_face(json, kProvenance, kProvenanceCount, kProvenanceOrder,
                  sizeof(kProvenanceOrder) / sizeof(kProvenanceOrder[0]));
  json.end_object();
  json.begin_object("capabilities");
  write_decl_face(json, kCapabilities, kCapabilityCount, kCapabilityOrder,
                  sizeof(kCapabilityOrder) / sizeof(kCapabilityOrder[0]));
  json.end_object();
  json.field("count", static_cast<long long>(vector_count));
  json.begin_array("objects");
  std::int32_t returned = 0;
  bool truncated = static_cast<std::uint32_t>(vector_count) > kRichObjectBound;
  char item[48 * 1024] = {};
  for (std::uint32_t index = 0; index < limit; ++index) {
    std::uint64_t object = 0;
    if (!read_u64(objects + static_cast<std::uint64_t>(index) * sizeof(std::uint64_t), &object)) {
      return fail_stage("objects", used);
    }
    std::size_t item_used = 0;
    JsonWriter item_json(item, sizeof(item), item_used);
    if (object == 0) {
      item_json.begin_object();
      item_json.field("slot", static_cast<long long>(index));
      item_json.field("null", true);
      item_json.end_object();
    } else {
      if (index >= written) return fail_stage("objects", used);
      const EntityRecord &record = records[index];
      if (!record.present || record.address != object) return fail_stage("objects", used);
      if (!record.raw_identity_valid || !record.identity_unique) {
        return fail_named("native object identity failed validation", index);
      }
      ObjectView view;
      const char *named_error = nullptr;
      if (!rich_project_object(record, objects, vector_count, index, object, generation, state_epoch, tick,
                               &view, &named_error)) {
        if (named_error != nullptr) return fail_named(named_error, index);
        return fail_stage("objects", used);
      }
      write_rich_object(item_json, view, tick, generation, state_epoch);
      if (!item_json.good()) {
        truncated = true;
        break;
      }
    }
    if (used + item_used + 96 >= capacity) {
      truncated = true;
      break;
    }
    if (!json.append("%s%s", returned == 0 ? "" : ",", item)) {
      return fail_stage("objects", used);
    }
    ++returned;
  }
  json.end_array();
  // Android :5514-5520: both player runtimes come from the SAME captured
  // vector; a failure is the section encode failure, never a partial player.
  // Android :5514-5520 writes both player runtimes directly into the outer
  // response; this produces the array into the remaining destination span.
  if (!json.append(",\"players\":")) return fail_stage("objects-close", used);
  const std::size_t remaining = capacity > used ? capacity - used : 0;
  std::size_t player_written = 0;
  int failed_owner = -1;
  if (remaining < 1024 ||
      !engine_observed_hero_players(world, object_manager, objects, vector_count, out + used, remaining,
                                    &failed_owner, &player_written)) {
    return fail_stage(failed_owner == 1 ? "player-1-runtime" : "player-0-runtime", used);
  }
  used += player_written;
  out[used] = '\0';
  std::unique_ptr<Capture, decltype(&std::free)> capture_storage(
      static_cast<Capture *>(std::calloc(1, sizeof(Capture))), &std::free);
  if (!capture_storage) return fail_stage("combat-events", used);
  Capture &capture = *capture_storage;
  capture.generation = generation;
  capture.state_epoch = state_epoch;
  capture.tick = tick;
  capture.manager = manager;
  capture.world = world;
  std::unique_ptr<char, decltype(&std::free)> event_json(
      combat_events_ring_json(manager, static_cast<std::uint32_t>(generation),
                              static_cast<std::uint32_t>(state_epoch), tick, capacity),
      &std::free);
  if (!event_json) return fail_stage("combat-events", used);
  capture.combat_event_json = event_json.get();
  if (!json.append(",\"combatEvents\":")) return fail_stage("combat-events-label", used);
  if (!write_combat_events(json, capture)) return fail_stage("combat-events", used);
  const char *ring_stage = nullptr;
  if (!write_runtime_telemetry_rings(json, capture, &ring_stage)) {
    return fail_stage(ring_stage != nullptr ? ring_stage : "footer", used);
  }
  if (!json.append(",\"returned\":%d,\"truncated\":%s}", returned, truncated ? "true" : "false")) {
    return fail_stage("footer", used);
  }
  if (complete_out != nullptr) *complete_out = !truncated;
  return true;
}

bool encode_observe_atomic(const AtomicInputs &inputs, char *out, std::size_t capacity, AtomicReport *report) {
  AtomicReport local = {};
  local.fixture = observe_fixture_enabled();
  std::size_t used = 0;
  JsonWriter json(out, capacity, used);
  g_last_break[0] = '\0';

  // Only the live path is atomic: it is the one authoritative object vector both
  // views can be projected from.
  if (!inputs.live) {
    local.error = "needs_gap";
    std::snprintf(local.gap, sizeof(local.gap), "%s", "atomic-live-only");
    std::snprintf(local.missing, sizeof(local.missing),
                  "observe-atomic is only defined on the authoritative live path (mgr+0xa8 -> world+0xe0 -> om)");
    if (report != nullptr) *report = local;
    write_failure(out, capacity, json, local, local.fixture);
    return false;
  }

  // Android :5670,5704,5743. Recheck the same runner identity at each
  // envelope boundary, even though both projections share a single collect.
  std::int32_t identity_mode = 0, identity_tick = -1;
  std::uint64_t identity_manager = 0, identity_generation = 0;
  std::uint32_t identity_epoch = 0;
  const auto refuse_atomic_observation = [&](const char *error) {
    std::snprintf(out, capacity, "{\"ok\":false,\"schema\":\"%s\",\"error\":\"%s\"}", kAtomicSchema, error);
    local.ok = false;
    local.error = error;
    if (report != nullptr) *report = local;
    return false;
  };
  constexpr const char *kIdentityChanged = "manager identity changed during atomic observation";
  if (inputs.required_identity_lane) {
    if (!probe_observation_capture_identity(&identity_mode, &identity_manager, &identity_generation,
                                             &identity_epoch, &identity_tick) || identity_manager == 0) {
      return refuse_atomic_observation("active manager is not ready for atomic observation");
    }
    if (identity_mode != static_cast<std::int32_t>(*inputs.required_identity_lane) ||
        identity_manager != inputs.manager || identity_generation != inputs.generation ||
        identity_epoch != inputs.state_epoch) {
      return refuse_atomic_observation(kIdentityChanged);
    }
  }
  const auto same_capture_identity = [&]() {
    return !inputs.required_identity_lane ||
           probe_observation_capture_identity_matches(identity_mode, identity_manager, identity_generation,
                                                       identity_epoch, identity_tick);
  };

  // ---- ONE collect() pass: the SAME pass the `observe` verb runs ----------
  ObserveInputs observe_inputs;
  observe_inputs.manager = inputs.manager;
  observe_inputs.world = inputs.world;
  observe_inputs.tick_counter = inputs.tick_counter;
  observe_inputs.tick_counter_u32 = inputs.tick_counter_u32;
  observe_inputs.steps = inputs.steps;
  observe_inputs.live = true;
  observe_inputs.tick_unverified = inputs.tick_unverified;
  observe_inputs.generation = inputs.generation;
  observe_inputs.state_epoch = inputs.state_epoch;
  observe_inputs.snapshot_handles = inputs.snapshot_handles;
  std::unique_ptr<AtomicOrdinary, decltype(&std::free)> ordinary_storage(
      static_cast<AtomicOrdinary *>(std::calloc(1, sizeof(AtomicOrdinary))), &std::free);
  if (!ordinary_storage) {
    local.error = "needs_gap";
    std::snprintf(local.gap, sizeof(local.gap), "%s", "atomic-allocation-failed");
    std::snprintf(local.missing, sizeof(local.missing), "%s", "bounded capture scratch allocation failed");
    if (report != nullptr) *report = local;
    write_failure(out, capacity, json, local, local.fixture);
    return false;
  }
  AtomicOrdinary &ordinary = *ordinary_storage;
  std::int32_t event_boundary_tick=-1;std::uint64_t event_boundary_sequence=0;
  // A4: the owned-ring boundary is probed for EVERY observe-atomic on a
  // configured owned match; when it holds, the plain verb routes to the real
  // producer envelope below instead of the shape-A placeholder.
  const bool event_boundary_ok=eta_atomic_boundary(inputs.manager,inputs.generation,inputs.state_epoch,&event_boundary_tick,&event_boundary_sequence);
  if(inputs.include_unattested_events && !event_boundary_ok){
    local.error="needs_gap";std::snprintf(local.gap,sizeof(local.gap),"%s","atomic-event-producer-unavailable");
    write_failure(out,capacity,json,local,local.fixture);return false;
  }
  if (!observe_collect_ordinary(observe_inputs, &ordinary)) {
    // Android :5688-5695 translates the ordinary builder's failure into the
    // atomic schema. Only errors from the rich builder are forwarded verbatim.
    if (inputs.required_identity_lane) {
      return refuse_atomic_observation("failed to encode atomic ordinary observation");
    }
    // Original rich graph failures carry the rich schema and their own name.
    const char *rich_error = nullptr;
    if (!local.fixture) {
      if (std::strcmp(ordinary.gap, "world-null") == 0 ||
          std::strcmp(ordinary.gap, "world-player-null") == 0 ||
          std::strcmp(ordinary.gap, "object-manager-null") == 0) {
        rich_error = "active object graph is not ready";
      } else if (std::strcmp(ordinary.gap, "object-vector-inconsistent") == 0) {
        rich_error = "active object vector is invalid";
      } else if (std::strcmp(ordinary.gap, "native-object-identity-failed") == 0) {
        rich_error = "native object identity failed validation";
      }
    }
    if (rich_error != nullptr) {
      std::snprintf(out, capacity, "{\"ok\":false,\"schema\":\"%s\",\"error\":\"%s\"}", kRichSchema,
                    rich_error);
      local.ok = false;
      local.error = rich_error;
      std::snprintf(local.gap, sizeof(local.gap), "%s", rich_error);
      if (report != nullptr) *report = local;
      return false;
    }
    local.error = "needs_gap";
    std::snprintf(local.gap, sizeof(local.gap), "%s", ordinary.gap);
    std::snprintf(local.missing, sizeof(local.missing), "%s", ordinary.missing);
    if (report != nullptr) *report = local;
    write_failure(out, capacity, json, local, local.fixture);
    return false;
  }
  if (inputs.required_identity_lane && !ordinary.battle.readable) {
    return refuse_atomic_observation("failed to encode atomic ordinary observation");
  }
  if (inputs.required_identity_lane && ordinary.tick != identity_tick) {
    return refuse_atomic_observation(kIdentityChanged);
  }
  if (ordinary.truncation_risk || ordinary.count > kMaxAtomicObjects) {
    // The atomic contract has no truncation (rich.truncated must be false and the
    // two counts must be equal), so a partially enumerated vector is refused.
    if (inputs.required_identity_lane) {
      return refuse_atomic_observation("atomic ordinary observation exceeded the complete 256-object bound");
    }
    local.error = "needs_gap";
    std::snprintf(local.gap, sizeof(local.gap), "%s", "atomic-object-vector-truncated");
    std::snprintf(local.missing, sizeof(local.missing),
                  "om count=%u but only %u slot(s) were enumerable and the capture bound is %u; an atomic capture "
                  "may not be truncated",
                  ordinary.om_count, ordinary.slots_written, kMaxAtomicObjects);
    if (report != nullptr) *report = local;
    write_failure(out, capacity, json, local, local.fixture);
    return false;
  }

  std::unique_ptr<Capture, decltype(&std::free)> capture_storage(
      static_cast<Capture *>(std::calloc(1, sizeof(Capture))), &std::free);
  if (!capture_storage) {
    local.error = "needs_gap";
    std::snprintf(local.gap, sizeof(local.gap), "%s", "atomic-allocation-failed");
    std::snprintf(local.missing, sizeof(local.missing), "%s", "bounded capture scratch allocation failed");
    if (report != nullptr) *report = local;
    write_failure(out, capacity, json, local, local.fixture);
    return false;
  }
  Capture &capture = *capture_storage;
  capture.combat_installed=false;capture.combat_attested=false;capture.combat_complete=true;
  capture.combat_events_empty=true;capture.combat_rejected=0;
  capture.tick = ordinary.tick;
  capture.steps = ordinary.steps;
  capture.generation = ordinary.generation;
  capture.state_epoch = ordinary.state_epoch;
  capture.manager = inputs.manager;
  capture.world = inputs.world;
  std::unique_ptr<char,decltype(&std::free)> event_json(nullptr,&std::free);
  const bool want_producer=inputs.include_unattested_events||event_boundary_ok;
  if(want_producer){
    if(event_boundary_ok && event_boundary_tick==ordinary.tick)
      event_json.reset(eta_atomic_event_json(inputs.manager,inputs.generation,inputs.state_epoch,static_cast<std::int32_t>(ordinary.tick),event_boundary_sequence,capacity));
    if(inputs.include_unattested_events && !event_json){local.error="needs_gap";std::snprintf(local.gap,sizeof(local.gap),"%s","atomic-event-boundary-changed-or-unavailable");write_failure(out,capacity,json,local,local.fixture);return false;}
    if(event_json){
      AtomicCombatFacts facts{};
      if(!eta_atomic_combat_facts(inputs.manager,inputs.generation,inputs.state_epoch,static_cast<std::int32_t>(ordinary.tick),event_boundary_sequence,&facts)){local.error="needs_gap";std::snprintf(local.gap,sizeof(local.gap),"%s","atomic-event-producer-facts-unavailable");write_failure(out,capacity,json,local,local.fixture);return false;}
      capture.combat_event_json=event_json.get();
      capture.combat_installed=facts.installed;capture.combat_attested=facts.attested;
      capture.combat_complete=facts.complete;capture.combat_events_empty=facts.events_empty;
      capture.combat_rejected=facts.rejected_capture_count;
    }
  }

  capture.fixture = ordinary.fixture;
  capture.tick_unverified = ordinary.tick_unverified;
  capture.players_live = ordinary.players_live;
  capture.battle_result_readable = ordinary.battle.readable;
  capture.battle_finalized = ordinary.battle.finalized;
  capture.world_result_raw = ordinary.battle.world_result_raw;
  capture.slots_rejected = ordinary.rejected_slots;
  for (int owner = 0; owner < 2; ++owner) {
    capture.player_elixir_raw[owner] = ordinary.player_elixir_raw[owner];
    capture.player_crowns_raw[owner] = ordinary.player_crowns_raw[owner];
    capture.player_account_id[owner] = ordinary.player_account_id[owner];
    capture.player_cards[owner] = ordinary.player_cards[owner];
  }
  capture.count = ordinary.count;
  capture.om_count = ordinary.om_count;
  capture.snapshot_handles = ordinary.snapshot_handles;
  capture.queued_commands = ordinary.queued_commands;

  // TEST-ONLY breaking switches: only while the TEST-ONLY live fixture is armed.
  const char *break_knob = std::getenv(kAtomicBreakEnv);
  if (observe_live_fixture_active() && break_knob != nullptr && break_knob[0] != '\0') {
    std::snprintf(g_last_break, sizeof(g_last_break), "%s", break_knob);
    capture.break_drop_rich = std::strcmp(break_knob, "drop-rich") == 0;
    capture.break_status = std::strcmp(break_knob, "status") == 0;
    capture.break_mismatch = std::strcmp(break_knob, "mismatch") == 0;
  }

  // Android cr_replay_probe.cpp:5258-5480: per non-null object the rich body
  // checks identity, then projectile, entity resource, periodic modifier,
  // capture runtime, threshold relocation and the LogicData identity, each
  // with its OWN named schema+slot failure. Never collapse them into one
  // single composite needs_gap taxonomy.
  if (!local.fixture) {
    auto rich_named_failure = [&](const char *error, std::uint32_t slot) -> bool {
      if (out != nullptr && capacity != 0) {
        std::snprintf(out, capacity, "{\"ok\":false,\"schema\":\"%s\",\"error\":\"%s\",\"slot\":%u}",
                      kRichSchema, error, slot);
      }
      local.ok = false;
      local.error = error;
      std::snprintf(local.gap, sizeof(local.gap), "%s", error);
      std::snprintf(local.missing, sizeof(local.missing), "slot %u", slot);
      if (report != nullptr) *report = local;
      return false;
    };
    // Identity/uniqueness applies to EVERY non-null slot of the captured
    // vector, not only the fully validated records.
    std::uint32_t entity_count = 0;
    const EntityRecord *records = last_entities(&entity_count);
    for (std::uint32_t index = 0; index < entity_count; ++index) {
      const EntityRecord &record = records[index];
      if (!record.present) continue;
      if (!record.raw_identity_valid || !record.identity_unique) {
        return rich_named_failure("native object identity failed validation", record.slot);
      }
    }
    for (std::uint32_t i = 0; i < ordinary.count; ++i) {
      const AtomicOrdinaryObject &source = ordinary.objects[i];
      // Same order as the original per-object body.
      if (!(source.projectile.not_applicable || source.projectile.valid)) {
        return rich_named_failure("exact projectile candidate failed validation", i);
      }
      if (!(source.resource.not_applicable || source.resource.valid)) {
        return rich_named_failure("exact entity resource candidate failed validation", i);
      }
      if (!(source.optional_runtime_not_applicable[0] ||
            source.periodic_attack_modifier_status == NativePeriodicAttackModifierReadStatus::Valid)) {
        return rich_named_failure("exact periodic attack modifier failed validation", i);
      }
      if (!(source.optional_runtime_not_applicable[1] ||
            source.capture_runtime_status == NativeCaptureRuntimeReadStatus::Valid)) {
        return rich_named_failure("exact capture runtime failed validation", i);
      }
      if (!(source.optional_runtime_not_applicable[2] ||
            source.threshold_relocation_status == NativeThresholdRelocationReadStatus::Valid)) {
        return rich_named_failure("exact threshold relocation runtime failed validation", i);
      }
      if (!source.data_global_id_ok) {
        return rich_named_failure("live object lacks exact LogicData identity", i);
      }
    }
  }

  // ---- mandatory anchors for the rich-only evidence ------------------------
  std::uint64_t components_off = 0;
  std::uint64_t components_cap = 0;
  std::uint64_t components_count = 0;
  if (!anchor_value(kLiveComponents, &components_off) || !anchor_value(kLiveComponentsCap, &components_cap) ||
      !anchor_value(kLiveComponentsCount, &components_count)) {
    local.error = "needs_gap";
    std::snprintf(local.gap, sizeof(local.gap), "%s", "atomic-offset-missing");
    std::snprintf(local.missing, sizeof(local.missing),
                  "the component anchors (object+0x18/+0x20/+0x24, ent3 runtime family) are not located");
    if (report != nullptr) *report = local;
    write_failure(out, capacity, json, local, local.fixture);
    return false;
  }

  char failure[256] = {};
  for (std::uint32_t index = 0; index < capture.count; ++index) {
    const AtomicOrdinaryObject &source = ordinary.objects[index];
    ObjectView &object = capture.objects[index];
    object.slot = index;
    object.address = source.address;
    object.native_object_id = source.native_object_id;
    object.owner = source.owner;
    object.object_index = source.object_index;
    object.secondary_index = source.secondary_index;
    object.card_id_ok = source.card_id != 0x7FFFFFFF;
    object.card_id_sentinel = object.card_id_ok && source.card_id == -1;
    object.card_id = object.card_id_ok ? source.card_id : -1;  // unread stays -1 on the wire
    object.x = source.x;
    object.y = source.y;
    object.hp_known = source.hp_known;
    object.hp = source.hp;
    object.max_hp = source.max_hp;
    object.rich_native_object_id = source.native_object_id;
    object.rich_owner = source.owner;
    object.rich_object_index = source.object_index;
    object.rich_secondary_index = source.secondary_index;
    object.projectile = source.projectile;
    object.resource = source.resource;
    object.periodic_attack_modifier = source.periodic_attack_modifier;
    object.periodic_attack_modifier_status = source.periodic_attack_modifier_status;
    object.capture_runtime = source.capture_runtime;
    object.capture_runtime_status = source.capture_runtime_status;
    object.threshold_relocation = source.threshold_relocation;
    object.threshold_relocation_status = source.threshold_relocation_status;
    object.runtime_paths_verified = (source.resource.not_applicable || source.resource.valid) && source.optional_queue_scan_complete &&
        (source.optional_runtime_not_applicable[0] ||
         source.periodic_attack_modifier_status == NativePeriodicAttackModifierReadStatus::Valid) &&
        (source.optional_runtime_not_applicable[1] ||
         source.capture_runtime_status == NativeCaptureRuntimeReadStatus::Valid) &&
        (source.optional_runtime_not_applicable[2] ||
         source.threshold_relocation_status == NativeThresholdRelocationReadStatus::Valid);
    object.rich_card_id = capture.break_mismatch && index == 0 ? 999 : object.card_id;
    object.target_position_ok = source.target_position_ok; object.target_x = source.target_x; object.target_y = source.target_y;
    object.target_reference_read = source.target_reference_read; object.target_reference_validated = source.target_reference_validated;
    object.target_reference_resolved = source.target_reference_resolved; object.target_reference_owner = source.target_reference_owner;
    object.target_reference_native_id = source.target_reference_native_id;
    object.shield_ok = source.shield_ok; object.shield_current = source.shield_current; object.shield_max = source.shield_max;
    object.attack_stage_ok = source.attack_stage_ok; object.attack_stage = source.attack_stage;
    object.effects_valid = source.effects_valid; object.effects_count = source.effects_count;
    object.invisible_count_ok = source.invisible_count_ok; object.invisible_count = source.invisible_count;
    std::memcpy(object.effects, source.effects, sizeof(object.effects));
    object.phase_base = source.phase_base;
    object.phase_decay = source.phase_decay;
    object.phase_movement = source.phase_movement;
    object.phase_effective = source.phase_effective;
    object.action_runtime = source.action_runtime;
    // dataGlobalId: candidate offset, READ (never invented). Unreadable =>
    // structured refusal, because the v3 validator has no null option there.
    char reason[128] = {};
    const bool gid_ok = source.data_global_id_ok ||
        (local.fixture && read_data_global_id(source.address, &object.data_global_id, reason, sizeof(reason)));
    if (source.data_global_id_ok) object.data_global_id = source.data_global_id;
    if (!gid_ok) {
      local.error = "needs_gap";
      std::snprintf(local.gap, sizeof(local.gap), "%s", "atomic-data-global-id-unavailable");
      std::snprintf(local.missing, sizeof(local.missing),
                    "slot%u: dataGlobalId could not be read at the candidate offset (%s) and the v3 validator "
                    "accepts no null there; refusing instead of inventing a number",
                    index, reason);
      if (report != nullptr) *report = local;
      write_failure(out, capacity, json, local, local.fixture);
      return false;
    }
    object.has_global_id = true;
    // CU-000083 / C12-B5: the live and fixture captures project the component
    // inventory with the SAME owned read_component_slots() reader. Android
    // read_native_component_inventory (cr_replay_probe.cpp:3137-3187) requires
    // PF_R on the component vtable and PF_X on its +0x20 type getter before it
    // invokes that getter. The old live branch copied the sibling walk
    // (probe_observe_entities.cpp:792-812), which proved only
    // image_offset_plausible plus a pure movz/ret decode and therefore accepted
    // components Android rejects. The reader and this consumer are in the same
    // TU, so this needs no export and no duplicate PF_R/PF_X proof. The
    // accepted component set is narrowed to the Android predicate.
    {
      std::uint32_t raw_count=0,raw_capacity=0;std::uint64_t component_array=0;
      if (read_u32(source.address+components_count,&raw_count) && read_u32(source.address+components_cap,&raw_capacity)) {
        object.component_count=raw_count;object.component_capacity=raw_capacity;
        if(raw_count==0 && raw_capacity<=64)object.components_valid=true;
        else if(raw_count<=raw_capacity && raw_capacity<=64 && read_u64(source.address+components_off,&component_array) && component_array) {
          read_component_slots(source.address,component_array,&object);object.components_valid=object.components_walked==object.component_count;
        }
      }
    }
    object.action_runtime = source.action_runtime;
    if (source.inventory_count > 0 && source.inventory[0].present && source.inventory[0].engine_type == 0) {
      std::uint64_t component_array = 0;
      if (read_u64(source.address + components_off, &component_array) && component_array != 0 &&
          read_u64(component_array, &object.special_component_address) && object.special_component_address != 0) {
        object.special_component_ok = true;
      }
    }
    telemetry_sample_object(&object);
  }
  if (failure[0] != '\0') {
    local.error = "needs_gap";
    std::snprintf(local.gap, sizeof(local.gap), "%s", "atomic-component-unreadable");
    std::snprintf(local.missing, sizeof(local.missing), "%s", failure);
    if (report != nullptr) *report = local;
    write_failure(out, capacity, json, local, local.fixture);
    return false;
  }

  // Fold this capture's measured edges into the runtime rings BEFORE the gate,
  // so the self-check evaluates the exact event arrays that will be written.
  telemetry_observe_capture(capture);
  {
    std::lock_guard<std::recursive_mutex> lock(daggerEvents().dagger_state.mutex);
    snapshot_tower_troop_runtime(capture);
  }


  // ---- THE GATE -----------------------------------------------------------
  self_check(capture);
  std::uint32_t passed = 0;
  for (std::uint32_t index = 0; index < g_check_count; ++index) {
    if (g_checks[index].pass) ++passed;
  }
  local.checks_passed = passed;
  local.checks_total = g_check_count;
  local.count = capture.count;
  local.rejected_slots = capture.slots_rejected;
  if (!g_last_ok) {
    const char *failed_detail = "";
    for (std::uint32_t index = 0; index < g_check_count; ++index) {
      if (!g_checks[index].pass) {
        failed_detail = g_checks[index].detail;
        break;
      }
    }
    local.ok = false;
    local.error = "atomic-selfcheck-failed";
    std::snprintf(local.gap, sizeof(local.gap), "%s", "atomic-selfcheck-failed");
    std::snprintf(local.check, sizeof(local.check), "%s", g_last_failure);
    std::snprintf(local.missing, sizeof(local.missing),
                  "refusing to emit a capture that fails its own contract gate: %s (%s)", g_last_failure,
                  failed_detail);
    if (report != nullptr) *report = local;
    write_failure(out, capacity, json, local, local.fixture);
    return false;
  }

  // ---- serialise ----------------------------------------------------------
  json.begin_object();
  json.field("ok", true);
  json.field("schema", kAtomicSchema);
  json.field("atomic", true);
  json.field("maxObjects", static_cast<long long>(kMaxObjects));
  json.field("tick", static_cast<long long>(capture.tick));
  json.field("generation", static_cast<long long>(capture.generation));
  json.field("stateEpoch", static_cast<long long>(capture.state_epoch));
  json.field("fixture", capture.fixture);
  json.field("captureSource",
            "one collect() pass: live handle -> mgr+0xa8 world -> world+0xe0 player0+0x10 -> om{+0x08,+0x10,+0x14}; "
            "ordinary and rich are two projections of the SAME entity records");
  if (capture.tick_unverified) {
    json.field("tickUnverified", true);
    json.field("tickSource", "manager+0x60 (runtime: strictly increasing ~18/s; tick semantics 未证实)");
  }
  json.begin_array("unverifiedFields");
  // Guarded, measured fields are not unverified candidates.
  json.end_array();
  json.begin_array("declaredButUnmeasured");
  for (std::uint32_t index = 0; index < kCapabilityCount; ++index) {
    if (std::strcmp(kCapabilities[index].status, kUnavailable) == 0) json.element(kCapabilities[index].name);
  }
  json.end_array();
  json.field("dataGlobalIdPolicy", "verified entity48/LogicData40 and data-type cross-check from one collect");
  json.field("targetCoordinatesPolicy", "measured independent entity84/88; not a current-position mirror");
  json.field("componentsPolicy", "inventory sampled in one collect; only the known vtable+0x20 type getter is invoked, after PF_R/PF_X; no unknown native getter invoked");
  json.field("eventProjectionDiagnosticOnly",inputs.include_unattested_events);
  json.field("combatEventsPolicy",inputs.include_unattested_events ?
    "same-collect native event projection: physically bound, binary/platform attestation absent, incomplete; original validator must refuse" :
    "legacy unavailable public event producer; independent private native hooks may be bound");
  if(inputs.include_unattested_events)json.field("selfCheckScope","observer projection only; not event contract/attestation/AI acceptance");
  write_runtime_telemetry_audit(json);
  json.field("declarationPolicy",
            "known fields and conditional absence paths have native evidence; unsupported optional paths are explicitly declared; each record "
            "says so in source/validation/confidence and carries failClosed=true (see declaredButUnmeasured)");
  json.field("slotsRejected", static_cast<long long>(capture.slots_rejected));
  json.field("slotsAccepted", static_cast<long long>(capture.count));
  write_self_check_json(json);
  if (!write_ordinary(json, capture)) {
    return refuse_atomic_observation("failed to encode atomic ordinary observation");
  }
  if (!same_capture_identity()) return refuse_atomic_observation(kIdentityChanged);
  {
    const char *rich_error = nullptr;
    const char *rich_stage = nullptr;
    std::uint32_t rich_slot = 0;
    if (!write_rich(json, capture, &rich_error, &rich_slot, &rich_stage)) {
      // Android build_atomic_observation_json_locked:5713-5733 propagates the
      // rich failure body (named error+slot or staged encode failure).
      if (rich_error != nullptr) {
        std::snprintf(out, capacity, "{\"ok\":false,\"schema\":\"%s\",\"error\":\"%s\",\"slot\":%u}",
                      kRichSchema, rich_error, rich_slot);
      } else {
        std::snprintf(out, capacity,
                      "{\"ok\":false,\"schema\":\"%s\",\"error\":\"rich observation section failed to "
                      "encode\",\"stage\":\"%s\",\"bytesUsed\":%llu,\"capacity\":%llu}",
                      kRichSchema, rich_stage != nullptr ? rich_stage : "footer",
                      static_cast<unsigned long long>(used), static_cast<unsigned long long>(capacity));
      }
      local.ok = false;
      local.error = rich_error != nullptr ? rich_error : "rich observation section failed to encode";
      if (report != nullptr) *report = local;
      return false;
    }
  }
  {
    const LiveHandle *handle = last_live_handle();
    if (handle != nullptr) write_live_handle_json(json, *handle);
  }
  json.end_object();
  if (!json.good()) {
    std::snprintf(out, capacity, "{\"ok\":false,\"error\":\"response-buffer-overflow\"}");
    local.ok = false;
    local.error = "response-buffer-overflow";
    if (report != nullptr) *report = local;
    return false;
  }
  if (!same_capture_identity()) return refuse_atomic_observation(kIdentityChanged);
  if(inputs.include_unattested_events){
    std::int32_t event_boundary_final_tick=-1;std::uint64_t event_boundary_final_sequence=0;
    if(!eta_atomic_boundary(inputs.manager,inputs.generation,inputs.state_epoch,&event_boundary_final_tick,&event_boundary_final_sequence)||event_boundary_final_tick!=ordinary.tick||event_boundary_final_sequence!=event_boundary_sequence){
      std::snprintf(out,capacity,"{\"ok\":false,\"error\":\"needs_gap\",\"gap\":\"atomic-event-boundary-changed-at-encode\"}");local.ok=false;local.error="needs_gap";g_last_ok=false;if(report)*report=local;return false;
    }
  }
  local.ok = true;
  local.error = "";
  if (report != nullptr) *report = local;
  CRPROBE_LOGI("observe-atomic: %u objects, %u/%u self-checks passed (fixture=%d)", capture.count, passed,
               g_check_count, capture.fixture ? 1 : 0);
  return true;
}

bool observe_atomic_criteria_json(char *out, std::size_t capacity) {
  if (out == nullptr || capacity < 64) return false;
  std::size_t used = 0;
  JsonWriter json(out, capacity, used);
  std::uint32_t passed = 0;
  for (std::uint32_t index = 0; index < g_check_count; ++index) {
    if (g_checks[index].pass) ++passed;
  }
  json.begin_object();
  json.field("ok", g_last_ok);
  json.field("passed", static_cast<long long>(passed));
  json.field("total", static_cast<long long>(g_check_count));
  json.field("failedCheck", g_last_failure[0] != '\0' ? g_last_failure : nullptr);
  json.field("testOnlyBreak", g_last_break[0] != '\0' ? g_last_break : nullptr);
  json.begin_array("checks");
  for (std::uint32_t index = 0; index < g_check_count; ++index) {
    json.element_object();
    json.field("name", g_checks[index].name);
    json.field("pass", g_checks[index].pass);
    json.field("detail", g_checks[index].detail);
    json.end_object();
  }
  json.end_array();
  json.end_object();
  return json.good();
}

// ---------------------------------------------------------------------------
// Resident host accessors (C11 / block R-A)
// ---------------------------------------------------------------------------

std::size_t resident_copy_tower_troop_runtimes(std::uint64_t generation, std::uint64_t state_epoch,
                                               std::int32_t tick, ResidentTowerTroopRuntimeState *out,
                                               std::size_t capacity) {
  if (out == nullptr || capacity == 0) return 0;
  StoredTowerTroopRuntimeState states[kTowerTroopRuntimeCapacity];
  const std::size_t count = copy_tower_troop_runtime_snapshot(generation, state_epoch, tick, states, capacity);
  for (std::size_t index = 0; index < count; ++index) {
    const StoredTowerTroopRuntimeState &source = states[index];
    ResidentTowerTroopRuntimeState &target = out[index];
    target.kind = source.kind;
    target.source_native_object_id = source.source_native_object_id;
    target.charge_count = source.charge_count;
    target.max_charge_count = source.max_charge_count;
    target.recharge_elapsed_ms = source.recharge_elapsed_ms;
    target.recharge_duration_ms = source.recharge_duration_ms;
    target.start_delay_remaining_ms = source.start_delay_remaining_ms;
    target.start_delay_duration_ms = source.start_delay_duration_ms;
    target.cooking_contribution = source.cooking_contribution;
    target.contribution_needed = source.contribution_needed;
    target.throw_delay_remaining_ms = source.throw_delay_remaining_ms;
    target.target_native_object_id = source.target_native_object_id;
  }
  return count;
}

void resident_restore_tower_troop_runtimes(std::uint64_t generation, std::uint64_t state_epoch,
                                           std::int32_t tick, const ResidentTowerTroopRuntimeState *states,
                                           std::size_t count) {
  if (states == nullptr || count == 0) return;
  if (count > kTowerTroopRuntimeCapacity) count = kTowerTroopRuntimeCapacity;
  StoredTowerTroopRuntimeState restored[kTowerTroopRuntimeCapacity];
  for (std::size_t index = 0; index < count; ++index) {
    const ResidentTowerTroopRuntimeState &source = states[index];
    StoredTowerTroopRuntimeState &target = restored[index];
    target.kind = source.kind;
    target.source_native_object_id = source.source_native_object_id;
    target.charge_count = source.charge_count;
    target.max_charge_count = source.max_charge_count;
    target.recharge_elapsed_ms = source.recharge_elapsed_ms;
    target.recharge_duration_ms = source.recharge_duration_ms;
    target.start_delay_remaining_ms = source.start_delay_remaining_ms;
    target.start_delay_duration_ms = source.start_delay_duration_ms;
    target.cooking_contribution = source.cooking_contribution;
    target.contribution_needed = source.contribution_needed;
    target.throw_delay_remaining_ms = source.throw_delay_remaining_ms;
    target.target_native_object_id = source.target_native_object_id;
  }
  restore_tower_troop_runtime_snapshot(generation, state_epoch, tick, restored, count);
}

bool resident_capture_begin(void *manager, ResidentCaptureSource *source) {
  if (manager == nullptr || source == nullptr) return false;
  MatchState state = {};
  if (!engine_match_state(&state) || !state.valid ||
      state.manager != reinterpret_cast<std::uint64_t>(manager)) {
    CRPROBE_LOGI("resident capture: manager is not the published match");
    return false;
  }
  ResidentCaptureContext &capture = g_resident_capture;
  capture = ResidentCaptureContext{};
  capture.manager = state.manager;
  // Same identity as Android build_resident_training_capture
  // (resident_multimatch.inc:816-820), which writes the bound slot's
  // g_control_generation/g_state_epoch.  The chain is static: resident_bind_slot
  // copies the slot generation/state_epoch into the probe context and calls
  // host.bind_context; bind_context writes those two values into the published
  // MatchState (probe_resident_host.inc:366-372).  begin_capture then requires
  // state.manager == manager, so this MatchState identity is the bound slot
  // identity for the same manager.  Header, combat tail and every combat event
  // read this one capture identity; eta_atomic_boundary re-checks the ring
  // stores against it before any record is copied.
  capture.generation = state.generation;
  capture.state_epoch = state.state_epoch;
  std::uint64_t tick_offset = 0;
  const char *reason = "";
  if (!offset_lookup("kManagerTickFieldOffset", &tick_offset, &reason) || tick_offset == 0) {
    CRPROBE_LOGI("resident capture: manager tick anchor missing (%s)", reason != nullptr ? reason : "");
    return false;
  }
  ObserveInputs inputs = {};
  inputs.manager = state.manager;
  inputs.world = state.world;
  inputs.tick_counter = state.manager + tick_offset;
  inputs.tick_counter_u32 = true;
  inputs.live = true;
  inputs.generation = state.generation;
  inputs.state_epoch = state.state_epoch;
  inputs.steps = state.completed_steps;
  if (!observe_collect_ordinary(inputs, &capture.ordinary) || !capture.ordinary.ok) {
    CRPROBE_LOGI("resident capture: observe collect failed gap=%s", capture.ordinary.gap);
    return false;
  }
  if (capture.ordinary.tick < 0 || capture.ordinary.tick > INT32_MAX) return false;
  capture.tick = static_cast<std::int32_t>(capture.ordinary.tick);
  const EntityRecord *entity_records = last_entities(&capture.entity_record_count);
  const EntitySummary *entity_summary = last_entity_summary();
  if (entity_records == nullptr || entity_summary == nullptr || !entity_summary->om_triple_ok) {
    CRPROBE_LOGI("resident capture: object manager triple missing");
    return false;
  }
  // Android resident_multimatch.inc:809-815: the CRTF header writes the raw
  // object-manager count capped at kMaxObservedObjects and marks truncated when
  // the vector is larger; the object table keeps the original slot index.
  capture.object_count = static_cast<std::int32_t>(entity_summary->om_count);
  capture.object_capacity = static_cast<std::int32_t>(entity_summary->om_capacity);
  capture.object_manager = entity_summary->om_address;
  capture.object_vector = entity_summary->object_vector;
  capture.entity_records = entity_records;
  capture.world = state.world;
  capture.object_limit = capture.object_count < 256 ? capture.object_count : 256;
  if (capture.object_limit < 0) return false;
  for (std::int32_t index = 0; index < capture.object_limit; ++index) {
    const EntityRecord &record = entity_records[index];
    capture.object_pointers[index] = record.present ? reinterpret_cast<void *>(record.address) : nullptr;
  }
  // Android build_resident_training_capture:776-799 rejects the frame when
  // read_battle_result cannot prove both player roots, the two terminal words
  // and the crown graph.  The header crowns are that result's crowns, not the
  // raw observation counter.
  BattleResultRead battle = {};
  if (!read_battle_result(state.world, &battle)) {
    CRPROBE_LOGI("resident capture: battle result unavailable");
    return false;
  }
  capture.battle_finalized = battle.finalized;
  capture.world_result_raw = battle.world_result_raw;
  capture.crowns_raw[0] = battle.crowns_raw[0];
  capture.crowns_raw[1] = battle.crowns_raw[1];
  std::uint64_t queue_offset = 0;
  std::uint64_t queue = 0;
  std::uint64_t queue_count = 0;
  if (offset_lookup("kManagerCommandQueueFieldOffset", &queue_offset, nullptr) &&
      read_u64(state.manager + queue_offset, &queue) && queue != 0 &&
      read_field(queue, "kLogicCommandQueueCountField", 4, &queue_count, nullptr)) {
    capture.queued_commands = static_cast<std::int32_t>(queue_count);
  }
  capture.active = true;
  source->context = &capture;
  source->header = &resident_capture_header;
  source->player = &resident_capture_player;
  source->object = &resident_capture_object;
  source->object_pointer = &resident_capture_object_pointer;
  source->combat_event = &resident_capture_combat_event;
  source->combat_tail = &resident_capture_combat_tail;
  source->phase_tail = &resident_capture_phase_tail;
  source->tower_tail = &resident_capture_tower_tail;
  CRPROBE_LOGI("resident capture: %d objects, tick=%d generation=%llu epoch=%llu", capture.object_limit,
               capture.tick, static_cast<unsigned long long>(capture.generation),
               static_cast<unsigned long long>(capture.state_epoch));
  return true;
}

}  // namespace crprobe
