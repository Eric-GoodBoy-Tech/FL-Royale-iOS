// ============================================================================

//
// Included once, at global scope, by probe_engine_bridge.cpp immediately after
// probe_resident_multimatch.inc. It opens namespace crprobe itself so every
// binding can name the existing bridge primitives directly; nothing here is a
// second implementation of an engine unit.
//
// Android authority: native_runner/probe/resident_multimatch.inc:1-1636.
// Android reaches these units through probe globals. iOS has no such globals,
// so each table slot below forwards to the primitive that already owns the
// Android body on this platform:
//
//   create_manager            -> engine_create_match_json (the G-1 chain)
//   destroy_manager           -> kGameStateDestroy/BaseDestroy/Delete anchors
//   bind/unbind_context       -> eta_begin_runtime_telemetry_epoch /
//                                eta_rebind_owned_epoch + command mailbox
//   manager_tick / step       -> kManagerTickFieldOffset /
//                                original GameState step continuation
//   battle_finalized          -> read_battle_result (roots + crowns + words)
//   build_observation         -> encode_observe / encode_observe_atomic
//   inject_command            -> probe_inject_command_json
//   resolve/format deploy     -> probe_resolve_hand_request / probe_format_deploy
//   resolve/format ability    -> original_hero::resolve_ready_ability_request /
//                                original_hero::format_ability_command
//   parse/lookup/inspect/free -> probe_parse_json_text /
//                                probe_lookup_json_member /
//                                probe_inspect_pointer_array /
//                                probe_release_json_object
//   read_native_entity_identity -> read_native_entity_identity (entities)
//   compress_payload          -> zlib compress2 (Z_BEST_SPEED)
//
// C11/R-A: begin_capture and copy_tower_troop_runtimes are now real bindings.
// probe_observe_atomic.cpp owns the tower ring and the observation capture;
// the three exported accessors in probe_observe_atomic.h forward to those
// helpers.  resident_capture_begin itself returns true once it has published
// the source; the fail-closed decision is made later by
// build_resident_training_capture's tail checks
// (probe_resident_multimatch.inc:1600-1604/1680-1682/1700-1702), which reject
// when the combat/phase/tower rings are not installed and attested.  The
// module then falls back to atomic JSON exactly like Android's writer-failure
// branch; it never claims a hook that is not there.
// ============================================================================

#include <zlib.h>

