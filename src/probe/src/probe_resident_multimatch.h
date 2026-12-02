#pragma once

// ============================================================================
// Resident multi-match execution for semantic headless training (iOS).
//
// Android authority:
//   native_runner/probe/resident_multimatch.inc:1-1636
//   (slot table 12-43, bind/step/observe 45-459, env verbs 461-613,
//    batch data plane 615-1614, env prefix parser 1616-1636)
//
// The Android include owns sixteen live GameStateManagers, switches probe
// bookkeeping between them without reconstructing a match, and carries a
// long-lived CRBQ/CRBS training data plane. The iOS probe owns one native
// match (probe_engine_bridge.cpp MatchGlobal g_match) and one configure/step
// chain, so this module keeps the *entire* resident bookkeeping, protocol and
// wire format itself and reaches the engine only through ResidentHostOps.
//
// Integration (owner of probe_engine_bridge.cpp/probe_server.cpp):
//   1. #include "probe_resident_multimatch.inc" once in probe_engine_bridge.cpp
//      at file scope (it includes this header itself).
//   2. Install the engine half exactly once: build a process-lifetime
//      ResidentHostOps (declared below) with the engine adapters and call
//      resident_install_host(&ops) before serving. Installation copies by
//      value and must outlive the process; resident_install_host(nullptr)
//      resets it to the all-null set, and resident_host() returns the
//      installed set. resident_construct_slot refuses with
//      "resident host is not installed" until resident_host_ready() (in the
//      .inc) sees these ops: create_manager, destroy_manager,
//      release_replay_root, bind_context, unbind_context, manager_tick,
//      step, build_observation, inject_command, parse_json_text,
//      lookup_json_member, inspect_pointer_array, release_json_object and
//      validate_empty_match_streams. semantic_headless_mode, begin_capture,
//      compress_payload and the remaining ops are optional at install time
//      but gate the features that use them: resident_start_mode returns
//      false without semantic_headless_mode, and CRTF capture/zlib need
//      begin_capture/compress_payload.
//   3. In probe_server.cpp's command loop, route resident verbs before
//      first_token dispatch and skip the caller's send_line():
//        int32_t slot = -1; const char *nested = nullptr;
//        if (resident_parse_env_prefix(command, &slot, &nested))
//          resident_handle_env_command(client_fd, slot, nested);
//        else if (!strcmp(first_token, "multi-status"))
//          resident_send_multi_status(client_fd);   /* Android 6432-6441 */
//        else if (!strcmp(first_token, "multi-stop")) /* Android 6442-6458 */
//          resident_stop_mode(client_fd);
//        else if (!strcmp(first_token, "batch-v1"))
//          resident_handle_batch_session(client_fd, false, false);
//        else if (!strcmp(first_token, "batch-zlib-v1"))
//          resident_handle_batch_session(client_fd, false, true);
//        else if (!strcmp(first_token, "batch-fast-v1"))
//          resident_handle_batch_session(client_fd, true, false);
//        else if (!strcmp(first_token, "batch-fast-zlib-v1"))
//          resident_handle_batch_session(client_fd, true, true);
//        else
//          resident_reject_unprefixed(client_fd, command);
//   multi-status must use resident_send_multi_status, which owns the
//   inactive-mode fallback; resident_send_status assumes resident mode.
//   The exact lines and ordering are recorded in

//
// Nothing here writes an engine address. Every native fact crosses the host
// boundary as a bounded, already-validated value.
// ============================================================================

#include <cstddef>
#include <cstdint>

// Android cr_replay_probe.cpp:329/621-641 and combat_event_telemetry.inc:17/25.
constexpr std::size_t kResidentMaxSlots = 16;
constexpr std::size_t kMaxReplayConfigBytes = 64 * 1024;
constexpr std::size_t kControlResponseBytes = 64 * 1024;
constexpr std::size_t kOrdinaryObservationResponseBytes = 256 * 1024;
constexpr std::size_t kFullObservationResponseBytes = 12 * 1024 * 1024;
constexpr std::int32_t kMaxObservedObjects = 256;
constexpr std::int32_t kMaxActiveEffects = 64;
constexpr std::int32_t kPlayerCount = 2;
constexpr std::uint32_t kLiveCommandAgeTicks = 20;
constexpr std::size_t kMaxTransitionActions = 8;
constexpr std::size_t kMaxStoredTowerTroopRuntimes = 6;
constexpr std::size_t kCombatEventRingCapacity = 1024;
constexpr std::int32_t kCombatMaxDeckSlots = 8;

