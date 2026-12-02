// Resident multi-match execution for semantic headless training.
//
// Android authority: native_runner/probe/resident_multimatch.inc:1-1636.
// This include is the iOS port. It keeps the Android slot table, probe-context
// swap, env verb surface, batch data plane and byte-exact training capture, and
// reaches the engine only through ResidentHostOps (probe_resident_multimatch.h).
//
// Included at file scope, exactly once, by probe_engine_bridge.cpp:
//   #include "probe_resident_multimatch.inc"
// Nothing here writes an engine address; every native value arrives bounded and
// already validated from the host.

#ifndef CRPROBE_RESIDENT_MULTIMATCH_INCLUDED
#define CRPROBE_RESIDENT_MULTIMATCH_INCLUDED

#include "probe_resident_multimatch.h"

#include "probe_json.h"
#include "probe_log.h"

#include <atomic>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>

#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

// ---------------------------------------------------------------------------
// Host installation
// ---------------------------------------------------------------------------

namespace {
ResidentHostOps g_resident_host = {};
}  // namespace

void resident_install_host(const ResidentHostOps *ops) {
  if (ops == nullptr) {
    g_resident_host = ResidentHostOps{};
    return;
  }
  g_resident_host = *ops;
}

const ResidentHostOps &resident_host() { return g_resident_host; }

void resident_publish_control_ended(bool ended) {
  if (const ResidentHostOps &host = resident_host(); host.publish_control_ended != nullptr) {
    host.publish_control_ended(ended);
  }
}

// ---------------------------------------------------------------------------
// Slot table and probe context (Android resident_multimatch.inc:12-43)
// ---------------------------------------------------------------------------



// Probe-context fields that the iOS module owns. The command mailbox, the
// pending snapshot operation and the stored snapshot table are bridge-side
// (g_probe_command / g_probe_snapshots); resident_clear_probe_context clears
// those through host.unbind_context() rather than keeping dead copies here.

// Every Android process-global that resident_clear_probe_context()/:70-95 and
// resident_bind_slot()/:97-134 read or write. The iOS probe keeps one match, so
// the module owns this bookkeeping and the host retargets its own state through
// bind_context/unbind_context.
struct ResidentProbeContext {
  void *controlled_manager = nullptr;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::uint64_t config_processed_sequence = 0;
  std::uint64_t completed_steps = 0;
  std::int32_t last_controlled_tick = -1;
  bool control_ended = false;
  std::int32_t last_loaded_queue_count = -1;
};

struct ResidentMatchSlot {
  bool occupied = false;
  void *manager = nullptr;
  void *replay_root = nullptr;
  char replay_json[kMaxReplayConfigBytes] = {};
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::uint64_t config_revision = 0;
  std::uint64_t completed_steps = 0;
  std::int32_t tick = -1;
  std::int32_t last_loaded_queue_count = -1;
  std::uint32_t stagnant_steps = 0;
  bool ended = false;
  bool telemetry_ready = false;
  std::size_t tower_troop_runtime_count = 0;
  ResidentTowerTroopRuntimeState tower_troop_runtimes[kMaxStoredTowerTroopRuntimes] = {};
};

ResidentMatchSlot g_resident_slots[kResidentMaxSlots] = {};
std::int32_t g_resident_bound_slot = -1;
std::uint64_t g_resident_switch_count = 0;
std::uint64_t g_resident_total_steps = 0;
// Binding a resident slot restores that match's observation identity into the
// legacy globals. New matches must not allocate from those restored values:
// doing so can reuse another live slot's generation/state-epoch pair.
std::uint64_t g_resident_generation_frontier = 0;
std::uint64_t g_resident_state_epoch_frontier = 0;
// Cross-thread publication. resident_start_mode/resident_stop_mode store on the
// control lane (probe_server ControlLaneGuard); the normal-tick refusal reads it
// from the stock step thread while holding only the mailbox mutex. Release/
// acquire keeps that read off the control lane: taking the lane inside
// capture_refused would reverse engine_dispatch's control-lane -> mailbox order.
std::atomic<bool> g_resident_mode_active{false};
static_assert(std::is_same<decltype(g_resident_mode_active), std::atomic<bool>>::value,
              "resident mode publication must stay atomic for the step-thread refusal read");
bool g_resident_mode_requested = false;

ResidentProbeContext g_resident_context = {};

// Android g_manager_traces: one probe-owned trace registration per manager.
struct ResidentManagerTrace {
  void *manager = nullptr;
};
ResidentManagerTrace g_manager_traces[kResidentMaxSlots] = {};
pthread_mutex_t g_trace_mutex = PTHREAD_MUTEX_INITIALIZER;

// Android send_all()/send_control_response()/send_control_error(). The iOS
// server frames every response with a trailing newline; keep that framing so
// the batch verbs (which write raw binary) remain distinguishable.
bool resident_send_all(int socket_fd, const char *data, std::size_t size) {
  std::size_t sent = 0;
  while (sent < size) {
    const ssize_t written = ::send(socket_fd, data + sent, size - sent, 0);
    if (written > 0) {
      sent += static_cast<std::size_t>(written);
      continue;
    }
    if (written < 0 && errno == EINTR) {
      continue;
    }
    return false;
  }
  return true;
}

void resident_send_control_response(int socket_fd, const char *response) {
  if (response == nullptr) {
    return;
  }
  (void)resident_send_all(socket_fd, response, std::strlen(response));
  (void)resident_send_all(socket_fd, "\n", 1);
}

void resident_send_control_error(int socket_fd, const char *error) {
  char response[512] = {};
  std::size_t used = 0;
  crprobe::JsonWriter writer(response, sizeof(response), used);
  writer.begin_object();
  writer.field("ok", false);
  writer.field("error", error != nullptr ? error : "resident error");
  writer.end_object();
  resident_send_control_response(socket_fd, writer.good() ? response : "{\"ok\":false,\"error\":\"resident error\"}");
}

