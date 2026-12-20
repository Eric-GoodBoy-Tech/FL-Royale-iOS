#pragma once

// ============================================================================
// iOS counterpart of FL-Royale/baseline/native_runner/probe/

//
// Android lifecycle: read-only target-tick capture for a STOCK player battle.
// The stock UI advances GameState; the mailbox never steps it. The six code
// units are:






//

// once (:17019) and supplies the injected engine work as adapters
// (:6217-6341); the six verbs are dispatched before EngineExecGuard
// (:14592-14598 -> probe_normal_tick_command :6372). Call order follows the
// Android game-state step hook exactly: tick 0 is observed on the pre-step
// edge (bridge :6886-6890, Android :8629); every later tick is observed on
// the post-step edge after the stock step (bridge
// probe_normal_tick_observe_native_step :6334, Android :8783), so a terminal
// tick is captured even when no further step arrives. The old probe-step
// mailbox (probe_normal_tick_capture / engine_normal_tick_json) stays
// compiled but is no longer on either edge.
//
// The engine work the Android file takes from its own TU is injected, so the
// module compiles and is testable on its own:
//   * g_game_state_tick                 -> CaptureHooks::game_state_tick
//   * build_observation_json            -> CaptureHooks::build_ordinary
//   * build_rich_observation_json       -> CaptureHooks::build_rich
//   * read_player_local_scene           -> CaptureHooks::scene_tick_matches
//   * g_replay_manager_getter           -> BoundaryHooks::replay_manager_getter
//   * engine_match_state identity gate  -> BoundaryHooks::identity_ok
//   * send_control_response/error       -> ControlSink::response/error
// All engine-field offsets below are the iOS pinned values
// (probe_offsets_generated.h): singleton+0x20 controller (kLiveControllerFieldOffset),
// singleton+0x30 mode (kLiveStateFieldOffset), controller+0x90 manager
// (kLiveManagerFieldOffset), manager tick +0x60 (kManagerTickFieldOffset),
// manager world +0xa8 (kManagerWorldFieldOffset), manager load gate +0x24.
// controller+0x30==8 is attested on iOS by the live player-local scene reader
// (probe_read_player_local_scene, bridge:4876-4880), so the integration sets
// BoundaryHooks::controller_state_attested = true and applies the predicate
// unconditionally, matching Android.
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <memory>

#include <pthread.h>

namespace probe_normal_tick_mailbox {

// Android :5-25.
struct NormalTickMailbox {
  std::unique_ptr<char[]> payload;
  std::size_t payload_bytes = 0;
  void *observed_manager = nullptr;
  std::uint64_t generation = 0;
  std::int32_t last_tick = -1;
  std::int64_t last_seen_ns = 0;
  std::uint64_t requested_generation = 0;  // 0 waits for the next matching scene.
  std::int32_t requested_tick = -1;
  bool tick_only = false;
  std::uint64_t captured_generation = 0;
  std::int32_t captured_tick = -1;
  std::int64_t requested_ns = 0;
  std::int64_t capture_started_ns = 0;
  std::int64_t encode_ns = 0;
  bool busy = false;
  bool armed_only = false;  // Await command has not claimed this capture yet.
  bool pending = false;
  bool ready = false;
  bool capture_ok = false;
};

// Android kFullObservationResponseBytes (probe_resident_multimatch.h:73-74) and
// kMaxObservedObjects (probe_engine_bridge.cpp:2882).
inline constexpr std::size_t kFullObservationResponseBytes = 12 * 1024 * 1024;
inline constexpr int kMaxObservedObjects = 256;

struct ControlSink {
  void (*response)(int socket_fd, const char *text);
  void (*error)(int socket_fd, const char *text);
};

struct CaptureHooks {
  std::int32_t (*game_state_tick)(void *manager);
  // Android build_observation_json(manager, generation, out, capacity, &complete).
  bool (*build_ordinary)(void *manager, std::uint64_t generation, char *out,
                         std::size_t capacity, bool *complete);
  // Android build_rich_observation_json(manager, generation, out, capacity, &complete).
  bool (*build_rich)(void *manager, std::uint64_t generation, char *out,
                     std::size_t capacity, bool *complete);
  // Android read_player_local_scene(...) && scene.tick == tick.
  bool (*scene_tick_matches)(void *singleton, void *controller, void *manager,
                             std::int32_t tick);
  std::int64_t (*monotonic_now_ns)();
  int max_observed_objects = kMaxObservedObjects;
  std::size_t full_observation_response_bytes = kFullObservationResponseBytes;
  const char *source = "normal-player";
};

struct BoundaryHooks {
  void *(*replay_manager_getter)();
  // engine_match_state(): true only when manager/generation still identify the
  // owned match (the iOS probe-step capture uses the same gate).
  bool (*identity_ok)(void *manager);
  
  // the mode instance; the mainline binding is !probe_native_render_mode(),
  // evaluated per boundary edge.
  bool headless_mode = false;
  // Android :153-156 refusal: g_controlled_manager != nullptr ||
  // g_resident_mode_active. The integration supplies the predicate so it can
  // read the controlled lane under its owner lock (g_step_control_mutex) instead
  // of a lock-free copy. Called while the mailbox mutex is held; no path takes
  // the two locks in the reverse order. nullptr means no controlled/resident
  // publisher is installed (host tests).
  bool (*capture_refused)() = nullptr;
  
  // current manager and loaded generation with the owned match (input:
  // candidate manager; true: it is the current native-render manager). If
  // absent, a native-render lane can double-run with normal capture.
  bool (*native_render_identity)(void *manager) = nullptr;
  bool controller_state_attested = false;  // Android controller+0x30 == 8
  std::size_t controller_state_field = 0x30;
  std::int32_t controller_game_state = 8;
};

// Process-wide mailbox (Android g_normal_tick_mailbox).
NormalTickMailbox &mailbox();

// Android :29-67. Caller holds the mailbox mutex.
bool build_normal_tick_atomic_json_locked(void *manager, std::uint64_t generation,
                                          std::int32_t expected_tick, char *response,
                                          std::size_t response_size,
                                          const CaptureHooks &hooks);

// Android :69-82. Caller holds the mailbox mutex.
void normal_tick_mailbox_finish_error_locked(const char *reason);

// Android :84-100.
bool parse_normal_tick_target(const char *arguments, unsigned long long *generation,
                              std::int32_t *tick);

// Android :104-125. Caller holds the mailbox mutex; the mutex is released for
// the socket write and reacquired, exactly like the Android original.
void normal_tick_mailbox_await_locked(int socket_fd, const ControlSink &sink);

// Android :127-219. Tick 0 is called before the stock step; later ticks are
// called after it with the post-step tick (see the header).
void normal_tick_mailbox_on_native_boundary(void *manager, std::int32_t tick,
                                            const BoundaryHooks &boundary,
                                            const CaptureHooks &hooks);

// Android :221-386. Returns false when the command is not one of the six verbs
// (the caller then treats it as an unknown verb).
bool handle_normal_tick_mailbox_command(int socket_fd, const char *command,
                                        const ControlSink &sink, const CaptureHooks &hooks,
                                        const BoundaryHooks &boundary);

}  // namespace probe_normal_tick_mailbox