namespace crprobe {
namespace resident_host {

// ---- small boundary helpers -------------------------------------------------

constexpr std::size_t kResidentHostLogBytes = 512;

void log_text(const char *tag, const char *detail) {
  CRPROBE_LOGI("resident host %s%s%s", tag != nullptr ? tag : "",
               detail != nullptr && *detail != '\0' ? ": " : "",
               detail != nullptr ? detail : "");
}

void copy_error(char *destination, std::size_t capacity, const char *text) {
  if (destination == nullptr || capacity == 0) return;
  std::snprintf(destination, capacity, "%s", text != nullptr ? text : "resident host operation failed");
}

// ---- runner mode / identity -------------------------------------------------

bool semantic_headless_mode() {
  return !probe_native_render_mode();
}

void stop_native_worker() {
  // Android resident_start_mode :180-190 sets the resident request, wakes the
  // headless worker and waits for it to exit before the resident slots own the
  
  probe_control_worker_stop();
  log_text("stop_native_worker", "controlled worker stopped for resident mode");
}

bool current_identity(std::uint64_t *generation, std::uint64_t *state_epoch) {
  if (generation == nullptr || state_epoch == nullptr) return false;
  MatchState state = {};
  if (!engine_match_state(&state) || !state.valid) return false;
  *generation = state.generation;
  *state_epoch = state.state_epoch;
  return true;
}

void host_log(const char *message) { log_text("log", message); }

// ---- manager lifecycle ------------------------------------------------------

// Per-manager published engine state. Android's probe globals are retargeted by
// resident_bind_slot (:110-125); the iOS bridge has ONE MatchState, so a slot
// switch must restore the whole stored record (manager/world/object graph), not
// only the identity fields. The table is keyed by manager address and is only
// touched on the resident control lane.
struct ResidentPublishedMatch {
  bool used = false;
  void *manager = nullptr;
  MatchState state = {};
  // Android resident_multimatch.inc:332 stores the slot revision beside the
  // identity. The iOS bridge keeps it here so a failed create can put the
  // previous slot's revision back (snapshot identity reads it).
  std::uint64_t config_revision = 0;
};
// Android owns sixteen resident slots. The iOS bridge also records the
// singleton publication that resident_construct_slot replaces, so the table
// must hold 16 + 1 rows. A full table is an error, never a silent drop.
constexpr std::size_t kResidentPublishedCapacity = kResidentMaxSlots + 1;
ResidentPublishedMatch g_resident_published[kResidentPublishedCapacity] = {};

bool lookup_publication(void *manager, ResidentPublishedMatch *out) {
  if (manager == nullptr || out == nullptr) return false;
  for (const auto &row : g_resident_published) {
    if (row.used && row.manager == manager) {
      *out = row;
      return true;
    }
  }
  return false;
}

bool remember_publication(const MatchState &state, std::uint64_t config_revision) {
  if (!state.valid || state.manager == 0) return false;
  ResidentPublishedMatch *free_row = nullptr;
  for (auto &row : g_resident_published) {
    if (row.used && row.manager == reinterpret_cast<void *>(state.manager)) {
      row.state = state;
      row.config_revision = config_revision;
      return true;
    }
    if (!row.used && free_row == nullptr) free_row = &row;
  }
  if (free_row == nullptr) return false;
  free_row->used = true;
  free_row->manager = reinterpret_cast<void *>(state.manager);
  free_row->state = state;
  free_row->config_revision = config_revision;
  return true;
}

bool save_current_publication() {
  MatchState current = {};
  if (!engine_match_state(&current) || !current.valid || current.manager == 0) return true;
  return remember_publication(current, g_probe_config_revision);
}

bool take_publication(void *manager, MatchState *out) {
  if (manager == nullptr || out == nullptr) return false;
  ResidentPublishedMatch row = {};
  if (!lookup_publication(manager, &row)) return false;
  *out = row.state;
  return true;
}


void forget_publication(void *manager) {
  for (auto &row : g_resident_published) {
    if (row.manager == manager) {
      row = ResidentPublishedMatch{};
      return;
    }
  }
}

// Defined below; create_manager's post-create validation failure must tear the
// fresh manager down like Android resident_construct_slot:311-322, including
// end_combat_event_epoch() before the three destroy anchors.
void destroy_manager(void *manager);
void end_epochs(void *manager);

// Bridge primitives are defined earlier in this TU (namespace crprobe):
// engine_create_match_json_resident(), restore_match_publication() and
// probe_clear_controlled_publication().

bool create_manager(const ResidentCreateRequest &request, ResidentCreateResult *result) {
  if (result == nullptr) return false;
  *result = ResidentCreateResult{};
  if (request.replay_json == nullptr || request.replay_json[0] != '{' ||
      request.slot_id < 0 || static_cast<std::size_t>(request.slot_id) >= kResidentMaxSlots) {
    copy_error(result->error, sizeof(result->error), "resident replay request is invalid");
    return false;
  }
  // Android owns sixteen managers; the iOS bridge publishes one MatchState but
  // keeps every resident manager's full record in g_resident_published, so a
  // later bind restores the exact slot instead of clearing or reusing another.
  if (!engine_attached()) {
    copy_error(result->error, sizeof(result->error), "engine-not-attached");
    return false;
  }

  MatchState previous = {};
  const bool had_previous = engine_match_state(&previous) && previous.valid;
  // A failed create leaves no controlled publication (Android :311-323 clears
  // the probe context). The previous slot's full record is saved below, so a
  // later bind restores it.
  if (!save_current_publication()) {
    copy_error(result->error, sizeof(result->error), "resident publication table is full");
    return false;
  }

  // Exactly the canonical configure chain: one fresh manager, loadReplay only
  // once, the six-object acceptance and the identity publication are all owned
  // there. Reusing it keeps the resident path and the single-match verbs on one
  // implementation.
  //
  // Android resident_construct_slot:297-310 seeds the load-hook identity from
  // the process frontier, never from whichever slot was bound before. The iOS
  // bridge allocates identity in publish_state() by pre-incrementing two
  // process counters; raise them to the requested frontier first so the new
  // manager is born above every previously observed generation/epoch. The
  // counters are u32 by bridge design, so the u64 frontier is clamped.
  if (request.generation_seed > g_owned_capture_generation) {
    g_owned_capture_generation =
        static_cast<std::uint32_t>(request.generation_seed > UINT32_MAX ? UINT32_MAX : request.generation_seed);
  }
  if (request.state_epoch_seed > g_owned_capture_epoch) {
    g_owned_capture_epoch =
        static_cast<std::uint32_t>(request.state_epoch_seed > UINT32_MAX ? UINT32_MAX : request.state_epoch_seed);
  }
  char response[4096] = {};
  if (!engine_create_match_json_resident(request.replay_json, response, sizeof(response))) {
    copy_error(result->error, sizeof(result->error), "resident configure chain did not answer");
    log_text("create_manager", response);
    return false;
  }

  MatchState state = {};
  const bool state_valid = engine_match_state(&state) && state.valid && state.manager != 0;
  const bool fresh_manager =
      state_valid && (!had_previous || state.manager != previous.manager);
  // finish_failure() returns true after writing the response, so the C++ return
  // is only "a response was written". The engine's own ok flag decides success.
  const bool response_ok = std::strstr(response, "\"ok\":true") != nullptr;
  if (!fresh_manager || !response_ok) {
    char detail[kResidentHostLogBytes] = {};
    std::snprintf(detail, sizeof(detail), "%s", response);
    log_text("create_manager failed", detail);
    // The configure chain may have published the fresh manager before a later
    // stage (eta commit) refused it. Tear down only that fresh manager and
    // leave no controlled publication, exactly like Android :311-323.
    if (fresh_manager) {
      end_epochs(reinterpret_cast<void *>(state.manager));
      destroy_manager(reinterpret_cast<void *>(state.manager));
    }
    probe_clear_controlled_publication();
    copy_error(result->error, sizeof(result->error),
               response_ok ? "resident configure rejected the replay"
                           : "resident configure reported failure");
    return false;
  }

  // Android resident_multimatch.inc:311 consumes g_last_loaded_queue_count, the
  // value the load hook published immediately after loadReplay (:8538-8541/
  // :8594). The publish is the single owner of this snapshot; re-reading
  // manager+0x38 here would create a second reader at a later instant.
  const std::int32_t queue_count = probe_loaded_queue_count();
  if (state.location_id != 0 && request.location_id != 0 &&
      state.location_id != static_cast<std::uint64_t>(request.location_id)) {
    // The request carries the location resident_parse_replay extracted; the
    // bridge re-parses the same body. A mismatch means the two paths disagree.
    copy_error(result->error, sizeof(result->error), "resident location id diverged during configure");
    // Android resident_construct_slot:311-322 ends the combat epoch before
    // destroying the freshly loaded manager; do not leak it.
    end_epochs(reinterpret_cast<void *>(state.manager));
    destroy_manager(reinterpret_cast<void *>(state.manager));
    probe_clear_controlled_publication();
    return false;
  }
  if (queue_count != 0) {
    // Android resident_construct_slot requires g_last_loaded_queue_count == 0.
    // Do not publish a slot whose load was not an empty stream.
    copy_error(result->error, sizeof(result->error),
               "native manager did not load a fresh empty-stream match");
    // Android :312: end_combat_event_epoch(manager) precedes the destroys.
    end_epochs(reinterpret_cast<void *>(state.manager));
    destroy_manager(reinterpret_cast<void *>(state.manager));
    probe_clear_controlled_publication();
    return false;
  }

  // Publish this manager's full record and its slot config revision
  // (Android resident_construct_slot :335 sets config_processed_sequence to the
  // slot revision before the first bind).
  if (!remember_publication(state, state.generation)) {
    end_epochs(reinterpret_cast<void *>(state.manager));
    destroy_manager(reinterpret_cast<void *>(state.manager));
    probe_clear_controlled_publication();
    copy_error(result->error, sizeof(result->error), "resident publication table is full");
    return false;
  }
  g_probe_config_revision = state.generation;
  result->ok = true;
  result->manager = reinterpret_cast<void *>(state.manager);
  result->replay_root = request.replay_root;
  result->generation = state.generation;
  result->state_epoch = state.state_epoch;
  result->tick = static_cast<std::int32_t>(state.tick);
  result->last_loaded_queue_count = queue_count;
  result->loaded_fresh = true;
  return true;
}

void destroy_manager(void *manager) {
  if (manager == nullptr) return;
  const std::uint64_t address = reinterpret_cast<std::uint64_t>(manager);
  MatchState state = {};
  const bool owned = engine_match_state(&state) && state.valid && state.manager == address;
  // Android resident_destroy_slot: g_game_state_destroy, then
  // g_game_state_base_destroy, then g_game_state_delete. Same order and target.
  const char *anchors[] = {"kGameStateDestroyOffset", "kGameStateBaseDestroyOffset", "kGameStateDeleteOffset"};
  for (const char *anchor : anchors) {
    const char *reason = "";
    if (!call_engine_named(anchor, CallShape::kU64OneArg, address, 0, nullptr, &reason)) {
      CRPROBE_LOGE("resident host destroy_manager: %s failed (%s)", anchor, reason != nullptr ? reason : "");
    }
  }
  if (owned) publish_state(MatchState{});
  forget_publication(manager);
}

void release_replay_root(void *replay_root) {
  if (replay_root != nullptr) probe_release_json_object(replay_root);
}

// ---- probe-context bind / unbind -------------------------------------------

void bind_context(void *manager, std::uint64_t generation, std::uint64_t state_epoch, std::int32_t tick,
                  std::uint64_t config_revision, bool reset_telemetry,
                  const ResidentTowerTroopRuntimeState *states, std::size_t state_count) {
  if (manager == nullptr) {
    log_text("bind_context", "null manager");
    return;
  }
  // Android resident_multimatch.inc:119 restores the bound slot's tick into
  // g_last_controlled_tick as part of the probe-context switch. The iOS port
  // keeps the module mirror (g_resident_context.last_controlled_tick) and
  // must publish the same value to the global plain deploy reads; both live
  // in the controlled lane, so the write shares that lane's lock.
  pthread_mutex_lock(&g_step_control_mutex);
  g_last_controlled_tick = tick;
  pthread_mutex_unlock(&g_step_control_mutex);
  // Android resident_bind_slot calls resident_save_bound_slot() before it
  // overwrites the probe globals; keep the outgoing slot's full publication.
  save_current_publication();
  MatchState state = {};
  ResidentPublishedMatch row = {};
  if (lookup_publication(manager, &row)) {
    state = row.state;
  } else {
    MatchState current = {};
    if (!engine_match_state(&current) || !current.valid ||
        current.manager != reinterpret_cast<std::uint64_t>(manager)) {
      log_text("bind_context", "manager is not the published match");
      return;
    }
    state = current;
    (void)remember_publication(state, g_probe_config_revision);
  }
  state.generation = static_cast<std::uint32_t>(generation);
  state.state_epoch = static_cast<std::uint32_t>(state_epoch);
  state.tick = static_cast<std::uint64_t>(tick < 0 ? 0 : tick);
  // Android resident_bind_slot:113 restores g_config_processed_sequence
  // unconditionally; the iOS snapshot identity reads this global.
  g_probe_config_revision = config_revision;
  restore_match_publication(state);
  // Android resident_bind_slot:114-115 publishes the controlled manager and the
  // slot generation with the tick. The iOS snapshot identity reads this pair as
  // the controlled owner, so a slot switch must move it with the record.
  pthread_mutex_lock(&g_step_control_mutex);
  g_control_manager = state.manager;
  g_control_generation = generation;
  pthread_mutex_unlock(&g_step_control_mutex);
  char response[512] = {};
  // resident_multimatch.inc:119-130: reset_telemetry=true replays the full
  // begin/bind/restore; reset_telemetry=false does nothing to the telemetry
  // rings (the slot switch is not an epoch change). The port previously ran
  // eta_rebind_owned_epoch here (end + arm), which cleared the same epoch's
  // ring/sequence; that is not the reference behavior.
  const bool rebound = reset_telemetry ? eta_begin_runtime_telemetry_epoch(state, response, sizeof(response))
                                       : true;
  if (!rebound) log_text("bind_context", response);
  if (reset_telemetry && state_count != 0 && states != nullptr) {
    // Android resident_bind_slot:127 restores the preserved tower-troop
    // runtimes through the same ring snapshot accessor.  The observation TU
    // owns the ring; this forwards to it instead of keeping a second cache.
    // The restore helper no-ops unless the request identity is valid, so log
    // the applied case only when generation/state_epoch/tick pass that guard;
    // otherwise say it was a no-op rather than claiming a restore.
    if (generation != 0 && state_epoch != 0 && tick >= 0) {
      resident_restore_tower_troop_runtimes(generation, state_epoch, tick, states, state_count);
      log_text("bind_context", "tower-troop runtimes restored");
    } else {
      log_text("bind_context", "tower-troop runtime restore no-op (invalid generation/state_epoch/tick)");
    }
  }
}

// Android resident_multimatch.inc:62/79/120 keep g_last_loaded_queue_count in
// step with the bound slot. Publish the module's per-slot value to the same
// bridge global `status` reads; never re-read the queue.
void publish_loaded_queue_count(std::int32_t count) {
  probe_publish_loaded_queue_count(count);
}

void publish_control_ended(bool ended) {
  // The bound slot's terminal value is the process terminal `status` reads.
  // Publish under the step lock that owns g_controlled_terminal, so a status
  // snapshot can never combine the slot's ended flag with an older one.
  pthread_mutex_lock(&g_step_control_mutex);
  g_controlled_terminal.control_ended = ended;
  pthread_cond_broadcast(&g_step_control_cond);
  pthread_mutex_unlock(&g_step_control_mutex);
}

void unbind_context() {
  // Android resident_multimatch.inc:76 clears g_last_controlled_tick with the
  // rest of the probe context. The module mirror is cleared by the caller;
  // publish the same clear to the deploy basis under its owner's lock.
  pthread_mutex_lock(&g_step_control_mutex);
  g_control_manager = 0;
  g_control_generation = 0;
  g_last_controlled_tick = -1;
  pthread_mutex_unlock(&g_step_control_mutex);
  // Android resident_clear_probe_context (:70-95) resets the engine-owned
  // half: the queued command, the pending snapshot request and the stored
  // snapshot table (every row plus g_next_snapshot_handle = 1). The live
  // table is bridge-side, so the clear must happen here; the module does not
  // keep a second copy. Wrappers are not deleted here, exactly like Android:
  // destroy releases them first (release_all_stored_snapshots_on_worker).
  pthread_mutex_lock(&g_probe_command.mutex);
  g_probe_command.pending_sequence = 0;
  g_probe_command.processed_sequence = 0;
  g_probe_command.pending_manager = 0;
  g_probe_command.pending_generation = 0;
  g_probe_command.last_succeeded = false;
  pthread_mutex_unlock(&g_probe_command.mutex);

  pthread_mutex_lock(&g_probe_snapshots.mutex);
  g_probe_snapshots.request_sequence = 0;
  g_probe_snapshots.processed_sequence = 0;
  g_probe_snapshots.processing_sequence = 0;
  g_probe_snapshots.pending = ProbeSnapshotRequest{};
  g_probe_snapshots.last_succeeded = false;
  g_probe_snapshots.last_error[0] = '\0';
  g_probe_snapshots.last_response[0] = '\0';
  for (auto &row : g_probe_snapshots.rows) row = ProbeStoredSnapshot{};
  g_probe_snapshots.next_handle = 1;
  pthread_mutex_unlock(&g_probe_snapshots.mutex);
}

void end_epochs(void *manager) {
  (void)manager;
  // Android end_combat_event_epoch(manager); iOS's teardown entry is the
  // configure pre-hook, which closes the ring and drops the local gates.
  eta_before_owned_configure();
}

void clear_scheduled(void *manager) {
  if (manager != nullptr) probe_clear_scheduled(reinterpret_cast<std::uint64_t>(manager));
}

void release_snapshots() { probe_snapshot_release_all(); }

// ---- step primitives --------------------------------------------------------

std::int32_t manager_tick(void *manager) {
  if (manager == nullptr) return -1;
  std::uint64_t tick = 0;
  if (!read_field(reinterpret_cast<std::uint64_t>(manager), kAnchorManagerTick, 4, &tick, nullptr)) return -1;
  return static_cast<std::int32_t>(tick);
}

void process_scheduled(void *manager) {
  if (manager != nullptr) probe_process_scheduled(reinterpret_cast<std::uint64_t>(manager));
}

void step(void *manager) {
  if (manager == nullptr) return;
  // resident_step_bound has already processed the scheduler. The carrier
  // publisher attests the stock continuation before publishing its wrapper.
  const std::uint64_t address = reinterpret_cast<std::uint64_t>(manager);
  if (const NativeStep original = g_native_step_original.load(std::memory_order_acquire)) {
    original(address);
  } else {
    const char *reason = "";
    std::uint64_t result = 0;
    if (!call_engine_named5(kAnchorStepEntry, address, 0, 0, 0, 0, &result, &reason)) {
      CRPROBE_LOGE("resident host step failed: %s", reason != nullptr ? reason : "");
    }
  }
  // Android resident_multimatch.inc:361 publishes the post-step tick into
  // g_last_controlled_tick. Without it a plain deploy after resident steps
  // would keep the bind-time basis instead of the advanced one.
  pthread_mutex_lock(&g_step_control_mutex);
  g_last_controlled_tick = manager_tick(manager);
  pthread_mutex_unlock(&g_step_control_mutex);
}

bool battle_finalized(void *manager) {
  if (manager == nullptr) return false;
  std::uint64_t world = 0;
  if (!read_field(reinterpret_cast<std::uint64_t>(manager), kAnchorManagerWorld, 8, &world, nullptr) || world == 0) {
    return false;
  }
  // Android cr_replay_probe.cpp:2626-2644 read_battle_result: the terminal
  // word is not a result by itself. Both player roots must resolve and the
  // native crown graph must derive; an unreadable/half-destroyed world stays
  // false, never "ended".
  BattleResultRead battle = {};
  return read_battle_result(world, &battle) && battle.finalized;
}

// ---- observation ------------------------------------------------------------

// ObserveInputs and AtomicInputs share this exact prefix; the encoders own the
// rest. One template keeps the resident identity/tick binding in one place.
template <typename Inputs>
void fill_capture_inputs(void *manager, std::uint64_t generation, Inputs *inputs) {
  MatchState state = {};
  (void)engine_match_state(&state);
  inputs->manager = reinterpret_cast<std::uint64_t>(manager);
  inputs->world = state.world;
  inputs->live = true;
  inputs->generation = static_cast<std::uint32_t>(generation);
  inputs->state_epoch = static_cast<std::uint32_t>(probe_runtime_state_epoch(state.manager, state.generation));
  inputs->steps = state.completed_steps;
  std::uint64_t tick_offset = 0;
  if (offset_lookup(kAnchorManagerTick, &tick_offset, nullptr)) {
    inputs->tick_counter = reinterpret_cast<std::uint64_t>(manager) + tick_offset;
    inputs->tick_counter_u32 = true;
  }
}

bool build_observation(void *manager, std::uint64_t generation, const char *kind, char *out,
                       std::size_t capacity) {
  if (manager == nullptr || kind == nullptr || out == nullptr || capacity < 512) return false;
  MatchState state = {};
  if (!engine_match_state(&state) || !state.valid || state.manager != reinterpret_cast<std::uint64_t>(manager)) {
    return false;
  }
  if (std::strcmp(kind, "observe") == 0) {
    ObserveInputs inputs = {};
    fill_capture_inputs(manager, generation, &inputs);
    ObserveReport report = {};
    return encode_observe(inputs, out, capacity, &report);
  }

  if (std::strcmp(kind, "observe-atomic") == 0) {
    AtomicInputs inputs = {};
    fill_capture_inputs(manager, generation, &inputs);
    AtomicReport report = {};
    return encode_observe_atomic(inputs, out, capacity, &report);
  }

  if (std::strcmp(kind, "observe-rich") == 0) {
    
    // (Android resident_multimatch.inc:398-399); the atomic encoder's nested
    // diagnostic is a different surface.
    return encode_rich_observation(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(manager)),
                                   generation, out, capacity);
  }
  return false;
}

// ---- command / deploy / ability --------------------------------------------

bool inject_command(void *manager, const char *command_json) {
  if (manager == nullptr || command_json == nullptr) return false;
  const char *reason = "";
  return probe_inject_command_json(reinterpret_cast<std::uint64_t>(manager), command_json, &reason);
}

bool resolve_deploy(void *manager, std::int32_t owner, std::int32_t hand_index, std::int32_t position_x,
                    std::int32_t position_y, ResidentDeployRequest *request) {
  if (request == nullptr) return false;
  ProbeDeployRequest resolved = {};
  const char *reason = "";
  if (!probe_resolve_hand_request(reinterpret_cast<std::uint64_t>(manager), owner, hand_index, position_x,
                                  position_y, &resolved, &reason)) {
    return false;
  }
  request->player_id_high = resolved.player_id_high;
  request->player_id = resolved.player_id;
  request->card_id = resolved.card_id;
  request->card_parameter = resolved.card_parameter;
  request->position_x = resolved.position_x;
  request->position_y = resolved.position_y;
  request->root_card_id = resolved.root_card_id;
  request->deck_slot = resolved.deck_slot;
  request->cost = resolved.cost;
  request->form_code = resolved.form_code;
  return true;
}

bool format_deploy(const ResidentDeployRequest &request, std::int32_t command_tick, char *out,
                   std::size_t capacity) {
  ProbeDeployRequest native = {};
  native.player_id_high = request.player_id_high;
  native.player_id = request.player_id;
  native.card_id = request.card_id;
  native.card_parameter = request.card_parameter;
  native.position_x = request.position_x;
  native.position_y = request.position_y;
  native.root_card_id = request.root_card_id;
  native.deck_slot = request.deck_slot;
  native.cost = request.cost;
  native.form_code = request.form_code;
  return probe_format_deploy(native, command_tick, out, capacity);
}

bool resolve_ability(void *manager, std::int32_t owner, std::int32_t object_index,
                     std::int32_t secondary_index, ResidentAbilityRequest *request) {
  if (manager == nullptr || request == nullptr) return false;
  original_hero::AbilityRequest resolved = {};
  if (!original_hero::resolve_ready_ability_request(manager, owner, object_index, secondary_index, &resolved)) {
    return false;
  }
  request->player_id_high = resolved.player_id_high;
  request->player_id_low = resolved.player_id_low;
  request->champion_game_id = resolved.champion_game_id;
  request->controller_slot = resolved.controller_slot;
  request->action_data_global_id = resolved.action_data_global_id;
  request->remaining_charges_raw = resolved.remaining_charges_raw;
  request->button_state = resolved.button_state;
  return true;
}

bool format_ability(const ResidentAbilityRequest &request, std::int32_t command_tick, char *out,
                    std::size_t capacity) {
  original_hero::AbilityRequest native = {};
  native.player_id_high = request.player_id_high;
  native.player_id_low = request.player_id_low;
  native.champion_game_id = request.champion_game_id;
  native.controller_slot = request.controller_slot;
  native.action_data_global_id = request.action_data_global_id;
  native.remaining_charges_raw = request.remaining_charges_raw;
  native.button_state = request.button_state;
  return original_hero::format_ability_command(native, command_tick, out, capacity);
}

// Android cr_replay_probe.cpp:6595-6600, token-for-token.
bool is_replay_schedule_command(const char *command) {
  return command != nullptr && (std::strcmp(command, "replay-schedule-clear") == 0 ||
                                std::strncmp(command, "replay-schedule-status ", 23) == 0 ||
                                std::strncmp(command, "replay-schedule-card ", 21) == 0 ||
                                std::strncmp(command, "replay-schedule-ability ", 24) == 0);
}

bool replay_schedule(const char *command, char *out, std::size_t capacity) {
  if (command == nullptr || out == nullptr) return false;
  char verb[64] = {};
  std::size_t length = 0;
  while (command[length] != '\0' && command[length] != ' ' && command[length] != '\t') {
    if (length + 1 >= sizeof(verb)) return false;
    verb[length] = command[length];
    ++length;
  }
  const char *args = command + length;
  return probe_schedule_command_json(verb, args, out, capacity);
}

// ---- JSON primitives (Android resident_parse_replay:208-243) ---------------

void *parse_json_text(const char *text) {
  const char *reason = "";
  void *root = probe_parse_json_text(text, &reason);
  if (root == nullptr) log_text("parse_json_text", reason);
  return root;
}

void *lookup_json_member(void *root, const char *key) {
  const char *reason = "";
  return probe_lookup_json_member(root, key, &reason);
}

bool inspect_pointer_array(void *array, std::int32_t *count_out) {
  return probe_inspect_pointer_array(array, count_out);
}

void release_json_object(void *object) { probe_release_json_object(object); }

// Android resident_multimatch.inc:277 calls the probe global
// prewarm_location_tilemap(g_game_state_context_a(), location_id). The bridge

// module sees the Android call shape without a second implementation.
bool prewarm_location_tilemap(std::int32_t location_id) {
  return probe_prewarm_location_tilemap_context_a(location_id);
}

// Android cr_replay_probe.cpp:1769-1783 validate_empty_match_streams. Exact
// body: parse once, look up battle/cmd/evt, require two empty pointer arrays,
// release the root on every path. Same primitives resident_parse_replay uses.
bool validate_empty_match_streams(const char *json_text) {
  return crprobe::probe_validate_empty_match_streams(json_text);
}

bool compress_payload(const char *input, std::size_t input_size, char *out,
                      std::size_t capacity, std::size_t *out_size) {
  uLongf compressed_size = static_cast<uLongf>(capacity);
  const int result = compress2(reinterpret_cast<Bytef *>(out), &compressed_size,
                               reinterpret_cast<const Bytef *>(input),
                               static_cast<uLong>(input_size), Z_BEST_SPEED);
  if (result != Z_OK) return false;
  *out_size = static_cast<std::size_t>(compressed_size);
  return true;
}

// ---- identity / mailbox -----------------------------------------------------

bool host_read_native_entity_identity(const void *object, NativeEntityIdentityView *out) {
  if (object == nullptr || out == nullptr) return false;
  EntityNativeIdentityView raw = {};
  if (!crprobe::read_native_entity_identity(reinterpret_cast<std::uint64_t>(object), &raw)) return false;
  out->validated = true;
  out->native_object_id = raw.native_object_id;
  out->owner = raw.owner;
  out->object_index = raw.object_index;
  out->secondary_index = raw.secondary_index;
  return true;
}

void clear_singleton_mailbox() {
  pthread_mutex_lock(&g_probe_command.mutex);
  g_probe_command.pending_sequence = 0;
  g_probe_command.processed_sequence = 0;
  g_probe_command.pending_manager = 0;
  g_probe_command.pending_generation = 0;
  g_probe_command.json[0] = '\0';
  g_probe_command.last_succeeded = false;
  pthread_mutex_unlock(&g_probe_command.mutex);
}

}  // namespace resident_host