bool resident_host_ready(const ResidentHostOps &host) {
  return host.create_manager != nullptr && host.destroy_manager != nullptr &&
         host.release_replay_root != nullptr && host.bind_context != nullptr && host.unbind_context != nullptr &&
         host.manager_tick != nullptr && host.step != nullptr && host.build_observation != nullptr &&
         host.inject_command != nullptr && host.parse_json_text != nullptr && host.lookup_json_member != nullptr &&
         host.inspect_pointer_array != nullptr && host.release_json_object != nullptr &&
         host.validate_empty_match_streams != nullptr && host.prewarm_location_tilemap != nullptr;
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

bool resident_slot_id_valid(std::int32_t slot_id) {
  return slot_id >= 0 && static_cast<std::size_t>(slot_id) < kResidentMaxSlots;
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

void resident_save_bound_slot() {
  if (!resident_slot_id_valid(g_resident_bound_slot)) {
    return;
  }
  ResidentMatchSlot &slot = g_resident_slots[g_resident_bound_slot];
  if (!slot.occupied || slot.manager != g_resident_context.controlled_manager) {
    return;
  }
  slot.generation = g_resident_context.generation;
  slot.state_epoch = g_resident_context.state_epoch;
  slot.config_revision = g_resident_context.config_processed_sequence;
  slot.completed_steps = g_resident_context.completed_steps;
  slot.tick = g_resident_context.last_controlled_tick;
  slot.last_loaded_queue_count = g_resident_context.last_loaded_queue_count;
  // Android :62 stores the global g_last_loaded_queue_count; the published
  // value stays the bound slot's value so status sees the same owner.
  if (const ResidentHostOps &queue_host = resident_host(); queue_host.publish_loaded_queue_count != nullptr) {
    queue_host.publish_loaded_queue_count(slot.last_loaded_queue_count);
  }
  slot.ended = g_resident_context.control_ended;
  resident_publish_control_ended(g_resident_context.control_ended);
  if (slot.telemetry_ready && slot.tick >= 0) {
    const ResidentHostOps &host = resident_host();
    if (host.copy_tower_troop_runtimes != nullptr) {
      slot.tower_troop_runtime_count =
          host.copy_tower_troop_runtimes(slot.generation, slot.state_epoch, slot.tick, slot.tower_troop_runtimes,
                                         kMaxStoredTowerTroopRuntimes);
    } else {
      slot.tower_troop_runtime_count = 0;
    }
  }
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

void resident_clear_probe_context() {
  g_resident_context.controlled_manager = nullptr;

  g_resident_context.completed_steps = 0;
  g_resident_context.last_controlled_tick = -1;
  g_resident_context.control_ended = false;
  resident_publish_control_ended(false);
  g_resident_context.last_loaded_queue_count = -1;
  // Android :79 clears g_last_loaded_queue_count with the rest of the probe
  // context. The published status value must follow the same owner.
  if (const ResidentHostOps &queue_host = resident_host(); queue_host.publish_loaded_queue_count != nullptr) {
    queue_host.publish_loaded_queue_count(-1);
  }
  // Android :91-94 also clears the live stored-snapshot table and resets
  // g_next_snapshot_handle to 1. That table is the bridge's, so the host
  // unbind below performs the real clear (probe_resident_host.inc).

  const ResidentHostOps &host = resident_host();
  if (host.unbind_context != nullptr) {
    host.unbind_context();
  }
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

bool resident_bind_slot(std::int32_t slot_id, bool reset_telemetry = true) {
  if (!resident_slot_id_valid(slot_id)) {
    return false;
  }
  ResidentMatchSlot &slot = g_resident_slots[slot_id];
  if (!slot.occupied || slot.manager == nullptr) {
    return false;
  }
  if (g_resident_bound_slot == slot_id && g_resident_context.controlled_manager == slot.manager) {
    return true;
  }

  resident_save_bound_slot();
  resident_clear_probe_context();
  g_resident_bound_slot = slot_id;
  ++g_resident_switch_count;

  g_resident_context.controlled_manager = slot.manager;
  g_resident_context.generation = slot.generation;
  g_resident_context.state_epoch = slot.state_epoch;
  g_resident_context.config_processed_sequence = slot.config_revision;
  g_resident_context.completed_steps = slot.completed_steps;
  g_resident_context.last_controlled_tick = slot.tick;
  g_resident_context.last_loaded_queue_count = slot.last_loaded_queue_count;
  // Android :120 restores the slot's saved count into the process global.
  if (const ResidentHostOps &queue_host = resident_host(); queue_host.publish_loaded_queue_count != nullptr) {
    queue_host.publish_loaded_queue_count(g_resident_context.last_loaded_queue_count);
  }
  g_resident_context.control_ended = slot.ended;
  resident_publish_control_ended(g_resident_context.control_ended);

  const ResidentHostOps &host = resident_host();
  if (reset_telemetry) {
    if (host.bind_context != nullptr) {
      host.bind_context(slot.manager, slot.generation, slot.state_epoch, slot.tick, slot.config_revision, true,
                        slot.tower_troop_runtimes, slot.tower_troop_runtime_count);
    }
    // Runtime hook rings are process-local. They become attributable to this
    // slot only after this newly bound epoch executes a native step.
    slot.telemetry_ready = false;
  } else if (host.bind_context != nullptr) {
    host.bind_context(slot.manager, slot.generation, slot.state_epoch, slot.tick, slot.config_revision, false,
                      slot.tower_troop_runtimes, slot.tower_troop_runtime_count);
  }
  return true;
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

void resident_remove_trace(void *manager) {
  pthread_mutex_lock(&g_trace_mutex);
  for (auto &trace : g_manager_traces) {
    if (trace.manager == manager) {
      trace = {};
      break;
    }
  }
  pthread_mutex_unlock(&g_trace_mutex);
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

void resident_destroy_slot(std::int32_t slot_id) {
  if (!resident_slot_id_valid(slot_id)) {
    return;
  }
  ResidentMatchSlot &slot = g_resident_slots[slot_id];
  if (!slot.occupied) {
    return;
  }
  if (g_resident_bound_slot != slot_id) {
    resident_bind_slot(slot_id);
  }
  const ResidentHostOps &host = resident_host();
  if (host.clear_scheduled != nullptr) {
    host.clear_scheduled(slot.manager);
  }
  if (host.release_snapshots != nullptr) {
    host.release_snapshots();
  }
  if (host.end_epochs != nullptr) {
    host.end_epochs(slot.manager);
  }
  resident_remove_trace(slot.manager);
  if (slot.manager != nullptr) {
    CRPROBE_LOGI("resident slot %d destroying manager=%p", slot_id, slot.manager);
    if (host.destroy_manager != nullptr) {
      host.destroy_manager(slot.manager);
    }
  }
  if (slot.replay_root != nullptr && host.release_replay_root != nullptr) {
    host.release_replay_root(slot.replay_root);
  }
  slot = ResidentMatchSlot{};
  resident_clear_probe_context();
  g_resident_bound_slot = -1;
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

bool resident_start_mode(char *response, std::size_t response_size) {
  const ResidentHostOps &host = resident_host();
  if (host.semantic_headless_mode == nullptr || !host.semantic_headless_mode()) {
    std::snprintf(response, response_size,
                  "{\"ok\":false,\"error\":\"resident mode requires semantic headless mode\"}");
    return false;
  }
  if (!g_resident_mode_active.load(std::memory_order_acquire)) {
    g_resident_mode_requested = true;
    if (host.stop_native_worker != nullptr) {
      host.stop_native_worker();
    }
    if (host.current_identity != nullptr) {
      std::uint64_t generation = 0;
      std::uint64_t state_epoch = 0;
      if (host.current_identity(&generation, &state_epoch)) {
        if (generation > g_resident_generation_frontier) {
          g_resident_generation_frontier = generation;
        }
        if (state_epoch > g_resident_state_epoch_frontier) {
          g_resident_state_epoch_frontier = state_epoch;
        }
      }
    }
    resident_clear_probe_context();
    g_resident_mode_active.store(true, std::memory_order_release);
    g_resident_bound_slot = -1;
    CRPROBE_LOGI("resident multi-match mode activated");
  }
  return true;
}

// ---------------------------------------------------------------------------

//
// cr_replay_probe.cpp:1463-1481 for the location scan and :1604-1648 for the
// engine-backed empty-stream validation; the engine primitives are host ops so
// the parsed root handed to loadReplay is the same object the validator saw.
// ---------------------------------------------------------------------------


bool resident_parse_replay(const char *replay_json, void **replay_root_out, std::int32_t *location_id_out,
                           std::int32_t *stage_out) {
  if (replay_root_out == nullptr || location_id_out == nullptr || stage_out == nullptr) {
    return false;
  }
  *replay_root_out = nullptr;
  *location_id_out = 0;
  *stage_out = replay_json == nullptr || replay_json[0] == '\0' ? 0 : 1;
  const ResidentHostOps &host = resident_host();
  // Android resident_multimatch.inc:216 calls cr_replay_probe.cpp:1598-1616
  // extract_location_id directly; use the one bridge body, not a copy.
  if (replay_json == nullptr || replay_json[0] != '{' ||
      !crprobe::probe_extract_location_id(replay_json, location_id_out) ||
      host.validate_empty_match_streams == nullptr || !host.validate_empty_match_streams(replay_json)) {
    return false;
  }
  if (host.parse_json_text == nullptr || host.lookup_json_member == nullptr ||
      host.inspect_pointer_array == nullptr || host.release_json_object == nullptr) {
    return false;
  }
  void *root = host.parse_json_text(replay_json);
  if (root == nullptr) {
    return false;
  }
  *stage_out = 2;
  void *battle = host.lookup_json_member(root, "battle");
  if (battle == nullptr) {
    host.release_json_object(root);
    return false;
  }
  *stage_out = 3;
  void *commands = host.lookup_json_member(root, "cmd");
  void *events = host.lookup_json_member(root, "evt");
  std::int32_t command_count = -1;
  std::int32_t event_count = -1;
  if (!host.inspect_pointer_array(commands, &command_count) || !host.inspect_pointer_array(events, &event_count) ||
      command_count != 0 || event_count != 0) {
    host.release_json_object(root);
    return false;
  }
  *stage_out = 6;
  *replay_root_out = root;
  return true;
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

bool resident_construct_slot(std::int32_t slot_id, const char *replay_json, char *response,
                             std::size_t response_size) {
  if (!resident_slot_id_valid(slot_id) || replay_json == nullptr) {
    return false;
  }
  const std::size_t replay_size = std::strlen(replay_json);
  if (replay_size < 2 || replay_size >= kMaxReplayConfigBytes) {
    std::snprintf(
        response, response_size,
        "{\"ok\":false,\"envId\":%d,\"error\":\"configuration must be one compact JSON object under 64 KiB\"}",
        slot_id);
    return false;
  }

  void *replay_root = nullptr;
  std::int32_t location_id = 0;
  std::int32_t stage = 0;
  if (!resident_parse_replay(replay_json, &replay_root, &location_id, &stage)) {
    std::snprintf(response, response_size,
                  "{\"ok\":false,\"envId\":%d,\"stage\":%d,\"error\":\"resident configuration was rejected\"}", slot_id,
                  stage);
    return false;
  }

  if (g_resident_slots[slot_id].occupied) {
    resident_destroy_slot(slot_id);
  }
  resident_save_bound_slot();
  resident_clear_probe_context();
  g_resident_bound_slot = slot_id;

  const ResidentHostOps &host = resident_host();
  if (!resident_host_ready(host)) {
    if (replay_root != nullptr && host.release_replay_root != nullptr) {
      host.release_replay_root(replay_root);
    }
    g_resident_bound_slot = -1;
    std::snprintf(response, response_size,
                  "{\"ok\":false,\"envId\":%d,\"error\":\"resident host is not installed\"}", slot_id);
    return false;
  }

  // Android resident_multimatch.inc:275-283: prewarm the parsed location's
  // tilemap with the GameState context before the manager allocation. A
  // failed prewarm releases the root and binds no slot; the stock manager is
  // never constructed on an unwarmed table.
  if (!host.prewarm_location_tilemap(location_id)) {
    if (replay_root != nullptr && host.release_replay_root != nullptr) {
      host.release_replay_root(replay_root);
    }
    g_resident_bound_slot = -1;
    std::snprintf(response, response_size,
                  "{\"ok\":false,\"envId\":%d,\"error\":\"could not prepare native tilemap\"}", slot_id);
    return false;
  }

  ResidentCreateRequest request{};
  request.slot_id = slot_id;
  request.replay_json = replay_json;
  request.replay_root = replay_root;
  request.generation_seed = g_resident_generation_frontier;
  request.state_epoch_seed = g_resident_state_epoch_frontier;
  request.location_id = location_id;

  ResidentCreateResult created{};
  if (!host.create_manager(request, &created) || !created.ok || created.manager == nullptr) {
    if (replay_root != nullptr && host.release_replay_root != nullptr) {
      host.release_replay_root(replay_root);
    }
    g_resident_bound_slot = -1;
    std::snprintf(response, response_size, "{\"ok\":false,\"envId\":%d,\"error\":\"%s\"}", slot_id,
                  created.error[0] != '\0' ? created.error : "could not prepare native manager");
    return false;
  }

  if (!created.loaded_fresh) {
    if (host.end_epochs != nullptr) {
      host.end_epochs(created.manager);
    }
    host.destroy_manager(created.manager);
    void *failed_root = created.replay_root != nullptr ? created.replay_root : replay_root;
    if (failed_root != nullptr && host.release_replay_root != nullptr) {
      host.release_replay_root(failed_root);
    }
    resident_clear_probe_context();
    g_resident_bound_slot = -1;
    std::snprintf(response, response_size,
                  "{\"ok\":false,\"envId\":%d,\"error\":\"native manager did not load a fresh empty-stream match\"}",
                  slot_id);
    return false;
  }

  if (created.generation > g_resident_generation_frontier) {
    g_resident_generation_frontier = created.generation;
  }
  if (created.state_epoch > g_resident_state_epoch_frontier) {
    g_resident_state_epoch_frontier = created.state_epoch;
  }

  ResidentMatchSlot &slot = g_resident_slots[slot_id];
  slot.occupied = true;
  slot.manager = created.manager;
  slot.replay_root = created.replay_root != nullptr ? created.replay_root : replay_root;
  std::memcpy(slot.replay_json, replay_json, replay_size + 1);
  slot.generation = created.generation;
  slot.state_epoch = created.state_epoch;
  slot.config_revision = created.generation;
  slot.completed_steps = 0;
  slot.tick = created.tick;
  slot.last_loaded_queue_count = created.last_loaded_queue_count;
  slot.stagnant_steps = 0;
  slot.ended = false;
  slot.telemetry_ready = true;
  slot.tower_troop_runtime_count = 0;

  // Mirror the Android post-load probe globals so the first bind/observe of
  // this slot sees the same identity the load hook just produced.
  g_resident_context.controlled_manager = slot.manager;
  g_resident_context.generation = slot.generation;
  g_resident_context.state_epoch = slot.state_epoch;
  g_resident_context.config_processed_sequence = slot.config_revision;
  g_resident_context.completed_steps = 0;
  g_resident_context.last_controlled_tick = slot.tick;
  g_resident_context.last_loaded_queue_count = slot.last_loaded_queue_count;
  if (const ResidentHostOps &queue_host = resident_host(); queue_host.publish_loaded_queue_count != nullptr) {
    queue_host.publish_loaded_queue_count(g_resident_context.last_loaded_queue_count);
  }
  g_resident_context.control_ended = false;
  resident_save_bound_slot();
  std::snprintf(response, response_size,
                "{\"ok\":true,\"mode\":\"resident-headless\",\"envId\":%d,"
                "\"generation\":%llu,\"stateEpoch\":%llu,\"tick\":%d,\"ready\":true}",
                slot_id, static_cast<unsigned long long>(slot.generation),
                static_cast<unsigned long long>(slot.state_epoch), slot.tick);
  return true;
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

bool resident_step_bound(ResidentMatchSlot &slot, std::uint64_t requested_steps) {
  if (slot.manager == nullptr || requested_steps == 0 || requested_steps > 1000000ULL) {
    return false;
  }
  const ResidentHostOps &host = resident_host();
  if (host.step == nullptr || host.manager_tick == nullptr) {
    return false;
  }

  // Android resident_multimatch.inc:349-377 runs this whole loop on the one
  // control thread; no other advancing lane can interleave a step. The port
  // has an extra free-run lane and the headless worker, and both take the
  // engine-execution guard for their stock steps. Hold the same guard across
  // the loop so a resident command sees the reference's uninterrupted step
  // sequence (same manager, same owner). The guard is released between
  // separate commands, exactly like the control thread returns between them.
  crprobe::EngineExecGuard engine_guard;

  for (std::uint64_t index = 0; index < requested_steps && !g_resident_context.control_ended; ++index) {
    const std::int32_t before = host.manager_tick(slot.manager);
    if (host.process_scheduled != nullptr) {
      host.process_scheduled(slot.manager);
    }
    host.step(slot.manager);
    const std::int32_t after = host.manager_tick(slot.manager);
    ++g_resident_context.completed_steps;
    ++g_resident_total_steps;
    g_resident_context.last_controlled_tick = after;
    if (after == before) {
      ++slot.stagnant_steps;
    } else {
      slot.stagnant_steps = 0;
    }
    const bool finalized = host.battle_finalized != nullptr && host.battle_finalized(slot.manager);
    if (finalized || slot.stagnant_steps >= 4) {
      g_resident_context.control_ended = true;
    }
  }

  slot.telemetry_ready = true;
  resident_save_bound_slot();
  return true;
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

bool resident_send_observation(int socket_fd, std::int32_t slot_id, const char *kind) {
  if (!resident_bind_slot(slot_id)) {
    resident_send_control_error(socket_fd, "resident env is not configured");
    return false;
  }
  if (std::strcmp(kind, "observe") != 0 && !g_resident_slots[slot_id].telemetry_ready) {
    resident_send_control_error(socket_fd, "resident rich telemetry requires at least one step after this env is rebound");
    return false;
  }
  const std::size_t response_size =
      std::strcmp(kind, "observe") == 0 ? kOrdinaryObservationResponseBytes : kFullObservationResponseBytes;
  std::unique_ptr<char[]> response(new (std::nothrow) char[response_size]());
  if (response == nullptr) {
    resident_send_control_error(socket_fd, "could not allocate resident observation response");
    return false;
  }
  const ResidentHostOps &host = resident_host();
  bool succeeded = false;
  if (host.build_observation == nullptr) {
    succeeded = false;
  } else {
    succeeded = host.build_observation(g_resident_context.controlled_manager, g_resident_context.generation, kind,
                                       response.get(), response_size);
  }
  if (!succeeded && response[0] == '\0') {
    std::snprintf(response.get(), response_size,
                  "{\"ok\":false,\"envId\":%d,\"error\":\"failed to encode resident observation\"}", slot_id);
  }
  resident_send_control_response(socket_fd, response.get());
  return succeeded;
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

bool resident_send_step_observation(int socket_fd, std::int32_t slot_id, std::uint64_t steps) {
  if (!resident_bind_slot(slot_id) || steps == 0 || steps > 1000000ULL) {
    resident_send_control_error(socket_fd, "resident step requires a configured env and 1..1000000 ticks");
    return false;
  }
  ResidentMatchSlot &slot = g_resident_slots[slot_id];
  if (!resident_step_bound(slot, steps)) {
    resident_send_control_error(socket_fd, "resident native step failed");
    return false;
  }
  return resident_send_observation(socket_fd, slot_id, "observe");
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

void resident_send_status(int socket_fd) {
  char response[kControlResponseBytes] = {};
  std::size_t used = 0;
  std::size_t occupied = 0;
  for (const auto &slot : g_resident_slots) {
    occupied += slot.occupied;
  }
  crprobe::JsonWriter writer(response, sizeof(response), used);
  writer.begin_object();
  writer.field("ok", true);
  writer.field("mode", "resident-headless");
  writer.field("capacity", kResidentMaxSlots);
  writer.field("occupied", occupied);
  writer.field("boundEnvId", g_resident_bound_slot);
  writer.field("switches", g_resident_switch_count);
  writer.field("totalSteps", g_resident_total_steps);
  writer.begin_array("slots");
  for (std::size_t index = 0; index < kResidentMaxSlots; ++index) {
    const auto &slot = g_resident_slots[index];
    if (!slot.occupied) {
      continue;
    }
    writer.element_object();
    writer.field("envId", index);
    writer.append(",\"manager\":\"%p\"", slot.manager);
    writer.field("generation", slot.generation);
    writer.field("stateEpoch", slot.state_epoch);
    writer.field("steps", slot.completed_steps);
    writer.field("tick", slot.tick);
    writer.field("ended", slot.ended);
    writer.field("telemetryReady", slot.telemetry_ready);
    writer.end_object();
  }
  writer.end_array();
  writer.end_object();
  resident_send_control_response(socket_fd, writer.good() ? response
                                                           : "{\"ok\":false,\"error\":\"resident status encoding failed\"}");
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

bool handle_resident_env_command(int socket_fd, std::int32_t slot_id, const char *command) {
  char response[kControlResponseBytes] = {};
  if (!resident_slot_id_valid(slot_id)) {
    resident_send_control_error(socket_fd, "env id must be in 0..15");
    return true;
  }
  if (std::strncmp(command, "configure ", 10) == 0) {
    if (!resident_start_mode(response, sizeof(response))) {
      resident_send_control_response(socket_fd, response);
      return true;
    }
    resident_construct_slot(slot_id, command + 10, response, sizeof(response));
    resident_send_control_response(socket_fd, response);
    return true;
  }
  if (!g_resident_mode_active.load(std::memory_order_acquire)) {
    resident_send_control_error(socket_fd, "resident mode is not active; configure an env first");
    return true;
  }
  if (std::strcmp(command, "status") == 0) {
    if (!resident_bind_slot(slot_id)) {
      resident_send_control_error(socket_fd, "resident env is not configured");
      return true;
    }
    ResidentMatchSlot &slot = g_resident_slots[slot_id];
    std::snprintf(response, sizeof(response),
                  "{\"ok\":true,\"mode\":\"resident-headless\",\"envId\":%d,"
                  "\"ready\":true,\"coldReady\":true,\"generation\":%llu,"
                  "\"stateEpoch\":%llu,\"steps\":%llu,\"tick\":%d,\"ended\":%s}",
                  slot_id, static_cast<unsigned long long>(slot.generation),
                  static_cast<unsigned long long>(slot.state_epoch),
                  static_cast<unsigned long long>(slot.completed_steps), slot.tick, slot.ended ? "true" : "false");
    resident_send_control_response(socket_fd, response);
    return true;
  }
  if (std::strcmp(command, "observe") == 0 || std::strcmp(command, "observe-rich") == 0 ||
      std::strcmp(command, "observe-atomic") == 0) {
    resident_send_observation(socket_fd, slot_id, command);
    return true;
  }
  if (std::strcmp(command, "reset") == 0) {
    if (!g_resident_slots[slot_id].occupied) {
      resident_send_control_error(socket_fd, "resident env is not configured");
      return true;
    }
    char replay_json[kMaxReplayConfigBytes] = {};
    std::memcpy(replay_json, g_resident_slots[slot_id].replay_json, sizeof(replay_json));
    resident_construct_slot(slot_id, replay_json, response, sizeof(response));
    resident_send_control_response(socket_fd, response);
    return true;
  }
  if (std::strcmp(command, "close") == 0) {
    const bool existed = g_resident_slots[slot_id].occupied;
    resident_destroy_slot(slot_id);
    std::snprintf(response, sizeof(response), "{\"ok\":true,\"envId\":%d,\"closed\":%s}", slot_id,
                  existed ? "true" : "false");
    resident_send_control_response(socket_fd, response);
    return true;
  }

  unsigned long long requested_steps = 0;
  char trailing = '\0';
  if (std::sscanf(command, "step %llu %c", &requested_steps, &trailing) == 1) {
    resident_send_step_observation(socket_fd, slot_id, static_cast<std::uint64_t>(requested_steps));
    return true;
  }
  if (std::strncmp(command, "inject ", 7) == 0) {
    const ResidentHostOps &host = resident_host();
    if (!resident_bind_slot(slot_id) ||
        !host.inject_command(g_resident_slots[slot_id].manager, command + 7)) {
      resident_send_control_error(socket_fd, "resident command injection failed");
      return true;
    }
    std::snprintf(response, sizeof(response),
                  "{\"ok\":true,\"mode\":\"resident-headless\",\"envId\":%d,"
                  "\"tick\":%d,\"injected\":true}",
                  slot_id, g_resident_context.last_controlled_tick);
    resident_send_control_response(socket_fd, response);
    return true;
  }
  if (std::strncmp(command, "deploy ", 7) == 0) {
    unsigned long long player_id = 0;
    unsigned int card_id = 0;
    unsigned int card_parameter = 0;
    int position_x = 0;
    int position_y = 0;
    int delay = 2;
    const int fields = std::sscanf(command, "deploy %llu %u %u %d %d %d", &player_id, &card_id, &card_parameter,
                                   &position_x, &position_y, &delay);
    if ((fields != 5 && fields != 6) || delay < 1 || !resident_bind_slot(slot_id)) {
      resident_send_control_error(socket_fd, "invalid resident deploy command");
      return true;
    }
    ResidentDeployRequest action = {};
    action.player_id = static_cast<std::uint64_t>(player_id);
    action.card_id = static_cast<std::uint32_t>(card_id);
    action.card_parameter = static_cast<std::uint32_t>(card_parameter);
    action.position_x = position_x;
    action.position_y = position_y;
    char command_json[768] = {};
    const ResidentHostOps &host = resident_host();
    const bool succeeded =
        host.format_deploy != nullptr &&
        host.format_deploy(action, g_resident_context.last_controlled_tick + delay, command_json,
                           sizeof(command_json)) &&
        host.inject_command(g_resident_slots[slot_id].manager, command_json);
    std::snprintf(response, sizeof(response), "{\"ok\":%s,\"mode\":\"resident-headless\",\"envId\":%d,\"injected\":%s}",
                  succeeded ? "true" : "false", slot_id, succeeded ? "true" : "false");
    resident_send_control_response(socket_fd, response);
    return true;
  }
  if (std::strncmp(command, "activate-ability ", 17) == 0) {
    std::int32_t owner = -1;
    std::int32_t object_index = -1;
    std::int32_t secondary_index = -1;
    std::int32_t delay = 1;
    int consumed = 0;
    int fields = std::sscanf(command + 17, "%d %d %d %d%n", &owner, &object_index, &secondary_index, &delay, &consumed);
    if (fields == 3) {
      consumed = 0;
      fields = std::sscanf(command + 17, "%d %d %d%n", &owner, &object_index, &secondary_index, &consumed);
      delay = 1;
    }
    if ((fields != 3 && fields != 4) || consumed <= 0 || delay < 1 || delay > 65535 || !resident_bind_slot(slot_id)) {
      resident_send_control_error(socket_fd, "invalid resident ability request");
      return true;
    }
    const ResidentHostOps &host = resident_host();
    ResidentAbilityRequest request = {};
    char command_json[384] = {};
    const bool succeeded =
        host.resolve_ability != nullptr && host.format_ability != nullptr &&
        host.resolve_ability(g_resident_slots[slot_id].manager, owner, object_index, secondary_index, &request) &&
        host.format_ability(request, g_resident_context.last_controlled_tick + delay - 2, command_json,
                            sizeof(command_json)) &&
        host.inject_command(g_resident_slots[slot_id].manager, command_json);
    std::snprintf(response, sizeof(response),
                  "{\"ok\":%s,\"mode\":\"resident-headless\",\"envId\":%d,"
                  "\"tick\":%d,\"executeTick\":%d,\"injected\":%s}",
                  succeeded ? "true" : "false", slot_id, g_resident_context.last_controlled_tick,
                  g_resident_context.last_controlled_tick + delay, succeeded ? "true" : "false");
    resident_send_control_response(socket_fd, response);
    return true;
  }

  const ResidentHostOps &host = resident_host();
  if (host.is_replay_schedule_command != nullptr && host.is_replay_schedule_command(command)) {
    if (!resident_bind_slot(slot_id)) {
      resident_send_control_error(socket_fd, "resident env is not configured");
      return true;
    }
    if (host.replay_schedule != nullptr && host.replay_schedule(command, response, sizeof(response))) {
      resident_send_control_response(socket_fd, response);
    } else {
      resident_send_control_error(socket_fd, "resident replay schedule command failed");
    }
    return true;
  }

  resident_send_control_error(socket_fd,
                              "resident commands: configure, status, observe, observe-rich, observe-atomic, reset, "
                              "close, step, deploy, inject, activate-ability, replay-schedule-card, "
                              "replay-schedule-ability, replay-schedule-status, replay-schedule-clear");
  return true;
}

// ---------------------------------------------------------------------------
// Multi-status / multi-stop / resident gate (cr_replay_probe.cpp:6432-6467).

// ---------------------------------------------------------------------------

void resident_send_multi_status(int socket_fd) {
  if (!g_resident_mode_active.load(std::memory_order_acquire)) {
    resident_send_control_response(socket_fd,
                                   "{\"ok\":true,\"mode\":\"legacy-headless\",\"capacity\":16,"
                                   "\"occupied\":0,\"active\":false,\"slots\":[]}");
    return;
  }
  resident_save_bound_slot();
  resident_send_status(socket_fd);
}

void resident_stop_mode(int socket_fd) {
  if (g_resident_mode_active.load(std::memory_order_acquire)) {
    for (std::size_t index = 0; index < kResidentMaxSlots; ++index) {
      resident_destroy_slot(static_cast<std::int32_t>(index));
    }
    g_resident_mode_active.store(false, std::memory_order_release);
    g_resident_mode_requested = false;
    g_resident_bound_slot = -1;
    // Resident slots use per-slot configuration revisions. Do not leak those
    // values back into the legacy singleton mailbox.
    const ResidentHostOps &host = resident_host();
    if (host.reset_singleton_mailbox != nullptr) {
      host.reset_singleton_mailbox();
    }
  }
  resident_send_control_response(socket_fd, "{\"ok\":true,\"mode\":\"legacy-headless\",\"active\":false}");
}

bool resident_reject_unprefixed(int socket_fd, const char *command) {
  if (command == nullptr || !g_resident_mode_active.load(std::memory_order_acquire)) {
    return false;
  }
  const ResidentHostOps &host = resident_host();
  const bool schedule = host.is_replay_schedule_command != nullptr && host.is_replay_schedule_command(command);
  if (std::strncmp(command, "configure ", 10) == 0 || std::strcmp(command, "reset") == 0 ||
      std::strncmp(command, "step ", 5) == 0 || std::strncmp(command, "play ", 5) == 0 ||
      std::strncmp(command, "transition ", 11) == 0 || std::strncmp(command, "inject ", 7) == 0 ||
      std::strcmp(command, "observe") == 0 || std::strcmp(command, "observe-rich") == 0 ||
      std::strcmp(command, "observe-atomic") == 0 || schedule) {
    resident_send_control_error(socket_fd, "resident mode requires env ID command prefixes");
    return true;
  }
  return false;
}

bool resident_mode_active() { return g_resident_mode_active.load(std::memory_order_acquire); }

// ---------------------------------------------------------------------------
// Batch wire format constants (Android resident_multimatch.inc:615-650)
// ---------------------------------------------------------------------------

constexpr std::uint16_t kResidentBatchVersion = 1;
constexpr std::size_t kResidentBatchHandshakeBytes = 12;
constexpr std::size_t kResidentBatchHeaderBytes = 20;
constexpr std::size_t kResidentBatchRequestEntryBytes = 8;
constexpr std::size_t kResidentBatchResponseEntryBytes = 12;
constexpr std::size_t kResidentBatchActionBytes = 20;
constexpr std::size_t kResidentBatchReceiptBytes = 40;
constexpr char kResidentBatchHandshakeMagic[4] = {'C', 'R', 'B', 'H'};
constexpr char kResidentBatchRequestMagic[4] = {'C', 'R', 'B', 'Q'};
constexpr char kResidentBatchResponseMagic[4] = {'C', 'R', 'B', 'S'};
constexpr std::uint8_t kResidentBatchActionPlay = 1;
constexpr std::uint8_t kResidentBatchActionAbility = 2;

struct ResidentBatchAction {
  std::uint8_t kind = 0;
  std::uint8_t owner = 0;
  std::uint16_t execute_offset = 0;
  std::int32_t argument0 = 0;
  std::int32_t argument1 = 0;
  std::int32_t argument2 = 0;
};

struct ResidentBatchReceipt {
  std::uint8_t kind = 0;
  std::uint8_t owner = 0;
  std::uint16_t action_index = 0;
  std::uint16_t status = 0;
  std::int32_t execute_tick = -1;
  std::uint32_t card_id = 0;
  std::uint32_t card_parameter = 0;
  std::int32_t deck_slot = -1;
  std::int32_t cost = -1;
  std::int32_t form_code = -1;
  std::int32_t argument0 = 0;
  std::int32_t argument1 = 0;
};

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

template <typename T> void resident_write_le(std::uint8_t *destination, T value) {
  using Unsigned = typename std::make_unsigned<T>::type;
  const auto bits = static_cast<Unsigned>(value);
  for (std::size_t i = 0; i < sizeof(T); ++i) {
    destination[i] = static_cast<std::uint8_t>(bits >> (i * 8));
  }
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

template <typename T> T resident_read_le(const std::uint8_t *source) {
  using Unsigned = typename std::make_unsigned<T>::type;
  Unsigned bits = 0;
  for (std::size_t i = 0; i < sizeof(T); ++i) {
    bits |= static_cast<Unsigned>(source[i]) << (i * 8);
  }
  return static_cast<T>(bits);
}

// ---------------------------------------------------------------------------
// CRTF training capture (Android :669-765)
// ---------------------------------------------------------------------------

constexpr char kResidentTrainingCaptureMagic[4] = {'C', 'R', 'T', 'F'};
constexpr std::uint16_t kResidentTrainingCaptureVersion = 4;
// Chaotic late-game states can retain enough combat/phase ring entries to
// exceed 512 KiB even though ordinary training frames are only a few KiB.
// This is scratch capacity only: the batch channel still sends writer.used.
constexpr std::size_t kResidentTrainingCaptureBytes = 4 * 1024 * 1024;
constexpr std::int32_t kResidentTrainingNoneI32 = INT32_MIN;

// Android CombatEntityFact (combat_event_telemetry.inc).
struct CombatEntityFact {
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

struct ResidentTrainingWriter {
  std::uint8_t *data = nullptr;
  std::size_t capacity = 0;
  std::size_t used = 0;
  bool valid = true;

  
  bool reserve(std::size_t size) {
    if (!valid || used > capacity || size > capacity - used) {
      valid = false;
    }
    return valid;
  }

  
  bool bytes(const void *source, std::size_t size) {
    if (source == nullptr || !reserve(size)) {
      return valid = false;
    }
    std::memcpy(data + used, source, size);
    used += size;
    return true;
  }

  
  template <typename T> bool integer(T value) {
    static_assert(std::is_integral<T>::value, "wire fields must be integers");
    if (!reserve(sizeof(T))) {
      return false;
    }
    resident_write_le<T>(data + used, value);
    used += sizeof(T);
    return true;
  }

  
  template <typename T> bool values(std::initializer_list<T> fields) {
    for (const T value : fields) {
      integer(value);
    }
    return valid;
  }

  
  bool u8(std::uint8_t value) { return integer(value); }
  bool u16(std::uint16_t value) { return integer(value); }
  bool u32(std::uint32_t value) { return integer(value); }
  bool i32(std::int32_t value) { return integer(value); }
  bool u64(std::uint64_t value) { return integer(value); }
};

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

std::uint32_t resident_training_flags(std::initializer_list<bool> fields) {
  std::uint32_t flags = 0;
  std::uint32_t bit = 1;
  for (const bool set : fields) {
    if (set) {
      flags |= bit;
    }
    bit <<= 1;
  }
  return flags;
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

std::int32_t resident_training_reference_slot(const NativeEntityReferenceView &reference,
                                              std::int32_t object_limit) {
  if (!reference.validated || !reference.has_value) {
    return -1;
  }
  return reference.slot >= 0 && reference.slot < object_limit ? reference.slot : -2;
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

std::int32_t resident_training_native_id_slot(std::uint32_t native_object_id, void *const *objects,
                                              std::int32_t object_limit) {
  if (native_object_id == 0 || objects == nullptr || object_limit < 0) {
    return -1;
  }
  const ResidentHostOps &host = resident_host();
  if (host.read_native_entity_identity == nullptr) {
    return -2;
  }
  for (std::int32_t slot = 0; slot < object_limit; ++slot) {
    NativeEntityIdentityView identity;
    if (objects[slot] != nullptr && host.read_native_entity_identity(objects[slot], &identity) &&
        identity.native_object_id == native_object_id) {
      return slot;
    }
  }
  return -2;
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

bool resident_write_training_combat_fact(ResidentTrainingWriter *writer, const CombatEntityFact &fact) {
  if (writer == nullptr || (fact.present && (!fact.validated || fact.native_object_id == 0)) ||
      (!fact.present && fact.visibility_validated)) {
    return false;
  }
  const std::uint32_t flags =
      (fact.validated ? 1U : 0U) | (fact.present ? 2U : 0U) | (fact.visibility_validated ? 4U : 0U);
  return writer->u32(flags) && writer->u32(fact.native_object_id) && writer->i32(fact.owner) &&
         writer->i32(fact.object_index) && writer->i32(fact.secondary_index) && writer->i32(fact.card_id) &&
         writer->i32(fact.object_kind) && writer->i32(fact.position_x) && writer->i32(fact.position_y) &&
         writer->i32(fact.invisible_count);
}

// ---------------------------------------------------------------------------

//
// Byte layout, validation order and every flag bit are the Android ones. The
// native facts arrive through ResidentCaptureSource (pull per record) because
// the iOS probe has no Android reader set; an unreadable record reports
// valid=false and the capture fails closed exactly like an unreadable native
// field on Android.
// ---------------------------------------------------------------------------

bool build_resident_training_capture(std::uint8_t *response, std::size_t response_size,
                                    std::size_t *payload_size) {
  if (response == nullptr || payload_size == nullptr || response_size < 4096 ||
      g_resident_context.controlled_manager == nullptr) {
    return false;
  }
  *payload_size = 0;
  const ResidentHostOps &host = resident_host();
  if (host.begin_capture == nullptr) {
    return false;
  }
  ResidentCaptureSource source{};
  if (!host.begin_capture(g_resident_context.controlled_manager, &source)) {
    return false;
  }
  if (source.header == nullptr || source.player == nullptr || source.object == nullptr ||
      source.combat_event == nullptr || source.combat_tail == nullptr || source.phase_tail == nullptr ||
      source.tower_tail == nullptr) {
    return false;
  }

  ResidentCaptureHeader header{};
  if (!source.header(source.context, &header) || !header.valid) {
    return false;
  }
  const std::int32_t tick = header.tick;
  if (tick < 0 || header.object_limit < 0 || header.object_limit > UINT16_MAX) {
    return false;
  }
  // Android :797-799: ended = battle_result.finalized || g_control_ended.  The
  // controlled terminal is module state (the source header cannot see it), so
  // OR it here exactly as the reference does.
  const bool ended = header.battle_finalized || g_resident_context.control_ended;
  const auto capture_flags =
      static_cast<std::uint16_t>(resident_training_flags({ended, header.battle_finalized, header.truncated}));

  ResidentTrainingWriter writer{
      response,
      response_size,
      0,
      true,
  };

  writer.bytes(kResidentTrainingCaptureMagic, sizeof(kResidentTrainingCaptureMagic));
  writer.values<std::uint16_t>({
      kResidentTrainingCaptureVersion,
      capture_flags,
  });
  writer.values<std::uint64_t>({
      header.generation,
      header.state_epoch,
      header.completed_steps,
  });
  writer.values<std::int32_t>({
      tick,
      header.world_result_raw,
      header.crowns_raw[0],
      header.crowns_raw[1],
      header.queued_commands,
  });
  writer.values<std::uint16_t>({
      static_cast<std::uint16_t>(kPlayerCount),
      static_cast<std::uint16_t>(header.object_limit),
  });

  for (std::int32_t owner = 0; owner < kPlayerCount; ++owner) {
    ResidentCapturePlayer player{};
    if (!source.player(source.context, owner, &player) || !player.valid) {
      return false;
    }
    const std::int32_t raw_hand_count = player.raw_hand_count;
    const std::int32_t cycle_count = player.cycle_count;
    const std::int32_t deck_count = player.deck_count;
    const std::int32_t ability_count = player.ability_runtime_valid ? player.ability_count : 0;
    const std::int32_t evolution_count = player.evolution_runtime_valid ? player.evolution_count : 0;
    if (raw_hand_count < 0 || raw_hand_count > 4 || cycle_count < 0 || cycle_count > 8 || deck_count < 0 ||
        deck_count > 8 || ability_count < 0 || ability_count > 2 || evolution_count < 0 ||
        evolution_count > 8) {
      return false;
    }
    // Android :844-860 counts the non-hole entries for the wire handCount, but
    // its bound is the raw hand vector count (holes included); the dense copy
    // keeps each entry's original vector index for the wire handIndex.
    const std::int32_t hand_count = player.hand_count;
    if (hand_count < 0 || hand_count > 4 || hand_count > raw_hand_count) {
      return false;
    }
    for (std::int32_t hand_index = 0; hand_index < hand_count; ++hand_index) {
      const ResidentCaptureHandCard &card = player.hand[hand_index];
      if (card.deck_slot < 0 || card.source_index < 0 || card.source_index >= raw_hand_count) {
        return false;
      }
    }
    const std::int32_t owner_root_slot = resident_training_reference_slot(player.owner_root, header.object_limit);
    if (player.owner_root.has_value && owner_root_slot < 0) {
      return false;
    }
    const auto player_flags = static_cast<std::uint16_t>(resident_training_flags({
        player.owner_root_valid,
        player.owner_root.has_value,
        player.ability_runtime_valid,
        player.evolution_runtime_valid,
    }));

    writer.values<std::int32_t>({
        owner,
        player.elixir_raw,
        header.crowns_raw[owner],
    });
    writer.values<std::uint32_t>({
        player.account_id_high,
        player.account_id_low,
    });
    writer.u16(player_flags);
    writer.values<std::uint8_t>({
        static_cast<std::uint8_t>(hand_count),
        static_cast<std::uint8_t>(cycle_count),
        static_cast<std::uint8_t>(deck_count),
        static_cast<std::uint8_t>(ability_count),
        static_cast<std::uint8_t>(evolution_count),
        0,
    });
    writer.i32(owner_root_slot);

    for (std::int32_t hand_index = 0; hand_index < hand_count; ++hand_index) {
      const ResidentCaptureHandCard &card = player.hand[hand_index];
      const std::int32_t deck_slot = card.deck_slot;
      writer.values<std::int32_t>({
          card.source_index,
          deck_slot,
          card.card_id,
          card.selection_valid ? card.command_card_id : card.card_id,
      });
      writer.u32(card.selection_valid ? card.card_parameter : UINT32_MAX);
      writer.i32(card.selection_valid ? card.cost : -1);
    }

    for (std::int32_t cycle_index = 0; cycle_index < cycle_count; ++cycle_index) {
      const ResidentCaptureDeckCard &card = player.cycle[cycle_index];
      writer.values<std::int32_t>({
          card.deck_slot,
          card.card_id,
      });
    }
    for (std::int32_t deck_slot = 0; deck_slot < deck_count; ++deck_slot) {
      const ResidentCaptureDeckCard &card = player.deck[deck_slot];
      writer.values<std::int32_t>({
          card.deck_slot,
          card.card_id,
      });
    }

    for (std::int32_t index = 0; index < ability_count; ++index) {
      const ResidentCaptureAbility &ability = player.abilities[index];
      if (ability.action_data_name_size == 0 || ability.action_data_name_size > 128 ||
          ability.champion_count < 0 || ability.champion_count > kMaxObservedObjects) {
        return false;
      }
      writer.values<std::int32_t>({
          ability.controller_slot,
          ability.action_data_global_id,
          ability.selected_character_global_id,
          ability.remaining_cooldown_ms,
          ability.configured_cooldown_ms,
          ability.remaining_charges_raw,
          ability.max_charges,
          ability.button_state,
      });
      writer.values<std::uint16_t>({
          static_cast<std::uint16_t>(ability.action_data_name_size),
          static_cast<std::uint16_t>(ability.champion_count),
      });
      writer.bytes(ability.action_data_name, static_cast<std::size_t>(ability.action_data_name_size));
      for (std::int32_t champion_index = 0; champion_index < ability.champion_count; ++champion_index) {
        const std::int32_t slot = ability.champion_slots[champion_index];
        if (slot < 0 || slot >= header.object_limit) {
          return false;
        }
        writer.i32(slot);
      }
    }

    for (std::int32_t index = 0; index < evolution_count; ++index) {
      const ResidentCaptureEvolution &evolution = player.evolution[index];
      writer.values<std::int32_t>({
          evolution.deck_slot,
          evolution.card_id,
          evolution.base_spell_global_id,
          evolution.evolvable ? 1 : 0,
          evolution.evolvable ? evolution.evolution_form_global_id : kResidentTrainingNoneI32,
          evolution.progress,
          evolution.evolvable ? evolution.cycle_required : kResidentTrainingNoneI32,
          evolution.evolvable ? evolution.cycle_remaining : kResidentTrainingNoneI32,
          evolution.evolvable ? (evolution.ready ? 1 : 0) : kResidentTrainingNoneI32,
      });
    }
  }

  // Materialise the same object vector Android reads from the object manager,
  // so effect sources resolve through resident_training_native_id_slot()
  // (Android :739-752, :1184-1191).
  void *object_pointers[kMaxObservedObjects] = {};
  if (header.object_limit > kMaxObservedObjects) {
    return false;
  }
  if (source.object_pointer != nullptr) {
    for (std::int32_t slot = 0; slot < header.object_limit; ++slot) {
      const void *pointer = nullptr;
      if (source.object_pointer(source.context, slot, &pointer)) {
        object_pointers[slot] = const_cast<void *>(pointer);
      }
    }
  }
  std::unique_ptr<ResidentCaptureObject> object_storage(new (std::nothrow) ResidentCaptureObject);
  if (object_storage == nullptr) {
    return false;
  }
  ResidentCaptureObject *object = object_storage.get();
  for (std::int32_t slot = 0; slot < header.object_limit; ++slot) {
    *object = ResidentCaptureObject{};
    if (!source.object(source.context, slot, object)) {
      return false;
    }
    if (!object->present) {
      writer.u32(1U << 0U);
      writer.i32(slot);
      writer.u32(0);
      for (std::size_t index = 0; index < 15; ++index) {
        writer.i32(kResidentTrainingNoneI32);
      }
      continue;
    }
    if (!object->identity_valid || !object->unique_identity) {
      return false;
    }
    if (object->has_target && (object->target_slot < 0 || object->target_slot >= header.object_limit)) {
      return false;
    }
    if (object->projectile_invalid) {
      return false;
    }
    if (object->projectile_valid) {
      const NativeEntityReferenceView references[] = {
          NativeEntityReferenceView{object->projectile_source_validated, object->projectile_source_has_value,
                                    object->projectile_source_slot, -1, -1, -1, 0},
          NativeEntityReferenceView{object->projectile_target_validated, object->projectile_target_has_value,
                                    object->projectile_target_slot, -1, -1, -1, 0},
          NativeEntityReferenceView{object->projectile_homing_validated, object->projectile_homing_has_value,
                                    object->projectile_homing_slot, -1, -1, -1, 0},
      };
      for (const NativeEntityReferenceView &reference : references) {
        if (reference.has_value && resident_training_reference_slot(reference, header.object_limit) < 0) {
          return false;
        }
      }
    }

    const auto object_flags = resident_training_flags({
        false,  // Bit zero is reserved for null object slots.
        object->has_hitpoints,
        object->has_shield,
        object->target_validated,
        object->has_target,
        object->projectile_valid,
        object->has_phase,
        object->effects_active_valid,
        object->effects_header_valid,
        true,  // The data global ID above passed native validation.
        object->tower_present,
    });

    writer.u32(object_flags);
    writer.i32(slot);
    writer.u32(object->native_object_id);
    writer.values<std::int32_t>({
        object->owner,
        object->field_ac,
        object->field_7c,
        object->field_80,
        object->field_84,
        object->field_88,
        object->object_index,
        object->secondary_index,
        object->has_hitpoints ? object->hitpoints : kResidentTrainingNoneI32,
        object->has_hitpoints ? object->maximum_hitpoints : kResidentTrainingNoneI32,
        object->has_shield ? object->shield : kResidentTrainingNoneI32,
        object->has_shield ? object->maximum_shield : kResidentTrainingNoneI32,
        object->has_attack_stage ? object->attack_stage : kResidentTrainingNoneI32,
        object->effects_header_valid ? object->invisible_count : kResidentTrainingNoneI32,
        object->has_target ? object->target_slot : -1,
    });
    writer.u32(object->data_global_id);

    if (object->projectile_valid) {
      const std::int32_t source_slot =
          object->projectile_source_has_value ? object->projectile_source_slot : -1;
      const std::int32_t target_slot =
          object->projectile_target_has_value ? object->projectile_target_slot : -1;
      const std::int32_t homing_slot =
          object->projectile_homing_has_value ? object->projectile_homing_slot : -1;
      const std::int32_t validation_mask = (object->projectile_source_validated ? 1 : 0) |
                                           (object->projectile_target_validated ? 2 : 0) |
                                           (object->projectile_homing_validated ? 4 : 0);
      writer.u32(object->projectile_data_global_id);
      writer.values<std::int32_t>({
          source_slot,
          target_slot,
          homing_slot,
          object->projectile_destination_x,
          object->projectile_destination_y,
          validation_mask,
          object->projectile_terminal ? 1 : 0,
      });
    }

    if (object->has_phase) {
      const ResidentCapturePhase &phase = object->phase;
      const std::uint32_t phase_flags = (phase.attack_validated ? 1U : 0U) |
                                        (phase.movement_validated ? 2U : 0U) |
                                        (phase.buffs_validated ? 4U : 0U);
      const std::int32_t values[] = {
          phase.attack_sequence_stage,
          phase.attack_timeline_ms,
          phase.load_remaining_ms,
          phase.deploy_remaining_ms,
          phase.deploy_previous_ms,
          phase.configured_deploy_time_ms,
          phase.hit_speed_ms,
          phase.attack_dash_time_ms,
          phase.base_movement_speed,
          phase.charge_speed_multiplier,
          phase.classic_charge_progress,
          phase.speed_positive_percent,
          phase.speed_negative_magnitude,
          phase.hit_speed_positive_percent,
          phase.hit_speed_negative_magnitude,
          phase.attack_step_input,
          phase.attack_step_output,
          phase.attack_step_tick,
          phase.movement_step_input,
          phase.movement_step_output,
          phase.movement_step_tick,
          phase.deploy_step_input,
          phase.deploy_step_output,
          phase.deploy_step_tick,
          phase.effective_movement_speed,
          phase.effective_movement_speed_tick,
          phase.movement_delta,
          phase.movement_delta_tick,
      };
      writer.u32(phase_flags);
      for (const std::int32_t value : values) {
        writer.i32(value);
      }
    }

    if (object->tower_present) {
      const ResidentCaptureTowerTroop &runtime = object->tower;
      writer.values<std::uint8_t>({
          runtime.kind,
          0,
          0,
          0,
      });
      writer.values<std::int32_t>({
          runtime.tick,
          runtime.charge_count,
          runtime.max_charge_count,
          runtime.recharge_elapsed_ms,
          runtime.recharge_duration_ms,
          runtime.start_delay_remaining_ms,
          runtime.start_delay_duration_ms,
          runtime.cooking_contribution,
          runtime.contribution_needed,
          runtime.throw_delay_remaining_ms,
      });
      writer.u32(runtime.target_native_object_id);
    }

    const std::int32_t effect_count = object->effects_active_valid ? object->effect_count : 0;
    if (effect_count < 0 || effect_count > kMaxActiveEffects) {
      return false;
    }
    writer.u16(static_cast<std::uint16_t>(effect_count));
    for (std::int32_t index = 0; index < effect_count; ++index) {
      const ResidentCaptureEffect &effect = object->effects[index];
      std::int32_t source_slot = -1;
      if (effect.source_entity_resolved) {
        source_slot = resident_training_native_id_slot(effect.source_native_object_id, object_pointers,
                                                       header.object_limit);
        if (source_slot < 0) {
          return false;
        }
      }
      if (effect.name_size == 0 || effect.name_size > 128) {
        return false;
      }
      writer.u32(effect.buff_global_id);
      writer.values<std::int32_t>({
          effect.remaining_ms,
          source_slot,
      });
      writer.u8(effect.source_entity_validated ? 1 : 0);
      writer.u16(static_cast<std::uint16_t>(effect.name_size));
      writer.bytes(effect.name, static_cast<std::size_t>(effect.name_size));
    }
  }

  ResidentCaptureCombatTail combat{};
  if (!source.combat_tail(source.context, &combat)) {
    return false;
  }
  if (combat.next < combat.epoch_first) {
    return false;
  }
  const std::uint64_t combat_oldest =
      combat.next > combat.epoch_first + kCombatEventRingCapacity ? combat.next - kCombatEventRingCapacity
                                                                  : combat.epoch_first;
  const std::uint64_t expected_combat_overflow =
      combat.next - combat.epoch_first > kCombatEventRingCapacity
          ? combat.next - combat.epoch_first - kCombatEventRingCapacity
          : 0;
  const std::uint64_t combat_event_count = combat.next - combat_oldest;
  const bool combat_complete = combat.identity && combat.attested && combat.installed && combat.rejected == 0 &&
                               combat.overflow == expected_combat_overflow &&
                               combat_event_count <= kCombatEventRingCapacity;
  if (!combat_complete || combat_event_count > UINT16_MAX) {
    return false;
  }
  const std::uint32_t combat_flags =
      (combat.attested ? 1U : 0U) | (combat.installed ? 2U : 0U) | (combat_complete ? 4U : 0U);
  writer.u32(combat_flags);
  writer.values<std::uint64_t>({
      combat.epoch_first,
      combat_oldest,
      combat.next,
      combat.overflow,
      combat.rejected,
  });
  writer.u16(static_cast<std::uint16_t>(combat_event_count));
  ResidentCaptureCombatEvent event{};
  for (std::uint64_t sequence = combat_oldest; sequence < combat.next; ++sequence) {
    event = ResidentCaptureCombatEvent{};
    if (!source.combat_event(source.context, sequence, &event) || !event.valid) {
      return false;
    }
    if (event.sequence != sequence || event.generation != header.generation ||
        event.state_epoch != header.state_epoch || event.tick > tick || event.hook_offset == 0) {
      return false;
    }
    if (event.deployment.validated &&
        (event.deployment.generation != header.generation ||
         event.deployment.state_epoch != header.state_epoch || event.deployment.deployment_sequence == 0 ||
         event.deployment.owner < 0 || event.deployment.owner >= kPlayerCount ||
         event.deployment.played_card_global_id == 0 || event.deployment.deck_slot < 0 ||
         event.deployment.deck_slot >= kCombatMaxDeckSlots || event.deployment.cost < 0 ||
         event.deployment.cost > 15 || event.deployment.form_code < 0 || event.deployment.form_code > 5)) {
      return false;
    }
    const std::uint32_t event_flags = (event.lethal ? 1U : 0U) | (event.caller_present ? 2U : 0U) |
                                      (event.cause_present ? 4U : 0U);
    const CombatEntityFact target{event.target.present, event.target.validated, event.target.visibility_validated,
                                  event.target.native_object_id, event.target.owner, event.target.object_index,
                                  event.target.secondary_index, event.target.card_id, event.target.object_kind,
                                  event.target.position_x, event.target.position_y, event.target.invisible_count};
    const CombatEntityFact immediate_source{
        event.immediate_source.present, event.immediate_source.validated, event.immediate_source.visibility_validated,
        event.immediate_source.native_object_id, event.immediate_source.owner, event.immediate_source.object_index,
        event.immediate_source.secondary_index, event.immediate_source.card_id, event.immediate_source.object_kind,
        event.immediate_source.position_x, event.immediate_source.position_y, event.immediate_source.invisible_count};
    const CombatEntityFact source_fact{event.source.present, event.source.validated, event.source.visibility_validated,
                                      event.source.native_object_id, event.source.owner, event.source.object_index,
                                      event.source.secondary_index, event.source.card_id, event.source.object_kind,
                                      event.source.position_x, event.source.position_y, event.source.invisible_count};
    const CombatEntityFact projectile_fact{
        event.projectile.present, event.projectile.validated, event.projectile.visibility_validated,
        event.projectile.native_object_id, event.projectile.owner, event.projectile.object_index,
        event.projectile.secondary_index, event.projectile.card_id, event.projectile.object_kind,
        event.projectile.position_x, event.projectile.position_y, event.projectile.invisible_count};
    if (!writer.u64(event.sequence) || !writer.i32(event.tick) ||
        !writer.u8(event.kind) || !writer.u8(event.pool) || !writer.u8(event.terminal_reason) ||
        !writer.u8(static_cast<std::uint8_t>(event_flags)) || !writer.u16(0) || !writer.u64(event.hook_offset) ||
        !writer.u64(event.caller_offset) || !writer.u64(event.cause_sequence) ||
        !writer.i32(event.requested_amount) || !writer.i32(event.actual_amount) || !writer.i32(event.pre_hp) ||
        !writer.i32(event.post_hp) || !writer.i32(event.pre_builtin_shield) ||
        !writer.i32(event.post_builtin_shield) || !writer.i32(event.pre_buff_shield) ||
        !writer.i32(event.post_buff_shield) || !writer.u8(event.deployment.validated ? 1 : 0) || !writer.u8(0) ||
        !writer.u8(0) || !writer.u8(0) || !writer.u64(event.deployment.deployment_sequence) ||
        !writer.i32(event.deployment.owner) || !writer.u32(event.deployment.played_card_global_id) ||
        !writer.u32(event.deployment.effective_card_global_id) || !writer.u32(event.deployment.card_parameter) ||
        !writer.i32(event.deployment.deck_slot) || !writer.i32(event.deployment.cost) ||
        !writer.i32(event.deployment.form_code) || !resident_write_training_combat_fact(&writer, target) ||
        !resident_write_training_combat_fact(&writer, immediate_source) ||
        !resident_write_training_combat_fact(&writer, source_fact) ||
        !resident_write_training_combat_fact(&writer, projectile_fact)) {
      return false;
    }
  }

  ResidentCapturePhaseTail phase{};
  if (!source.phase_tail(source.context, &phase)) {
    return false;
  }
  const bool phase_complete = phase.identity && phase.installed && phase.rejected == 0;
  if (!phase.identity || !phase.attested || !phase.installed || !phase_complete) {
    return false;
  }
  const std::uint32_t phase_flags =
      (phase.attested ? 1U : 0U) | (phase.installed ? 2U : 0U) | (phase_complete ? 4U : 0U);
  writer.u32(phase_flags);
  writer.values<std::uint64_t>({
      phase.next,
      phase.next,
      phase.next,
      0,
      phase.rejected,
  });
  writer.u16(0);

  ResidentCaptureTowerTail tower{};
  if (!source.tower_tail(source.context, &tower)) {
    return false;
  }
  const bool tower_complete = tower.identity && tower.attested && tower.installed && tower.rejected == 0;
  if (!tower_complete) {
    return false;
  }
  writer.u32((tower.attested ? 1U : 0U) | (tower.installed ? 2U : 0U) | (tower_complete ? 4U : 0U));
  writer.u64(tower.rejected);
  if (!writer.valid) {
    return false;
  }
  *payload_size = writer.used;
  return true;
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

void resident_write_receipt(std::uint8_t *destination, const ResidentBatchReceipt &receipt) {
  destination[0] = receipt.kind;
  destination[1] = receipt.owner;
  resident_write_le<std::uint16_t>(destination + 2, receipt.action_index);
  resident_write_le<std::uint16_t>(destination + 4, receipt.status);
  resident_write_le<std::uint16_t>(destination + 6, 0);
  resident_write_le<std::uint32_t>(destination + 8, static_cast<std::uint32_t>(receipt.execute_tick));
  resident_write_le<std::uint32_t>(destination + 12, receipt.card_id);
  resident_write_le<std::uint32_t>(destination + 16, receipt.card_parameter);
  resident_write_le<std::uint32_t>(destination + 20, static_cast<std::uint32_t>(receipt.deck_slot));
  resident_write_le<std::uint32_t>(destination + 24, static_cast<std::uint32_t>(receipt.cost));
  resident_write_le<std::uint32_t>(destination + 28, static_cast<std::uint32_t>(receipt.form_code));
  resident_write_le<std::uint32_t>(destination + 32, static_cast<std::uint32_t>(receipt.argument0));
  resident_write_le<std::uint32_t>(destination + 36, static_cast<std::uint32_t>(receipt.argument1));
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

bool resident_receive_exact(int socket_fd, std::uint8_t *destination, std::size_t size) {
  std::size_t received = 0;
  while (received < size) {
    const ssize_t count = recv(socket_fd, destination + received, size - received, 0);
    if (count == 0) {
      return false;
    }
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }
      return false;
    }
    received += static_cast<std::size_t>(count);
  }
  return true;
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

bool resident_send_batch_handshake(int socket_fd, std::uint16_t status) {
  std::uint8_t response[kResidentBatchHandshakeBytes] = {};
  std::memcpy(response, kResidentBatchHandshakeMagic, 4);
  resident_write_le<std::uint16_t>(response + 4, kResidentBatchVersion);
  resident_write_le<std::uint16_t>(response + 6, status);
  resident_write_le<std::uint16_t>(response + 8, static_cast<std::uint16_t>(kResidentMaxSlots));
  return resident_send_all(socket_fd, reinterpret_cast<const char *>(response), sizeof(response));
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

bool resident_send_batch_response_header(int socket_fd, std::uint16_t status, std::uint64_t sequence,
                                         std::uint32_t count) {
  std::uint8_t response[kResidentBatchHeaderBytes] = {};
  std::memcpy(response, kResidentBatchResponseMagic, 4);
  resident_write_le<std::uint16_t>(response + 4, kResidentBatchVersion);
  resident_write_le<std::uint16_t>(response + 6, status);
  resident_write_le<std::uint64_t>(response + 8, sequence);
  resident_write_le<std::uint32_t>(response + 16, count);
  return resident_send_all(socket_fd, reinterpret_cast<const char *>(response), sizeof(response));
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

bool resident_send_batch_entry(int socket_fd, std::uint16_t slot_id, std::uint16_t status,
                               const ResidentBatchReceipt *receipts, std::uint16_t receipt_count,
                               const char *payload, std::size_t payload_size, std::uint16_t flags = 0) {
  if (payload == nullptr || payload_size > UINT32_MAX || receipt_count > kMaxTransitionActions ||
      (receipt_count != 0 && receipts == nullptr)) {
    return false;
  }
  std::uint8_t header[kResidentBatchResponseEntryBytes] = {};
  resident_write_le<std::uint16_t>(header, slot_id);
  resident_write_le<std::uint16_t>(header + 2, status);
  resident_write_le<std::uint16_t>(header + 4, receipt_count);
  resident_write_le<std::uint16_t>(header + 6, flags);
  resident_write_le<std::uint32_t>(header + 8, static_cast<std::uint32_t>(payload_size));
  std::uint8_t encoded_receipts[kMaxTransitionActions * kResidentBatchReceiptBytes] = {};
  for (std::uint16_t index = 0; index < receipt_count; ++index) {
    resident_write_receipt(encoded_receipts + index * kResidentBatchReceiptBytes, receipts[index]);
  }
  const std::size_t receipt_bytes = static_cast<std::size_t>(receipt_count) * kResidentBatchReceiptBytes;

  return resident_send_all(socket_fd, reinterpret_cast<const char *>(header), sizeof(header)) &&
         resident_send_all(socket_fd, reinterpret_cast<const char *>(encoded_receipts), receipt_bytes) &&
         resident_send_all(socket_fd, payload, payload_size);
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

void handle_resident_batch_session(int socket_fd, bool training_capture, bool compress_json) {
  const std::uint16_t handshake_status =
      g_resident_mode_active.load(std::memory_order_acquire) ? 0 : 1;
  if (!resident_send_batch_handshake(socket_fd, handshake_status) || handshake_status != 0) {
    return;
  }

  // The batch loop is a long-lived training data plane. Reusing one scratch
  // buffer avoids allocating and zero-filling 12 MiB for every five-tick
  // frame. Compact captures normally use only a few KiB; the full JSON
  // buffer is allocated lazily only if the compact writer fails closed.
  const std::size_t primary_payload_capacity =
      training_capture ? kResidentTrainingCaptureBytes : kFullObservationResponseBytes;
  std::unique_ptr<char[]> primary_payload(new (std::nothrow) char[primary_payload_capacity]);
  if (primary_payload == nullptr) {
    return;
  }
  std::unique_ptr<char[]> json_fallback_payload;
  // zlib compressBound(): sourceLen + (sourceLen >> 12) + (sourceLen >> 14) +
  // (sourceLen >> 25) + 13.
  const std::size_t compressed_payload_capacity =
      compress_json ? kFullObservationResponseBytes + (kFullObservationResponseBytes >> 12) +
                          (kFullObservationResponseBytes >> 14) +
                          (kFullObservationResponseBytes >> 25) + 13
                    : 0;
  std::unique_ptr<std::uint8_t[]> compressed_payload(
      compress_json ? new (std::nothrow) std::uint8_t[compressed_payload_capacity] : nullptr);
  if (compress_json && compressed_payload == nullptr) {
    return;
  }
  const ResidentHostOps &host = resident_host();

  for (;;) {
    std::uint8_t header[kResidentBatchHeaderBytes] = {};
    if (!resident_receive_exact(socket_fd, header, sizeof(header))) {
      return;
    }
    if (std::memcmp(header, kResidentBatchRequestMagic, 4) != 0 ||
        resident_read_le<std::uint16_t>(header + 4) != kResidentBatchVersion ||
        resident_read_le<std::uint16_t>(header + 6) != 0) {
      resident_send_batch_response_header(socket_fd, 1, 0, 0);
      return;
    }
    const std::uint64_t sequence = resident_read_le<std::uint64_t>(header + 8);
    const std::uint32_t count = resident_read_le<std::uint32_t>(header + 16);
    if (count == 0 || count > kResidentMaxSlots) {
      resident_send_batch_response_header(socket_fd, 2, sequence, 0);
      return;
    }

    std::uint16_t slot_ids[kResidentMaxSlots] = {};
    std::uint16_t action_counts[kResidentMaxSlots] = {};
    std::uint32_t ticks[kResidentMaxSlots] = {};
    ResidentBatchAction actions[kResidentMaxSlots][kMaxTransitionActions] = {};
    bool seen[kResidentMaxSlots] = {};
    bool valid = true;
    for (std::uint32_t index = 0; index < count; ++index) {
      std::uint8_t entry[kResidentBatchRequestEntryBytes] = {};
      if (!resident_receive_exact(socket_fd, entry, sizeof(entry))) {
        return;
      }
      slot_ids[index] = resident_read_le<std::uint16_t>(entry);
      action_counts[index] = resident_read_le<std::uint16_t>(entry + 2);
      ticks[index] = resident_read_le<std::uint32_t>(entry + 4);
      const bool slot_valid = resident_slot_id_valid(slot_ids[index]) &&
                              g_resident_slots[slot_ids[index]].occupied && !seen[slot_ids[index]];
      if (!slot_valid || action_counts[index] > kMaxTransitionActions || ticks[index] == 0 ||
          ticks[index] > 1000000U) {
        valid = false;
        break;
      }
      seen[slot_ids[index]] = true;
      for (std::uint16_t action_index = 0; action_index < action_counts[index]; ++action_index) {
        std::uint8_t raw_action[kResidentBatchActionBytes] = {};
        if (!resident_receive_exact(socket_fd, raw_action, sizeof(raw_action))) {
          return;
        }
        ResidentBatchAction &action = actions[index][action_index];
        action.kind = raw_action[0];
        action.owner = raw_action[1];
        action.execute_offset = resident_read_le<std::uint16_t>(raw_action + 2);
        action.argument0 = resident_read_le<std::int32_t>(raw_action + 4);
        action.argument1 = resident_read_le<std::int32_t>(raw_action + 8);
        action.argument2 = resident_read_le<std::int32_t>(raw_action + 12);
        const std::uint32_t reserved = resident_read_le<std::uint32_t>(raw_action + 16);
        const bool play_valid = action.kind == kResidentBatchActionPlay && action.argument0 >= 0;
        const bool ability_valid = action.kind == kResidentBatchActionAbility && action.argument0 >= -2 &&
                                   action.argument1 >= 0 && action.argument2 == 0;
        if (action.owner >= kPlayerCount || action.execute_offset == 0 || reserved != 0 ||
            (!play_valid && !ability_valid)) {
          valid = false;
          break;
        }
      }
      if (!valid) {
        break;
      }
    }
    if (!valid) {
      resident_send_batch_response_header(socket_fd, 3, sequence, 0);
      return;
    }

    if (!resident_send_batch_response_header(socket_fd, 0, sequence, count)) {
      return;
    }
    for (std::uint32_t index = 0; index < count; ++index) {
      const std::uint16_t slot_id = slot_ids[index];
      ResidentMatchSlot &slot = g_resident_slots[slot_id];
      ResidentBatchReceipt receipts[kMaxTransitionActions] = {};
      bool succeeded = resident_bind_slot(slot_id);
      const std::int32_t current_tick = succeeded ? g_resident_context.last_controlled_tick : -1;
      if (succeeded && current_tick < 0) {
        succeeded = false;
      }
      for (std::uint16_t action_index = 0; succeeded && action_index < action_counts[index]; ++action_index) {
        const ResidentBatchAction &action = actions[index][action_index];
        ResidentBatchReceipt &receipt = receipts[action_index];
        receipt.kind = action.kind;
        receipt.owner = action.owner;
        receipt.action_index = action_index;
        receipt.argument0 = action.argument0;
        receipt.argument1 = action.argument1;
        receipt.execute_tick = current_tick + action.execute_offset;
        char command_json[768] = {};
        if (action.kind == kResidentBatchActionPlay) {
          ResidentDeployRequest request;
          succeeded = host.resolve_deploy != nullptr &&
                      host.resolve_deploy(slot.manager, action.owner, action.argument0, action.argument1,
                                          action.argument2, &request);
          const std::int32_t command_age_boundary = receipt.execute_tick - 1;
          const std::int32_t command_tick =
              command_age_boundary - static_cast<std::int32_t>(kLiveCommandAgeTicks);
          succeeded = succeeded && host.format_deploy != nullptr &&
                      host.format_deploy(request, command_tick, command_json, sizeof(command_json)) &&
                      host.inject_command(slot.manager, command_json);
          receipt.card_id = static_cast<std::uint32_t>(request.root_card_id);
          receipt.card_parameter = request.card_parameter;
          receipt.deck_slot = request.deck_slot;
          receipt.cost = request.cost;
          receipt.form_code = request.form_code;
        } else {
          ResidentAbilityRequest request;
          succeeded = host.resolve_ability != nullptr && host.format_ability != nullptr &&
                      host.resolve_ability(slot.manager, action.owner, action.argument0, action.argument1, &request) &&
                      host.format_ability(request, receipt.execute_tick - 2, command_json, sizeof(command_json)) &&
                      host.inject_command(slot.manager, command_json);
        }
        receipt.status = succeeded ? 0 : 1;
      }
      if (succeeded) {
        succeeded = resident_step_bound(slot, ticks[index]);
      }
      char *payload = primary_payload.get();
      std::size_t payload_capacity = primary_payload_capacity;
      payload[0] = '\0';

      std::size_t payload_size = 0;
      if (succeeded) {
        if (training_capture) {
          succeeded = build_resident_training_capture(reinterpret_cast<std::uint8_t *>(payload),
                                                      kResidentTrainingCaptureBytes, &payload_size);
          if (!succeeded) {
            if (json_fallback_payload == nullptr) {
              json_fallback_payload.reset(new (std::nothrow) char[kFullObservationResponseBytes]);
            }
            if (json_fallback_payload == nullptr) {
              return;
            }
            payload = json_fallback_payload.get();
            payload_capacity = kFullObservationResponseBytes;
            payload[0] = '\0';
            succeeded = host.build_observation(g_resident_context.controlled_manager,
                                               g_resident_context.generation, "observe-atomic", payload,
                                               payload_capacity);
            payload_size = std::strlen(payload);
          }
        } else {
          succeeded = host.build_observation(g_resident_context.controlled_manager, g_resident_context.generation,
                                             "observe-atomic", payload, payload_capacity);
          payload_size = std::strlen(payload);
        }
      }
      if (!succeeded && (training_capture || payload[0] == '\0')) {
        std::snprintf(payload, payload_capacity,
                      "{\"ok\":false,\"envId\":%u,"
                      "\"error\":\"resident batch step or atomic capture failed\"}",
                      static_cast<unsigned int>(slot_id));
        payload_size = std::strlen(payload);
      }

      const char *response_payload = payload;
      std::size_t response_payload_size = payload_size;
      std::uint16_t response_flags = 0;
      if (compress_json && payload_size != 0 && host.compress_payload != nullptr) {
        std::size_t compressed_size = compressed_payload_capacity;
        if (host.compress_payload(payload, payload_size,
                                  reinterpret_cast<char *>(compressed_payload.get()),
                                  compressed_payload_capacity, &compressed_size) &&
            compressed_size < payload_size) {
          response_payload = reinterpret_cast<const char *>(compressed_payload.get());
          response_payload_size = compressed_size;
          response_flags = 1;
        }
      }

      if (!resident_send_batch_entry(socket_fd, slot_id, succeeded ? 0 : 1, receipts, action_counts[index],
                                     response_payload, response_payload_size, response_flags)) {
        return;
      }
      // A response header commits this frame to exactly `count`
      // entries. Keep the wire frame complete when one slot fails so
      // the host can reject only that match and continue the surviving
      // slots on the same synchronized session.
    }
  }
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

bool parse_resident_env_prefix(const char *command, std::int32_t *slot_id_out,
                               const char **nested_command_out) {
  if (command == nullptr || slot_id_out == nullptr || nested_command_out == nullptr ||
      std::strncmp(command, "env ", 4) != 0) {
    return false;
  }
  int slot_id = -1;
  int consumed = 0;
  if (std::sscanf(command + 4, "%d %n", &slot_id, &consumed) != 1 || consumed <= 0) {
    return false;
  }
  const char *nested = command + 4 + consumed;
  while (*nested == ' ' || *nested == '\t') {
    ++nested;
  }
  if (*nested == '\0') {
    return false;
  }
  *slot_id_out = slot_id;
  *nested_command_out = nested;
  return true;
}

// ---------------------------------------------------------------------------
// Public entry wrappers (declared in probe_resident_multimatch.h)
// ---------------------------------------------------------------------------

void resident_handle_env_command(int socket_fd, std::int32_t slot_id, const char *command) {
  (void)handle_resident_env_command(socket_fd, slot_id, command);
}

void resident_handle_batch_session(int socket_fd, bool training_capture, bool compress_json) {
  handle_resident_batch_session(socket_fd, training_capture, compress_json);
}

bool resident_parse_env_prefix(const char *command, std::int32_t *slot_id_out,
                               const char **nested_command_out) {
  return parse_resident_env_prefix(command, slot_id_out, nested_command_out);
}

#endif  // CRPROBE_RESIDENT_MULTIMATCH_INCLUDED



