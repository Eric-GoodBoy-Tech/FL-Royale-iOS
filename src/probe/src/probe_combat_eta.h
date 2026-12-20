#pragma once
#include <cstddef>
#include <cstdint>
namespace crprobe {
// Explicit partial-event diagnostics, never the authoritative combatEvents gate.
struct MatchState;
// C19-B: raw provider readiness, owned by this module. Unlike eta_atomic_*
// this has no manager/generation/epoch precondition, so the remaining epoch
// boundary can read it before/after a committed owned load.
struct EtaProviderState {
  bool attested = false;
  bool installed = false;
};
bool eta_provider_state(EtaProviderState *out);

// prove it at startup. The Android shared gate reads the startup
// attested+installed hook-set flags; the iOS combat set is a build-time
// carrier whose branch/cave/replay words are the physical installation and
// whose displaced stock words are the attestation. This is deliberately NOT
// eta_provider_state(), which is false until eta_commit_owned_load (the
// current generation's owned load), i.e. a different event.
bool eta_carrier_provider_state(EtaProviderState *out);
// A1/A2 (combat-ring-unblock-plan): measured facts for the owned-ring envelope.
// Every field is COMPUTED from live state (physical slot read-back, epoch commit,
// image byte-evidence, ring counters); none is asserted as a constant.
struct AtomicCombatFacts {
  bool available = false;
  bool installed = false;
  bool attested = false;
  bool complete = false;
  // identity_matches mirrors the original envelope (combat_event_telemetry.inc:1589-1592):
  // installed && epoch_active && game_manager==manager && generation==gen && epoch==state_epoch.
  bool identity_matches = false;
  bool events_empty = true;
  unsigned long long rejected_capture_count = 0;
  