// ============================================================================
// Native views crossing the host boundary
// ============================================================================

// Android resident_multimatch.inc:14-33 / cr_replay_probe.cpp:661-674.
// One preserved tower-troop runtime state, keyed by generation/state-epoch/tick
// exactly like the Android snapshot helpers.
struct ResidentTowerTroopRuntimeState {
  std::uint8_t kind = 0;
  std::uint32_t source_native_object_id = 0;
  std::int32_t charge_count = 0;
  std::int32_t max_charge_count = 0;
  std::int32_t recharge_elapsed_ms = 0;
  std::int32_t recharge_duration_ms = 0;
  std::int32_t start_delay_remaining_ms = 0;
  std::int32_t start_delay_duration_ms = 0;
  std::int32_t cooking_contribution = 0;
  std::int32_t contribution_needed = 0;
  std::int32_t throw_delay_remaining_ms = -1;
  std::uint32_t target_native_object_id = 0;
};

// Android NativeEntityReferenceView (probe_engine_bridge.cpp:2757 on iOS).
struct NativeEntityReferenceView {
  bool validated = false;
  bool has_value = false;
  std::int32_t slot = -1;
  std::int32_t owner = -1;
  std::int32_t object_index = -1;
  std::int32_t secondary_index = -1;
  std::uint32_t native_object_id = 0;
};

// Android read_native_entity_identity's output (owner/index/secondary/index id).
struct NativeEntityIdentityView {
  bool validated = false;
  std::uint32_t native_object_id = 0;
  std::int32_t owner = -1;
  std::int32_t object_index = -1;
  std::int32_t secondary_index = -1;
};

// iOS probe_engine_bridge.cpp ProbeDeployRequest (Android DeployRequest).
struct ResidentDeployRequest {
  std::uint32_t player_id_high = 0;
  std::uint64_t player_id = 0;
  std::uint32_t card_id = 0;
  std::uint32_t card_parameter = 0;
  std::int32_t position_x = 0;
  std::int32_t position_y = 0;
  std::int32_t root_card_id = 0;
  std::int32_t deck_slot = -1;
  std::int32_t cost = -1;
  std::int32_t form_code = -1;
};

// iOS probe_engine_bridge.cpp original_hero::AbilityRequest (Android AbilityRequest).
struct ResidentAbilityRequest {
  std::uint32_t player_id_high = 0;
  std::uint32_t player_id_low = 0;
  std::int32_t champion_game_id = -1;
  std::int32_t controller_slot = -1;
  std::int32_t action_data_global_id = 0;
  std::int32_t remaining_charges_raw = 0;
  std::int32_t button_state = 0;
};

// ============================================================================
// Training-capture snapshot (Android resident_multimatch.inc:767-1332)
//
// The encoder in the .inc owns every validation rule, flag bit and byte order.
// The host fills one record at a time from the iOS native readers; a slot the
// host cannot read reports valid=false and the capture fails closed, which is
// exactly the Android rule for an unreadable player/object/ring entry.
// ============================================================================

struct ResidentCaptureHandCard {
  std::int32_t deck_slot = -1;
  // Android wire handIndex is the original hand vector index (holes skipped,
  // index preserved); the dense copy keeps it here.
  std::int32_t source_index = -1;
  std::int32_t card_id = 0;
  std::int32_t command_card_id = 0;
  std::uint32_t card_parameter = UINT32_MAX;
  std::int32_t cost = -1;
  bool selection_valid = false;
};

struct ResidentCaptureDeckCard {
  std::int32_t deck_slot = -1;
  std::int32_t card_id = 0;
};

