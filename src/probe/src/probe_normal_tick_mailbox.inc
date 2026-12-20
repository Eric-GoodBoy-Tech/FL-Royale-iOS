
//
// Read-only target-tick capture for a stock player battle. The stock UI advances
// GameState; this mailbox never steps it. Every engine read is guarded and every
// engine call is injected by the integration, so this file carries the Android
// state machine (busy/armed-only/pending/ready, 8 s condvar await, generation
// and tick checks, error payload) without taking over the owner's TU.

#include "probe_normal_tick_mailbox.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <new>

#include "probe_log.h"
#include "probe_offline_login_pointer_guard.h"

namespace probe_normal_tick_mailbox {

namespace detail {

namespace guard = probe_offline_login_pointer_guard;

// iOS pinned field offsets (probe_offsets_generated.h).
inline constexpr std::size_t kSingletonSpan = 0x40;
inline constexpr std::size_t kControllerField = 0x20;      // kLiveControllerFieldOffset
inline constexpr std::size_t kSingletonModeField = 0x30;   // kLiveStateFieldOffset
inline constexpr std::size_t kControllerSpan = 0x98;
inline constexpr std::size_t kControllerManagerField = 0x90;  // kLiveManagerFieldOffset
inline constexpr std::size_t kManagerSpan = 0xac;
inline constexpr std::size_t kManagerTickField = 0x60;        // kManagerTickFieldOffset
inline constexpr std::size_t kManagerWorldField = 0xa8;       // kManagerWorldFieldOffset
inline constexpr std::size_t kManagerLoadGateField = 0x24;    // kManagerLoadGateFieldOffset
inline constexpr std::size_t kWorldStateField = 0x18;

inline NormalTickMailbox g_normal_tick_mailbox;
inline pthread_mutex_t g_control_mutex = PTHREAD_MUTEX_INITIALIZER;
inline pthread_cond_t g_control_cond = PTHREAD_COND_INITIALIZER;

inline std::int64_t monotonic_now_ns_default() {
  timespec now = {};
  if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;
  return static_cast<std::int64_t>(now.tv_sec) * 1000000000LL + now.tv_nsec;
}

inline std::int64_t now_ns(const CaptureHooks &hooks) {
  return hooks.monotonic_now_ns != nullptr ? hooks.monotonic_now_ns() : monotonic_now_ns_default();
}

}  // namespace detail

namespace guard = probe_offline_login_pointer_guard;

inline NormalTickMailbox &mailbox() { return detail::g_normal_tick_mailbox; }

inline bool build_normal_tick_atomic_json_locked(void *manager, std::uint64_t generation,
                                                 std::int32_t expected_tick, char *response,
                                                 std::size_t response_size,
                                                 const CaptureHooks &hooks) {
  constexpr const char *kSchema = "native-normal-tick-capture.v1";
  if (manager == nullptr || response == nullptr ||
      response_size < hooks.full_observation_response_bytes ||
      hooks.game_state_tick == nullptr || hooks.game_state_tick(manager) != expected_tick) {
    return false;
  }
  response[0] = '\0';
  const int header = std::snprintf(
      response, response_size,
      "{\"ok\":true,\"schema\":\"%s\",\"atomic\":true,\"source\":\"%s\","
      "\"maxObjects\":%d,\"generation\":%llu,\"tick\":%d,\"ordinary\":",
      kSchema, hooks.source, hooks.max_observed_objects,
      static_cast<unsigned long long>(generation), expected_tick);
  if (header < 0 || static_cast<std::size_t>(header) >= response_size) return false;
  std::size_t used = static_cast<std::size_t>(header);
  bool ordinary_complete = false;
  if (hooks.build_ordinary == nullptr ||
      !hooks.build_ordinary(manager, generation, response + used, response_size - used,
                            &ordinary_complete) ||
      !ordinary_complete) {
    return false;
  }
  used += std::strlen(response + used);
  if (hooks.game_state_tick(manager) != expected_tick || used >= response_size) return false;
  const int rich_prefix = std::snprintf(response + used, response_size - used, ",\"rich\":");
  if (rich_prefix < 0 || static_cast<std::size_t>(rich_prefix) >= response_size - used) return false;
  used += static_cast<std::size_t>(rich_prefix);
  bool rich_complete = false;
  if (hooks.build_rich == nullptr ||
      !hooks.build_rich(manager, generation, response + used, response_size - used,
                        &rich_complete) ||
      !rich_complete) {
    return false;
  }
  used += std::strlen(response + used);
  if (hooks.game_state_tick(manager) != expected_tick) return false;
  if (used + 2 > response_size) return false;
  response[used++] = '}';
  response[used] = '\0';
  return true;
}

inline void normal_tick_mailbox_finish_error_locked(const char *reason) {
  NormalTickMailbox &state = detail::g_normal_tick_mailbox;
  if (state.payload != nullptr) {
    std::snprintf(state.payload.get(), state.payload_bytes,
                  "{\"ok\":false,\"schema\":\"native-normal-tick-capture.v1\","
                  "\"error\":\"%s\",\"generation\":%llu,\"tick\":%d}",
                  reason != nullptr ? reason : "normal capture failed",
                  static_cast<unsigned long long>(state.generation), state.last_tick);
  }
  state.capture_ok = false;
  state.pending = false;
  state.ready = true;
  pthread_cond_broadcast(&detail::g_control_cond);
}

inline bool parse_normal_tick_target(const char *arguments, unsigned long long *generation,
                                     std::int32_t *tick) {
  if (arguments == nullptr || generation == nullptr || tick == nullptr) return false;
  const char *first = arguments;
  while (*first == ' ' || *first == '\t') ++first;
  if (*first == '-') return false;
  int consumed = 0;
  int parsed_tick = -1;
  const int fields = std::sscanf(arguments, "%llu %d%n", generation, &parsed_tick, &consumed);
  const char *trailing = fields == 2 ? arguments + consumed : "x";
  while (*trailing == ' ' || *trailing == '\t') ++trailing;
  if (fields == 2 && consumed > 0 && *trailing == '\0' && parsed_tick >= 0 &&
      parsed_tick % 5 == 0) {
    *tick = static_cast<std::int32_t>(parsed_tick);
    return true;
  }
  return false;
}

inline void normal_tick_mailbox_await_locked(int socket_fd, const ControlSink &sink) {
  NormalTickMailbox &state = detail::g_normal_tick_mailbox;
  timespec deadline = {};
  clock_gettime(CLOCK_REALTIME, &deadline);
  deadline.tv_sec += 8;
  int wait_status = 0;
  while (!state.ready && wait_status == 0) {
    wait_status = pthread_cond_timedwait(&detail::g_control_cond, &detail::g_control_mutex,
                                         &deadline);
  }
  if (!state.ready) {
    normal_tick_mailbox_finish_error_locked("normal target tick timed out");
  }
  const char *response = state.payload.get();
  if (response == nullptr) {
    response = "{\"ok\":false,\"schema\":\"native-normal-tick-capture.v1\","
               "\"error\":\"normal capture workspace unavailable\"}";
  }
  pthread_mutex_unlock(&detail::g_control_mutex);
  if (sink.response != nullptr) sink.response(socket_fd, response);
  pthread_mutex_lock(&detail::g_control_mutex);
  state.pending = false;
  state.armed_only = false;
  state.busy = false;
  pthread_mutex_unlock(&detail::g_control_mutex);
}

inline void normal_tick_mailbox_on_native_boundary(void *manager, std::int32_t tick,
                                                   const BoundaryHooks &boundary,
                                                   const CaptureHooks &hooks) {
  if (tick < 0 || boundary.replay_manager_getter == nullptr || !boundary.headless_mode) return;
  // Android :128-131 also requires g_runner_mode == RunnerMode::Headless, and
  // :8782 rejects the captured native-render manager. Both are boundary hooks
  
  if (boundary.native_render_identity != nullptr && boundary.native_render_identity(manager)) return;
  void *const singleton = boundary.replay_manager_getter();
  std::uint64_t controller = 0;
  if (singleton != nullptr &&
      guard::readable_range(singleton, detail::kSingletonSpan)) {
    (void)guard::read_at(reinterpret_cast<std::uint64_t>(singleton) + detail::kControllerField,
                         &controller);
  }
  const bool controller_readable =
      controller != 0 && guard::readable_range(reinterpret_cast<const void *>(controller),
                                               detail::kControllerSpan);
  bool mode_ok = false;
  bool controller_ok = false;
  if (singleton != nullptr && guard::readable_range(singleton, detail::kSingletonSpan)) {
    std::int32_t mode = 0;
    if (guard::read_at(reinterpret_cast<std::uint64_t>(singleton) + detail::kSingletonModeField,
                       &mode)) {
      mode_ok = mode == 3 || mode == 4;
    }
  }
  if (controller_readable) {
    // Android :142 re-reads singleton+0x20 and requires the same pointer, so a
    // controller swap between the two reads is not treated as this capture.
    std::uint64_t reread_controller = 0;
    (void)guard::read_at(reinterpret_cast<std::uint64_t>(singleton) + detail::kControllerField,
                         &reread_controller);
    std::uint64_t linked_manager = 0;
    (void)guard::read_at(controller + detail::kControllerManagerField, &linked_manager);
    controller_ok = reread_controller == controller &&
                    linked_manager == reinterpret_cast<std::uint64_t>(manager);
    if (controller_ok && boundary.controller_state_attested) {
      std::int32_t controller_state = 0;
      controller_ok = guard::read_at(controller + boundary.controller_state_field,
                                     &controller_state) &&
                      controller_state == boundary.controller_game_state;
    }
  }
  const bool manager_readable =
      manager != nullptr && guard::readable_range(manager, detail::kManagerSpan);
  const bool tick_ok =
      hooks.game_state_tick != nullptr && manager != nullptr && hooks.game_state_tick(manager) == tick;
  if (singleton == nullptr || !guard::readable_range(singleton, detail::kSingletonSpan) ||
      !controller_readable || !mode_ok || !controller_ok || !manager_readable || !tick_ok) {
    return;
  }
  if (boundary.identity_ok != nullptr && !boundary.identity_ok(manager)) return;

  pthread_mutex_lock(&detail::g_control_mutex);
  NormalTickMailbox &state = detail::g_normal_tick_mailbox;
  // Android :153-156 refuses while a controlled replay or resident lane exists,
  // read under the control lock. The integration predicate takes that lock
  // itself (g_step_control_mutex); the mailbox mutex above is never taken from
  // that side, so this order cannot deadlock.
  if (boundary.capture_refused != nullptr && boundary.capture_refused()) {
    pthread_mutex_unlock(&detail::g_control_mutex);
    return;
  }
  if (manager != state.observed_manager || tick < state.last_tick) {
    state.observed_manager = manager;
    ++state.generation;
    if (state.generation == 0) ++state.generation;
  }
  state.last_tick = tick;
  state.last_seen_ns = detail::now_ns(hooks);
  if (!state.pending) {
    pthread_mutex_unlock(&detail::g_control_mutex);
    return;
  }
  if (state.requested_generation != 0 && state.generation < state.requested_generation) {
    pthread_mutex_unlock(&detail::g_control_mutex);
    return;
  }
  if (state.requested_generation != 0 && state.generation > state.requested_generation) {
    normal_tick_mailbox_finish_error_locked("requested battle generation passed");
  } else if (tick > state.requested_tick) {
    normal_tick_mailbox_finish_error_locked("requested native tick was missed");
  } else if (tick == state.requested_tick) {
    state.capture_started_ns = detail::now_ns(hooks);
    state.captured_generation = state.generation;
    state.captured_tick = tick;
    if (state.tick_only) {
      std::uint64_t world = 0;
      (void)guard::read_at(reinterpret_cast<std::uint64_t>(manager) + detail::kManagerWorldField,
                           &world);
      const bool world_readable =
          world != 0 && guard::readable_range(reinterpret_cast<const void *>(world), 0x1c);
      std::int32_t world_state = -1;
      if (world_readable) (void)guard::read_at(world + detail::kWorldStateField, &world_state);
      std::int32_t manager_state = 0;
      (void)guard::read_at(reinterpret_cast<std::uint64_t>(manager) + detail::kManagerLoadGateField,
                           &manager_state);
      if (state.payload != nullptr) {
        std::snprintf(state.payload.get(), state.payload_bytes,
                      "{\"ok\":true,\"schema\":\"normal-tick-sample.v1\","
                      "\"generation\":%llu,\"tick\":%d,\"worldReadable\":%s,"
                      "\"worldState\":%d,\"managerState\":%d,"
                      "\"captureOnNativeStepThread\":true}",
                      static_cast<unsigned long long>(state.generation), tick,
                      world_readable ? "true" : "false", world_state, manager_state);
        state.capture_ok = true;
      }
    } else {
      const bool scene_ok =
          hooks.scene_tick_matches != nullptr &&
          hooks.scene_tick_matches(singleton, reinterpret_cast<void *>(controller), manager, tick);
      state.capture_ok =
          scene_ok && state.payload != nullptr &&
          build_normal_tick_atomic_json_locked(manager, state.generation, tick,
                                               state.payload.get(), state.payload_bytes, hooks);
    }
    state.encode_ns = detail::now_ns(hooks) - state.capture_started_ns;
    if (!state.capture_ok) {
      normal_tick_mailbox_finish_error_locked(
          state.tick_only ? "normal tick sample failed"
                          : "normal FAIR object graph or atomic capture failed");
    } else {
      state.pending = false;
      state.ready = true;
      pthread_cond_broadcast(&detail::g_control_cond);
    }
  }
  pthread_mutex_unlock(&detail::g_control_mutex);
}

inline bool handle_normal_tick_mailbox_command(int socket_fd, const char *command,
                                               const ControlSink &sink, const CaptureHooks &hooks,
                                               const BoundaryHooks &boundary) {
  if (command == nullptr) return false;
  if (std::strcmp(command, "normal-observe-status") == 0) {
    char response[384] = {};
    pthread_mutex_lock(&detail::g_control_mutex);
    const NormalTickMailbox &state = detail::g_normal_tick_mailbox;
    const std::int64_t wait_ns =
        state.capture_started_ns > 0 && state.requested_ns > 0
            ? state.capture_started_ns - state.requested_ns
            : -1;
    const std::int64_t age_ns = state.last_seen_ns > 0
                                    ? detail::now_ns(hooks) - state.last_seen_ns
                                    : -1;
    std::snprintf(response, sizeof(response),
                  "{\"ok\":true,\"schema\":\"normal-observe-status.v1\","
                  "\"generation\":%llu,\"tick\":%d,\"active\":%s,"
                  "\"lastSeenAgeNs\":%lld,\"busy\":%s,\"armed\":%s,"
                  "\"capturedGeneration\":%llu,\"capturedTick\":%d,"
                  "\"captureOk\":%s,\"requestToCaptureNs\":%lld,\"encodeNs\":%lld}",
                  static_cast<unsigned long long>(state.generation), state.last_tick,
                  age_ns >= 0 && age_ns < 1000000000LL ? "true" : "false",
                  static_cast<long long>(age_ns), state.busy ? "true" : "false",
                  state.armed_only ? "true" : "false",
                  static_cast<unsigned long long>(state.captured_generation), state.captured_tick,
                  state.capture_ok ? "true" : "false", static_cast<long long>(wait_ns),
                  static_cast<long long>(state.encode_ns));
    pthread_mutex_unlock(&detail::g_control_mutex);
    if (sink.response != nullptr) sink.response(socket_fd, response);
    return true;
  }
  constexpr const char *kArmPrefix = "arm-normal-at ";
  constexpr const char *kAwaitPrefix = "await-normal-capture ";
  constexpr const char *kCancelPrefix = "cancel-normal-capture ";
  constexpr const char *kFullPrefix = "observe-normal-at ";
  constexpr const char *kTickPrefix = "observe-normal-tick-at ";
  constexpr std::size_t kArmPrefixSize = sizeof("arm-normal-at ") - 1;
  constexpr std::size_t kAwaitPrefixSize = sizeof("await-normal-capture ") - 1;
  constexpr std::size_t kCancelPrefixSize = sizeof("cancel-normal-capture ") - 1;
  constexpr std::size_t kFullPrefixSize = sizeof("observe-normal-at ") - 1;
  constexpr std::size_t kTickPrefixSize = sizeof("observe-normal-tick-at ") - 1;
  const bool arm_only = std::strncmp(command, kArmPrefix, kArmPrefixSize) == 0;
  const bool await_armed = std::strncmp(command, kAwaitPrefix, kAwaitPrefixSize) == 0;
  const bool cancel_armed = std::strncmp(command, kCancelPrefix, kCancelPrefixSize) == 0;
  const bool tick_only = std::strncmp(command, kTickPrefix, kTickPrefixSize) == 0;
  const bool full = std::strncmp(command, kFullPrefix, kFullPrefixSize) == 0;
  if (!arm_only && !await_armed && !cancel_armed && !tick_only && !full) return false;
  const std::size_t prefix_size = arm_only      ? kArmPrefixSize
                                  : await_armed ? kAwaitPrefixSize
                                  : cancel_armed ? kCancelPrefixSize
                                  : tick_only    ? kTickPrefixSize
                                                 : kFullPrefixSize;
  unsigned long long requested_generation = 0;
  std::int32_t requested_tick = -1;
  if (!parse_normal_tick_target(command + prefix_size, &requested_generation, &requested_tick)) {
    if (sink.error != nullptr) {
      sink.error(socket_fd, "normal capture expects GENERATION TARGET_TICK divisible by five");
    }
    return true;
  }
  pthread_mutex_lock(&detail::g_control_mutex);
  NormalTickMailbox &state = detail::g_normal_tick_mailbox;
  if (await_armed || cancel_armed) {
    if (!state.busy || !state.armed_only ||
        state.requested_generation != requested_generation ||
        state.requested_tick != requested_tick) {
      pthread_mutex_unlock(&detail::g_control_mutex);
      if (sink.error != nullptr) sink.error(socket_fd, "matching armed normal capture is unavailable");
      return true;
    }
    if (cancel_armed) {
      state.pending = false;
      state.ready = false;
      state.armed_only = false;
      state.busy = false;
      pthread_mutex_unlock(&detail::g_control_mutex);
      if (sink.response != nullptr) {
        sink.response(socket_fd, "{\"ok\":true,\"schema\":\"normal-capture-cancelled.v1\"}");
      }
      return true;
    }
    state.armed_only = false;
    normal_tick_mailbox_await_locked(socket_fd, sink);
    return true;
  }
  if (state.busy && state.armed_only && state.requested_ns > 0 &&
      detail::now_ns(hooks) - state.requested_ns > 10000000000LL) {
    state.pending = false;
    state.ready = false;
    state.armed_only = false;
    state.busy = false;
  }
  if (state.busy) {
    pthread_mutex_unlock(&detail::g_control_mutex);
    if (sink.error != nullptr) sink.error(socket_fd, "another normal capture is pending");
    return true;
  }
  if (requested_generation != 0 && state.generation > requested_generation) {
    pthread_mutex_unlock(&detail::g_control_mutex);
    if (sink.error != nullptr) sink.error(socket_fd, "requested battle generation passed");
    return true;
  }
  const bool current_scene_active =
      state.last_seen_ns > 0 && detail::now_ns(hooks) - state.last_seen_ns < 1000000000LL;
  const bool target_already_passed =
      state.observed_manager != nullptr && state.last_tick >= requested_tick &&
      (requested_generation == 0 ? current_scene_active
                                 : state.generation == requested_generation);
  if (target_already_passed) {
    pthread_mutex_unlock(&detail::g_control_mutex);
    if (sink.error != nullptr) sink.error(socket_fd, "requested native tick already passed");
    return true;
  }
  const std::size_t required_bytes =
      tick_only ? 4096 : hooks.full_observation_response_bytes;
  if (state.payload_bytes < required_bytes) {
    std::unique_ptr<char[]> allocation(new (std::nothrow) char[required_bytes]);
    if (allocation == nullptr) {
      pthread_mutex_unlock(&detail::g_control_mutex);
      if (sink.error != nullptr) sink.error(socket_fd, "normal capture workspace unavailable");
      return true;
    }
    state.payload = std::move(allocation);
    state.payload_bytes = required_bytes;
  }
  state.payload[0] = '\0';
  state.requested_generation = requested_generation;
  state.requested_tick = requested_tick;
  state.tick_only = tick_only;
  state.requested_ns = detail::now_ns(hooks);
  state.capture_started_ns = 0;
  state.encode_ns = 0;
  state.captured_generation = 0;
  state.captured_tick = -1;
  state.capture_ok = false;
  state.pending = true;
  state.ready = false;
  state.busy = true;
  state.armed_only = arm_only;
  if (arm_only) {
    pthread_mutex_unlock(&detail::g_control_mutex);
    char response[160] = {};
    std::snprintf(response, sizeof(response),
                  "{\"ok\":true,\"schema\":\"normal-capture-armed.v1\","
                  "\"generation\":%llu,\"tick\":%d}",
                  requested_generation, requested_tick);
    if (sink.response != nullptr) sink.response(socket_fd, response);
    return true;
  }
  (void)boundary;  // reserved: the Android handler reads no boundary state here
  normal_tick_mailbox_await_locked(socket_fd, sink);
  return true;
}

}  // namespace probe_normal_tick_mailbox