  // (resident_multimatch.inc:1211-1233) so header/tail/event share one
  // capture identity.
  std::uint64_t next_sequence = 0;
  std::uint64_t epoch_first_sequence = 0;
  std::uint64_t overflow_count = 0;
};
bool eta_atomic_boundary(std::uint64_t,std::uint32_t,std::uint32_t,std::int32_t*,std::uint64_t*);
bool eta_atomic_combat_facts(std::uint64_t,std::uint32_t,std::uint32_t,std::int32_t,std::uint64_t,AtomicCombatFacts*);


// record.  The Android CRTF writer copies CombatRingSlot.record by value and
// re-reads published_sequence before and after the copy
// (resident_multimatch.inc:1247-1288); this mirror exposes every record field
// without handing out a ring pointer or the internal layout.
struct AtomicCombatFact {
  bool validated = false;
  bool present = false;
  bool visibility_validated = false;
  std::uint32_t native_object_id = 0;
  std::int32_t owner = 0;
  std::int32_t object_index = 0;
  std::int32_t secondary_index = 0;
  std::int32_t card_id = 0;
  std::int32_t object_kind = -1;
  std::int32_t position_x = 0;
  std::int32_t position_y = 0;
  std::int32_t invisible_count = 0;
};
struct AtomicCombatDeployment {
  bool validated = false;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::uint64_t deployment_sequence = 0;
  std::int32_t owner = -1;
  std::uint32_t played_card_global_id = 0;
  std::uint32_t effective_card_global_id = 0;
  std::uint32_t card_parameter = 0;
  std::int32_t deck_slot = -1;
  std::int32_t cost = -1;
  std::int32_t form_code = -1;
  std::int32_t consumed_tick = -1;
};
struct AtomicCombatSpawnProvenance {
  std::uint8_t kind = 0;
  std::uintptr_t hook_offset = 0;
  std::int32_t source_data_global_id = 0;
};
struct AtomicCombatRecord {
  std::uint64_t sequence = 0;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::uint64_t cause_sequence = 0;
  std::int32_t tick = -1;
  std::uintptr_t hook_offset = 0;
  std::uintptr_t caller_offset = 0;
  std::uint8_t kind = 0;
  std::uint8_t pool = 0;
  std::uint8_t terminal_reason = 0;
  bool lethal = false;
  AtomicCombatDeployment deployment{};
  AtomicCombatSpawnProvenance spawn_provenance{};
  AtomicCombatFact target{};
  AtomicCombatFact immediate_source{};
  AtomicCombatFact source{};
  AtomicCombatFact projectile{};
  AtomicCombatFact related{};
  AtomicCombatFact route_source_before{};
  AtomicCombatFact route_target_before{};
  AtomicCombatFact route_source_after{};
  AtomicCombatFact route_target_after{};
  std::int32_t requested_amount = -1;
  std::int32_t actual_amount = -1;
  std::int32_t pre_hp = -1;
  std::int32_t post_hp = -1;
  std::int32_t pre_builtin_shield = -1;
  std::int32_t post_builtin_shield = -1;
  std::int32_t pre_buff_shield = -1;
  std::int32_t post_buff_shield = -1;
  std::int32_t destination_before_x = -1;
  std::int32_t destination_before_y = -1;
  std::int32_t destination_after_x = -1;
  std::int32_t destination_after_y = -1;
};
// Copy one published record out of the owned ring.  The boundary must match
// the capture's manager/generation/state_epoch/tick and before_sequence must
// equal the ring's next sequence read for this capture.  The slot's
// published_sequence is read before and after the value copy; any change, or
// any record/deployment field outside the original writer's gate, fails
// closed instead of returning a torn record.
bool eta_atomic_combat_record(std::uint64_t,std::uint32_t,std::uint32_t,std::int32_t,std::uint64_t,std::uint64_t,AtomicCombatRecord*);
char* eta_atomic_event_json(std::uint64_t,std::uint32_t,std::uint32_t,std::int32_t,std::uint64_t,std::size_t);
char* combat_events_ring_json(std::uint64_t,std::uint32_t,std::uint32_t,std::int32_t,std::size_t);
bool eta_prepare_owned_load(const MatchState&,char*,std::size_t);
bool eta_commit_owned_load(const MatchState&);
// FIX B (doc 95 §5): re-bind/attest the owned combat-ring epoch on the SINGLE OWNER
// (the visible scene manager) -- the port counterpart of the original arming the ring
// on the scene manager it decodes into (cold_player_scene.inc:133-151).
bool eta_rebind_owned_epoch(const MatchState&,char*,std::size_t);
// Android begin_runtime_telemetry_epoch:4692-4702 counterpart. Combat-owned
// half only: closes the combat gate, runs the registered sibling-ring begin
// (phase / special movement / action movement / character state / tower troop
// live in probe_observe_telemetry.inc), then prepares/commits the combat ring.
using RuntimeTelemetrySiblingBegin = void (*)(std::uint64_t, std::uint64_t);
void eta_set_runtime_telemetry_sibling_begin(RuntimeTelemetrySiblingBegin);
// Android load hook cr_replay_probe.cpp:8525-8528: closes combat and runs the
// five sibling begins with the predicted identity, before the combat half.
bool eta_bind_analysis_world(void *manager, std::uint32_t generation);
bool eta_begin_runtime_telemetry_epoch_pending(const MatchState&);
bool eta_begin_runtime_telemetry_epoch(const MatchState&,char*,std::size_t);
// cold_player_scene.inc:141 (`begin_runtime_telemetry_epoch(manager,
// g_cold_scene_generation, g_cold_scene_generation)` before `channel(packet)`).
// The scene manager exists before its first objects are deserialized, so the
// begin uses only manager/generation/state_epoch; the object manager stays
// null until the post-decode commit, exactly like begin_combat_event_epoch
// followed by bind_combat_event_object_manager.
struct SceneEpochAttempt {
  std::uint64_t manager = 0;
  std::uint64_t generation = 0;
  std::uint32_t state_epoch = 0;
  bool prepared = false;
};
SceneEpochAttempt eta_begin_scene_epoch(std::uint64_t manager, std::uint64_t generation,
                                        std::uint32_t state_epoch, char* response,
                                        std::size_t capacity);
// Post-decode half: commits the ring onto the same manager (bind object
// manager, attest, arm the native step) and overwrites owner generation/
// state_epoch with the pending scene identity when the manager matches.
bool eta_finish_scene_epoch(MatchState* owner, const SceneEpochAttempt& attempt);
void eta_abandon_scene_epoch(const SceneEpochAttempt& attempt);
// cold_player_scene.inc:143: immediately after channel(packet), re-derive and
// publish the decoded object manager on the already-bound scene epoch. The
// reference binds here unconditionally; the epoch commit stays at :151.
void eta_bind_scene_object_manager(const SceneEpochAttempt& attempt);
// Home teardown: end the active combat epoch (clears both manager stores) and
// release the armed step owner without resetting the session's terminal/frame
// state, which the original keeps until the next battle start.
void eta_end_runtime_telemetry_epoch();
void eta_before_owned_configure();
bool eta_combat_command(const char*,char*,std::size_t);


// carriers run on the engine thread inside the native call, so the observation
// pair (g_previous_*) is only a fallback.  This accessor exposes the SAME
// derived context current_combat_capture_context() already proves: enabled
// hooks, active epoch, two-attempt epoch read, non-zero generation/epoch and
// the manager tick.  It never creates an epoch and never publishes.
struct CombatTelemetryEpoch {
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int32_t tick = -1;
  void *object_manager = nullptr;
  void *game_manager = nullptr;
};
bool telemetry_combat_epoch_snapshot(CombatTelemetryEpoch *out);
// The game-thread injector calls this after the native queue grows.
void telemetry_note_queued_deploy(std::uint64_t manager, const char *command_json);
bool telemetry_combat_object_is_committed(const void *object, bool *vector_valid);

// 723-761) over an explicit context.object_manager.  It proves vector membership,
// native-id uniqueness and the visibility fact; it never creates an epoch and
// never publishes.  `out` is a flat mirror of CombatEntityFact for the carrier.
struct CombatEntityCapture {
  bool validated = false;
  bool present = false;
  bool visibility_validated = false;
  std::uint64_t native_object_id = 0;
  std::int32_t owner = 0, object_index = 0, secondary_index = 0, card_id = 0, object_kind = -1;
  std::int32_t x = 0, y = 0;
  std::int32_t invisible_count = 0;
};
bool telemetry_capture_combat_entity(const void *object, void *object_manager,
                                     CombatEntityCapture *out);
// Android visibility_subject_is_committed: the caller's exact object_manager,
// not the global manager address.
bool telemetry_combat_object_is_committed_in_manager(const void *object, void *object_manager,
                                                     bool *vector_valid);

// read-only predicate over the SAME native component/owner bytes the combat
// lane already validates. Used by the native target-set and special-execute
// carriers; it never creates an epoch and never publishes.
bool telemetry_combat_component_type_is(const void *component, const void *owner, std::int32_t expected);


//
// The combat lane owns the native producer entries (build-time carriers at
// kCombatSpawn/kCombatRemove and the ActionSpawnToLocation / AEO-tick /
// pending-object-add entries) and validates the exact dynamic scope.  The
// remaining lane owns the pointer-free lifetime tables and the remaining
// ring.  Android performs both halves in one observer body
// (remaining_runtime_telemetry.inc:757-822 and :825-993) reached through
// g_combat_remaining_*_observer (combat_event_telemetry.inc:250-253).  On iOS
// the two halves live in two translation units, so the validated provider
// frame crosses this interface instead of being re-derived or duplicated.
//
// The delivery keeps the Android positions: the spawn note runs immediately
// after the committed native spawn returns (before the combat record is
// built), the remove begin/end bracket runs around the original remove, and
// the provenance note runs inside the same spawn callback after the pending
// scope proved source/target identity and before the combat record publishes.
enum class CombatRemainingProvenanceKind : std::uint32_t {
  // Values mirror CombatSpawnProvenanceKind, the combat record's own kind.
  AreaTickNestedSpawn = 1,
  ActionSpawnToLocation = 2,
};

// The validated entity facts the provider already captured and proved. The
// remaining consumer publishes exactly these (Android's observer reads
// combat_record->target and the stored source fact; it never re-resolves a
// removed source from a later observation).
struct CombatRemainingFact {
  bool validated = false;
  bool present = false;
  bool visibility_validated = false;
  std::uint64_t native_object_id = 0;
  std::int32_t owner = 0, object_index = 0, secondary_index = 0, card_id = 0, object_kind = -1;
  std::int32_t x = 0, y = 0, invisible_count = 0;
};

struct CombatRemainingProvenance {
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int32_t tick = -1;
  void *object_manager = nullptr;
  std::uint64_t source_vtable_offset = 0;
  std::int32_t source_data_global_id = 0;
  std::int32_t configured_data_global_id = 0;
  // The committed child whose data id the remaining record carries
  // (Android :918/:986 reads it at this same point).
  const void *child_pointer = nullptr;
  // Android producer offset; this is the wire identity the remaining
  // consumer keys each AreaActionSpawn record on.
  std::uint64_t hook_offset = 0;
  CombatRemainingProvenanceKind kind = CombatRemainingProvenanceKind::ActionSpawnToLocation;
  CombatRemainingFact target;
  CombatRemainingFact source;
};

using CombatRemainingSpawnNote = void (*)(void *object_manager, void *object,
                                         std::int32_t commit_to_live);
using CombatRemainingRemoveBegin = bool (*)(void *object_manager, void *object);
using CombatRemainingRemoveEnd = void (*)(bool absent_after);
using CombatRemainingProvenanceNote = void (*)(const CombatRemainingProvenance &provenance);
using CombatRemainingProvenanceNote = void (*)(const CombatRemainingProvenance &provenance);
// Android remaining_reject(&context): every remaining-owned reject branch
// increases the remaining ring's rejectedCount (source-visible). The combat
// provider counts the same event in its own counters; because the remaining
// half of 493/494/509/511 lives here, it hands the reject identity back to

// has no remaining_reject in Android).
using CombatRemainingRejectNote = void (*)(std::uint64_t generation,
                                          std::uint64_t state_epoch, std::int32_t tick,
                                          std::int32_t source_line);

// Android remaining_runtime_telemetry.inc:2321-2326 (the shared observer
// binding). Registers the remaining owners of spawn/remove/provenance; null
// unbinds every argument. The combat hook sites call exactly the Android
// positions, so ordering and ownership stay with the combat provider.
void telemetry_bind_remaining_lifecycle_observers(CombatRemainingSpawnNote spawn,
                                                  CombatRemainingRemoveBegin remove_begin,
                                                  CombatRemainingRemoveEnd remove_end,
                                                  CombatRemainingProvenanceNote provenance);
void telemetry_bind_remaining_reject_observer(CombatRemainingRejectNote reject);
}