struct ResidentCaptureAbility {
  std::int32_t controller_slot = 0;
  std::int32_t action_data_global_id = 0;
  std::int32_t selected_character_global_id = 0;
  std::int32_t remaining_cooldown_ms = 0;
  std::int32_t configured_cooldown_ms = 0;
  std::int32_t remaining_charges_raw = 0;
  std::int32_t max_charges = 0;
  std::int32_t button_state = 0;
  std::int32_t action_data_name_size = 0;
  std::int32_t champion_count = 0;
  char action_data_name[128] = {};
  std::int32_t champion_slots[kMaxObservedObjects] = {};
};

struct ResidentCaptureEvolution {
  std::int32_t deck_slot = 0;
  std::int32_t card_id = 0;
  std::int32_t base_spell_global_id = 0;
  bool evolvable = false;
  std::int32_t evolution_form_global_id = 0;
  std::int32_t progress = 0;
  std::int32_t cycle_required = 0;
  std::int32_t cycle_remaining = 0;
  bool ready = false;
};

struct ResidentCapturePlayer {
  bool valid = false;
  std::int32_t owner = 0;
  std::int32_t elixir_raw = 0;
  std::int32_t crowns_raw = 0;
  std::uint32_t account_id_high = 0;
  std::uint32_t account_id_low = 0;
  bool owner_root_valid = false;
  NativeEntityReferenceView owner_root{};
  bool ability_runtime_valid = false;
  bool evolution_runtime_valid = false;
  std::int32_t raw_hand_count = 0;
  std::int32_t hand_count = 0;
  std::int32_t cycle_count = 0;
  std::int32_t deck_count = 0;
  std::int32_t ability_count = 0;
  std::int32_t evolution_count = 0;
  ResidentCaptureHandCard hand[4] = {};
  ResidentCaptureDeckCard cycle[8] = {};
  ResidentCaptureDeckCard deck[8] = {};
  ResidentCaptureAbility abilities[2] = {};
  ResidentCaptureEvolution evolution[8] = {};
};

// Android NativePhaseSnapshot fields actually written by the capture
// (resident_multimatch.inc:1113-1151).
struct ResidentCapturePhase {
  bool attack_validated = false;
  bool movement_validated = false;
  bool buffs_validated = false;
  std::int32_t attack_sequence_stage = 0;
  std::int32_t attack_timeline_ms = 0;
  std::int32_t load_remaining_ms = 0;
  std::int32_t deploy_remaining_ms = 0;
  std::int32_t deploy_previous_ms = 0;
  std::int32_t configured_deploy_time_ms = 0;
  std::int32_t hit_speed_ms = 0;
  std::int32_t attack_dash_time_ms = 0;
  std::int32_t base_movement_speed = 0;
  std::int32_t charge_speed_multiplier = 0;
  std::int32_t classic_charge_progress = 0;
  std::int32_t speed_positive_percent = 0;
  std::int32_t speed_negative_magnitude = 0;
  std::int32_t hit_speed_positive_percent = 0;
  std::int32_t hit_speed_negative_magnitude = 0;
  std::int32_t attack_step_input = 0;
  std::int32_t attack_step_output = 0;
  std::int32_t attack_step_tick = 0;
  std::int32_t movement_step_input = 0;
  std::int32_t movement_step_output = 0;
  std::int32_t movement_step_tick = 0;
  std::int32_t deploy_step_input = 0;
  std::int32_t deploy_step_output = 0;
  std::int32_t deploy_step_tick = 0;
  std::int32_t effective_movement_speed = 0;
  std::int32_t effective_movement_speed_tick = 0;
  std::int32_t movement_delta = 0;
  std::int32_t movement_delta_tick = 0;
};