void install_resident_host() {
  ResidentHostOps ops = {};
  ops.semantic_headless_mode = &resident_host::semantic_headless_mode;
  ops.stop_native_worker = &resident_host::stop_native_worker;
  ops.current_identity = &resident_host::current_identity;
  ops.log = &resident_host::host_log;
  ops.create_manager = &resident_host::create_manager;
  ops.destroy_manager = &resident_host::destroy_manager;
  ops.release_replay_root = &resident_host::release_replay_root;
  ops.bind_context = &resident_host::bind_context;
  ops.unbind_context = &resident_host::unbind_context;
  ops.publish_loaded_queue_count = &resident_host::publish_loaded_queue_count;
  ops.publish_control_ended = &resident_host::publish_control_ended;
  ops.end_epochs = &resident_host::end_epochs;
  ops.clear_scheduled = &resident_host::clear_scheduled;
  ops.release_snapshots = &resident_host::release_snapshots;
  // C11/R-A: the observation TU owns the tower snapshot ring; this is the
  // same Android copy_tower_troop_runtimes accessor, not a second cache.
  ops.copy_tower_troop_runtimes = &resident_copy_tower_troop_runtimes;
  ops.manager_tick = &resident_host::manager_tick;
  ops.process_scheduled = &resident_host::process_scheduled;
  ops.step = &resident_host::step;
  ops.battle_finalized = &resident_host::battle_finalized;
  ops.build_observation = &resident_host::build_observation;
  ops.inject_command = &resident_host::inject_command;
  ops.resolve_deploy = &resident_host::resolve_deploy;
  ops.format_deploy = &resident_host::format_deploy;
  ops.resolve_ability = &resident_host::resolve_ability;
  ops.format_ability = &resident_host::format_ability;
  ops.is_replay_schedule_command = &resident_host::is_replay_schedule_command;
  ops.replay_schedule = &resident_host::replay_schedule;
  // C11/R-A: the CRTF source forwards to the observation TU's collect pass;
  // its tail callbacks report the real ring install/attestation state and
  // fail closed, so the module falls back instead of over-claiming.
  ops.begin_capture = &resident_capture_begin;
  ops.compress_payload = &resident_host::compress_payload;
  ops.read_native_entity_identity = &resident_host::host_read_native_entity_identity;
  ops.parse_json_text = &resident_host::parse_json_text;
  ops.lookup_json_member = &resident_host::lookup_json_member;
  ops.inspect_pointer_array = &resident_host::inspect_pointer_array;
  ops.release_json_object = &resident_host::release_json_object;
  ops.validate_empty_match_streams = &resident_host::validate_empty_match_streams;
  ops.prewarm_location_tilemap = &resident_host::prewarm_location_tilemap;
  ops.reset_singleton_mailbox = &resident_host::clear_singleton_mailbox;
  ::resident_install_host(&ops);
}

}  // namespace crprobe