struct ResidentCaptureTowerTroop {
  std::uint8_t kind = 0;
  std::int32_t tick = 0;
  std::int32_t charge_count = 0;
  std::int32_t max_charge_count = 0;
  std::int32_t recharge_elapsed_ms = 0;
  std::int32_t recharge_duration_ms = 0;
  std::int32_t start_delay_remaining_ms = 0;
  std::int32_t start_delay_duration_ms = 0;
  std::int32_t cooking_contribution = 0;
  std::int32_t contribution_needed = 0;
  std::int32_t throw_delay_remaining_ms = 0;
  std::uint32_t target_native_object_id = 0;
};

struct ResidentCaptureEffect {
  std::uint32_t buff_global_id = 0;
  std::int32_t remaining_ms = 0;
  std::uint32_t source_native_object_id = 0;
  bool source_entity_resolved = false;
  bool source_entity_validated = false;
  std::int32_t name_size = 0;
  char name[128] = {};
};

struct ResidentCaptureObject {
  bool present = false;
  std::int32_t slot = 0;
  bool identity_valid = false;
  bool unique_identity = false;
  std::uint32_t native_object_id = 0;
  std::int32_t owner = -1;
  std::int32_t object_index = -1;
  std::int32_t secondary_index = -1;
  std::int32_t field_ac = 0;
  std::int32_t field_7c = 0;
  std::int32_t field_80 = 0;
  std::int32_t field_84 = 0;
  std::int32_t field_88 = 0;
  bool target_validated = false;
  bool has_target = false;
  std::int32_t target_slot = -1;
  bool projectile_valid = false;
  bool projectile_invalid = false;
  std::uint32_t projectile_data_global_id = 0;
  bool projectile_source_validated = false;
  bool projectile_target_validated = false;
  bool projectile_homing_validated = false;
  bool projectile_source_has_value = false;
  bool projectile_target_has_value = false;
  bool projectile_homing_has_value = false;
  std::int32_t projectile_source_slot = -1;
  std::int32_t projectile_target_slot = -1;
  std::int32_t projectile_homing_slot = -1;
  std::int32_t projectile_destination_x = 0;
  std::int32_t projectile_destination_y = 0;
  bool projectile_terminal = false;
  bool has_hitpoints = false;
  bool has_shield = false;
  bool has_attack_stage = false;
  bool has_phase = false;
  std::int32_t hitpoints = 0;
  std::int32_t maximum_hitpoints = 0;
  std::int32_t shield = 0;
  std::int32_t maximum_shield = 0;
  std::int32_t attack_stage = 0;
  bool effects_active_valid = false;
  bool effects_header_valid = false;
  std::int32_t invisible_count = 0;
  std::int32_t effect_count = 0;
  std::uint32_t data_global_id = 0;
  bool tower_present = false;
  ResidentCaptureTowerTroop tower{};
  ResidentCapturePhase phase{};
  ResidentCaptureEffect effects[kMaxActiveEffects] = {};
};

// Android CombatEntityFact (combat_event_telemetry.inc).
struct ResidentCaptureCombatFact {
  bool present = false;
  bool validated = false;
  bool visibility_validated = false;
  std::uint32_t native_object_id = 0;
  std::int32_t owner = 0;
  std::int32_t object_index = 0;
  std::int32_t secondary_index = 0;
  std::int32_t card_id = 0;
  std::int32_t object_kind = 0;
  std::int32_t position_x = 0;
  std::int32_t position_y = 0;
  std::int32_t invisible_count = 0;
};

struct ResidentCaptureDeployment {
  bool validated = false;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::uint64_t deployment_sequence = 0;
  std::int32_t owner = 0;
  std::uint32_t played_card_global_id = 0;
  std::uint32_t effective_card_global_id = 0;
  std::uint32_t card_parameter = 0;
  std::int32_t deck_slot = 0;
  std::int32_t cost = 0;
  std::int32_t form_code = 0;
};

struct ResidentCaptureCombatEvent {
  bool valid = false;
  std::uint64_t sequence = 0;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int32_t tick = 0;
  std::uint8_t kind = 0;
  std::uint8_t pool = 0;
  std::uint8_t terminal_reason = 0;
  bool lethal = false;
  bool caller_present = false;
  bool cause_present = false;
  std::uint64_t hook_offset = 0;
  std::uint64_t caller_offset = 0;
  std::uint64_t cause_sequence = 0;
  std::int32_t requested_amount = 0;
  std::int32_t actual_amount = 0;
  std::int32_t pre_hp = 0;
  std::int32_t post_hp = 0;
  std::int32_t pre_builtin_shield = 0;
  std::int32_t post_builtin_shield = 0;
  std::int32_t pre_buff_shield = 0;
  std::int32_t post_buff_shield = 0;
  ResidentCaptureDeployment deployment{};
  ResidentCaptureCombatFact target{};
  ResidentCaptureCombatFact immediate_source{};
  ResidentCaptureCombatFact source{};
  ResidentCaptureCombatFact projectile{};
};

struct ResidentCaptureHeader {
  bool valid = false;
  std::int32_t tick = -1;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::uint64_t completed_steps = 0;
  std::int32_t world_result_raw = 0;
  std::int32_t crowns_raw[kPlayerCount] = {};
  std::int32_t queued_commands = -1;
  std::int32_t object_count = 0;
  std::int32_t object_capacity = 0;
  std::int32_t object_limit = 0;
  bool truncated = false;
  bool ended = false;
  bool battle_finalized = false;
};

struct ResidentCaptureCombatTail {
  bool identity = false;
  bool attested = false;
  bool installed = false;
  std::uint64_t next = 0;
  std::uint64_t epoch_first = 0;
  std::uint64_t overflow = 0;
  std::uint64_t rejected = 0;
};

struct ResidentCapturePhaseTail {
  bool identity = false;
  bool attested = false;
  bool installed = false;
  std::uint64_t next = 0;
  std::uint64_t rejected = 0;
};

struct ResidentCaptureTowerTail {
  bool identity = false;
  bool attested = false;
  bool installed = false;
  std::uint64_t rejected = 0;
};

// Pull-based capture source. The module asks for one header, then one player
// per owner, one object per slot and one ring event per sequence, encoding each
// record before the next call so the host never has to materialise the whole
// 256-object / 1024-event graph.
struct ResidentCaptureSource {
  void *context = nullptr;
  bool (*header)(void *context, ResidentCaptureHeader *out) = nullptr;
  bool (*player)(void *context, std::int32_t owner, ResidentCapturePlayer *out) = nullptr;
  bool (*object)(void *context, std::int32_t slot, ResidentCaptureObject *out) = nullptr;
  // Native object pointer for the same slot (null for an empty slot). Used by
  // resident_training_native_id_slot for effect-source resolution.
  bool (*object_pointer)(void *context, std::int32_t slot, const void **out) = nullptr;
  bool (*combat_event)(void *context, std::uint64_t sequence, ResidentCaptureCombatEvent *out) = nullptr;
  bool (*combat_tail)(void *context, ResidentCaptureCombatTail *out) = nullptr;
  bool (*phase_tail)(void *context, ResidentCapturePhaseTail *out) = nullptr;
  bool (*tower_tail)(void *context, ResidentCaptureTowerTail *out) = nullptr;
};

// ============================================================================
// Host boundary
//
// Every op is called on the control-server thread (the resident lane), never
// concurrently; the module serialises its own slot table. Ops must fail closed
// when the engine image is not attached: nothing here is allowed to guess.
// ============================================================================

struct ResidentCreateRequest {
  std::int32_t slot_id = -1;                 // validated against 0..15 by the host
  const char *replay_json = nullptr;
  
  // create chain re-parses replay_json for loadReplay (Android loads this root
  // directly); one extra parse per configure is documented in report.md §8.
  void *replay_root = nullptr;
  // New matches allocate their identity from the process-wide frontier, never
  // from whichever slot was bound before (resident_multimatch.inc:297-310).
  
  std::uint64_t generation_seed = 0;
  std::uint64_t state_epoch_seed = 0;
  // The location resident_parse_replay extracted; the host checks that the
  // bridge's own parse produced the same id.
  std::int32_t location_id = 0;
};

struct ResidentCreateResult {
  bool ok = false;
  void *manager = nullptr;
  void *replay_root = nullptr;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int32_t tick = -1;
  std::int32_t last_loaded_queue_count = -1;
  bool loaded_fresh = false;
  char error[256] = {};
};

struct ResidentHostOps {
  // Runner is in semantic headless mode (Android RunnerMode::Headless).
  bool (*semantic_headless_mode)() = nullptr;
  // Request the native worker to exit and wait until it has (Android
  // g_reset_request_sequence + condvar wait, resident_multimatch.inc:186-192).
  void (*stop_native_worker)() = nullptr;
  // Current process-wide generation/state-epoch, used to advance the frontier.
  bool (*current_identity)(std::uint64_t *generation, std::uint64_t *state_epoch) = nullptr;
  void (*log)(const char *message) = nullptr;

  // Build a fresh manager through the engine's own configure chain. The host
  // must allocate one manager per call (loadReplay has one shot per manager),
  // seed the engine identity from generation_seed/state_epoch_seed, and report
  // loaded_fresh only when the manager became the loaded manager with an empty
  // command queue (Android resident_multimatch.inc:311).
  bool (*create_manager)(const ResidentCreateRequest &request, ResidentCreateResult *result) = nullptr;
  void (*destroy_manager)(void *manager) = nullptr;
  void (*release_replay_root)(void *replay_root) = nullptr;

  // Point the engine-side probe context at this manager. reset_telemetry=true
  // is Android resident_bind_slot(reset_telemetry): begin the combat/phase
  // epochs, bind the object manager, restore the tower-troop snapshot.
  // config_revision is the slot's own config_processed_sequence
  // (Android resident_bind_slot :113 restores g_config_processed_sequence); the
  // iOS snapshot identity reads the bridge global, so the switch must carry it.
  void (*bind_context)(void *manager, std::uint64_t generation, std::uint64_t state_epoch, std::int32_t tick,
                       std::uint64_t config_revision, bool reset_telemetry,
                       const ResidentTowerTroopRuntimeState *states, std::size_t state_count) = nullptr;
  // Android resident_clear_probe_context's engine-owned half (step budget,
  // pending command/snapshot state, stored snapshots).
  void (*unbind_context)() = nullptr;
  // Android resident_multimatch.inc:62/79/120 keep g_last_loaded_queue_count
  // in step with the bound slot. The module owns the per-slot value; this op
  // publishes it to the host's process-status owner (iOS bridge
  // probe_publish_loaded_queue_count) so `status` reads the same snapshot.
  void (*publish_loaded_queue_count)(std::int32_t count) = nullptr;
  // Android resident bind/step/clear publish the bound slot's terminal state to
  // the same process terminal `status` reads (:121/:370). The host owns the
  // published terminal record; the module owns the per-slot value.
  void (*publish_control_ended)(bool ended) = nullptr;
  void (*end_epochs)(void *manager) = nullptr;
  void (*clear_scheduled)(void *manager) = nullptr;
  void (*release_snapshots)() = nullptr;
  std::size_t (*copy_tower_troop_runtimes)(std::uint64_t generation, std::uint64_t state_epoch,
                                           std::int32_t tick, ResidentTowerTroopRuntimeState *out,
                                           std::size_t capacity) = nullptr;

  // Step primitives (Android g_game_state_tick / process_scheduled_replay_actions
  // / g_original_game_state_step / read_battle_result(world).finalized).
  std::int32_t (*manager_tick)(void *manager) = nullptr;
  void (*process_scheduled)(void *manager) = nullptr;
  void (*step)(void *manager) = nullptr;
  bool (*battle_finalized)(void *manager) = nullptr;

  // kind is "observe", "observe-rich" or "observe-atomic".
  bool (*build_observation)(void *manager, std::uint64_t generation, const char *kind, char *out,
                            std::size_t capacity) = nullptr;

  bool (*inject_command)(void *manager, const char *command) = nullptr;
  bool (*resolve_deploy)(void *manager, std::int32_t owner, std::int32_t hand_index,
                         std::int32_t position_x, std::int32_t position_y,
                         ResidentDeployRequest *request) = nullptr;
  bool (*format_deploy)(const ResidentDeployRequest &request, std::int32_t command_tick, char *out,
                        std::size_t capacity) = nullptr;
  bool (*resolve_ability)(void *manager, std::int32_t owner, std::int32_t object_index,
                          std::int32_t secondary_index, ResidentAbilityRequest *request) = nullptr;
  bool (*format_ability)(const ResidentAbilityRequest &request, std::int32_t command_tick, char *out,
                         std::size_t capacity) = nullptr;
  bool (*is_replay_schedule_command)(const char *command) = nullptr;
  // Handles replay-schedule-card/ability/status/clear and writes the Android
  // JSON response (engine_schedule_json on iOS).
  bool (*replay_schedule)(const char *command, char *out, std::size_t capacity) = nullptr;

  // Fills a pull-based CRTF snapshot over the exact native readers.
  bool (*begin_capture)(void *manager, ResidentCaptureSource *source) = nullptr;
  // zlib compress2(..., Z_BEST_SPEED). Returns true and sets compressed_size
  // when the compressed payload is smaller than the input.
  bool (*compress_payload)(const char *input, std::size_t input_size, char *out,
                           std::size_t capacity, std::size_t *compressed_size) = nullptr;

  // Object readers used by the training capture reference validation.
  bool (*read_native_entity_identity)(const void *object, NativeEntityIdentityView *out) = nullptr;

  // Engine JSON primitives used by resident_parse_replay
  // (cr_replay_probe.cpp:1463-1481, 1604-1648; resident_multimatch.inc:208-243).
  void *(*parse_json_text)(const char *text) = nullptr;
  void *(*lookup_json_member)(void *root, const char *key) = nullptr;
  bool (*inspect_pointer_array)(void *array, std::int32_t *count_out) = nullptr;
  void (*release_json_object)(void *object) = nullptr;
  bool (*validate_empty_match_streams)(const char *json_text) = nullptr;

  // resident_multimatch.inc:275-283 (Android) prewarms the slot's location
  // tilemap with g_game_state_context_a() before it allocates the manager; a
  // failure releases the parsed root and binds no slot. iOS has no probe
  // globals, so the engine half resolves the same context A and runs the one
  
  bool (*prewarm_location_tilemap)(std::int32_t location_id) = nullptr;

  // multi-stop clears the legacy singleton configure mailbox so per-slot
  // revisions never leak back into it (cr_replay_probe.cpp:6442-6458).
  void (*reset_singleton_mailbox)() = nullptr;
};

// Process-wide installation. Copying is by value; ops must outlive the process.
void resident_install_host(const ResidentHostOps *ops);
const ResidentHostOps &resident_host();

// ============================================================================
// Entry surface (Android resident_multimatch.inc:424-1636)
// ============================================================================

// Android resident_send_status: multi-status.
void resident_send_status(int socket_fd);

// Android handle_resident_env_command: `env <id> <verb> ...`.
void resident_handle_env_command(int socket_fd, std::int32_t slot_id, const char *command);

// Android handle_resident_batch_session: batch-v1 / batch-zlib-v1 and the
// CRTF training variant.
void resident_handle_batch_session(int socket_fd, bool training_capture = false, bool compress_json = false);

// Android parse_resident_env_prefix (resident_multimatch.inc:1616-1636).
bool resident_parse_env_prefix(const char *command, std::int32_t *slot_id_out, const char **nested_command_out);

// Android multi-status (cr_replay_probe.cpp:6432-6441).
void resident_send_multi_status(int socket_fd);

// Android multi-stop (cr_replay_probe.cpp:6442-6458).
void resident_stop_mode(int socket_fd);

// Android's resident-mode gate for unprefixed verbs (cr_replay_probe.cpp:6460-
// 6467). Returns true when it answered the command itself.
bool resident_reject_unprefixed(int socket_fd, const char *command);

// True while resident mode owns the engine lane.
bool resident_mode_active();
