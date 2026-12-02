#include "probe_server.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "probe_attestation.h"
#include "probe_engine_bridge.h"
#include "probe_combat_eta.h"
#include "probe_json.h"
#include "probe_log.h"
#include "probe_observe.h"
#include "probe_observe_atomic.h"
#include "probe_resident_multimatch.h"
#include "probe_protocol.h"
#include "probe_selfmatch.h"
#include "probe_stage.h"
#include "probe_control_receive.h"

namespace crprobe {
namespace {


// (cr_replay_probe.cpp:411-412), not an enlarged 192 KiB line.
constexpr std::size_t kMaxRequestBytes = 64 * 1024 + 1024;
constexpr std::size_t kMaxResponseBytes = 12 * 1024 * 1024;  // includes NUL, not wire newline

pthread_mutex_t g_server_mutex = PTHREAD_MUTEX_INITIALIZER;
bool g_server_worker_running = false;
std::atomic<std::uint16_t> g_port{0};
std::atomic<bool> g_listening{false};
std::atomic<std::uint64_t> g_start_ms{0};


// covers the in-process dispatch entry so both paths share the resident state.
pthread_mutex_t g_control_lane_mutex = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;

struct ControlLaneGuard {
  ControlLaneGuard() { pthread_mutex_lock(&g_control_lane_mutex); }
  ~ControlLaneGuard() { pthread_mutex_unlock(&g_control_lane_mutex); }
  ControlLaneGuard(const ControlLaneGuard &) = delete;
  ControlLaneGuard &operator=(const ControlLaneGuard &) = delete;
};

std::uint64_t now_ms() {
  struct timespec value = {};
  clock_gettime(CLOCK_MONOTONIC, &value);
  return static_cast<std::uint64_t>(value.tv_sec) * 1000ull + static_cast<std::uint64_t>(value.tv_nsec) / 1000000ull;
}

// Android cr_replay_probe.cpp:1882-1892 writes with send(..., MSG_NOSIGNAL).
// Darwin has no MSG_NOSIGNAL, so serve_connection installs the equivalent
// SO_NOSIGPIPE on every accepted socket before the first send_all call.
bool send_all(int fd, const char *data, std::size_t size) {
  std::size_t sent = 0;
  while (sent < size) {
    const ssize_t written = ::send(fd, data + sent, size - sent, 0);
    if (written > 0) {
      sent += static_cast<std::size_t>(written);
      continue;
    }
    if (written < 0 && errno == EINTR) continue;
    return false;
  }
  return true;
}

bool send_line(int fd, const char *payload) {
  return send_all(fd, payload, std::strlen(payload)) && send_all(fd, "\n", 1);
}

bool send_buffered_response(int fd, const char *payload, std::size_t capacity) {
  if (payload == nullptr || capacity == 0 || payload[0] == '\0') {
    return send_line(fd, "{\"ok\":false,\"error\":\"empty-response\"}");
  }
  const std::size_t length = strnlen(payload, capacity);
  if (length == capacity) {
    return send_line(fd, "{\"ok\":false,\"error\":\"response-buffer-overflow\"}");
  }
  return send_all(fd, payload, length) && send_all(fd, "\n", 1);
}

// Commands that the Android probe serves through its engine. They are answered
// with a fail-closed "engine-not-attached" until wave N+1 attaches the client.
const char *const kEngineCommands[] = {
    "configure",      "configure-native",    "status",       "multi-status",  "multi-stop",
    "touch",          "render",              "observe",      "observe-rich",  "observe-atomic",
    "reset",          "step",                "advance-native", "play",        "transition",
    "deploy",         "activate-ability",    "replay-schedule-card",         "replay-schedule-ability",
    "replay-schedule-status",                "replay-schedule-clear",        "inject",
    "speed",          "pause",               "resume",       "gate",          "batch-v1",
    "batch-zlib-v1",  "exit",              "engine-status",
    // G-56: probe-local normal-tick mailbox command surface.
    "normal-observe-status", "arm-normal-at", "await-normal-capture",
    "cancel-normal-capture", "observe-normal-at", "observe-normal-tick-at",
};

// Copies the whitespace-delimited first token so a 64 KiB `configure {...}`
// line is never echoed whole.
void first_token(const char *command, char *out, std::size_t capacity) {
  std::size_t used = 0;
  out[0] = '\0';
  if (command == nullptr) return;
  for (const char *cursor = command; *cursor && *cursor != ' ' && *cursor != '\t'; ++cursor) {
    if (used + 1 >= capacity) break;
    out[used++] = *cursor;
  }
  out[used] = '\0';
}

bool is_engine_command(const char *token) {
  for (const char *candidate : kEngineCommands) {
    if (std::strcmp(token, candidate) == 0) return true;
  }
  return false;
}

// G-56: the six normal-tick mailbox verbs are probe-local, so they are
// dispatched even while no client engine is attached (Android
// handle_control_command answers them before any match gate).
bool is_normal_tick_command(const char *token) {
  return std::strcmp(token, "normal-observe-status") == 0 ||
         std::strcmp(token, "arm-normal-at") == 0 ||
         std::strcmp(token, "await-normal-capture") == 0 ||
         std::strcmp(token, "cancel-normal-capture") == 0 ||
         std::strcmp(token, "observe-normal-at") == 0 ||
         std::strcmp(token, "observe-normal-tick-at") == 0;
}

void format_error(char *response, std::size_t response_size, const char *error, const char *command,
                  bool recognized) {
  std::size_t used = 0;
  char token[64] = {};
  first_token(command, token, sizeof(token));
  JsonWriter json(response, response_size, used);
  json.begin_object();
  json.field("ok", false);
  json.field("error", error);
  json.field("command", token);
  json.field("recognized", recognized);
  json.field("engineAttached", engine_attached());
  json.end_object();
  if (!json.good()) {
    std::snprintf(response, response_size, "{\"ok\":false,\"error\":\"response-buffer-overflow\"}");
  }
}

// ---------------------------------------------------------------------------
// task-59 calibration control (probe-only, NOT part of the frozen 12 methods).
//
// `diag-terminate <sigsegv|abort|exit0>` answers first, then terminates the
// client 300 ms later on a detached thread. It exists to CALIBRATE the harness's
// death detector: the same harness sees a real death and this deliberate one, and
// must tell them apart (signal vs. voluntary exit vs. we-killed-it). It is never
// used during an experiment run except as an explicitly labelled control.
// ---------------------------------------------------------------------------
volatile std::uintptr_t g_terminate_null_target = 0;

void *terminate_main(void *raw) {
  const int mode = static_cast<int>(reinterpret_cast<std::intptr_t>(raw));
  ::usleep(300 * 1000);
  if (mode == 0) {
    volatile int *target = reinterpret_cast<volatile int *>(static_cast<std::uintptr_t>(g_terminate_null_target));
    *target = 1;  // SIGSEGV
  } else if (mode == 1) {
    ::abort();  // SIGABRT
  } else {
    ::_exit(0);  // voluntary exit: no signal, no crash report
  }
  return nullptr;
}

bool format_stage_json(char *response, std::size_t response_size) {
  std::size_t used = 0;
  JsonWriter json(response, response_size, used);
  json.begin_object();
  json.field("ok", true);
  json.field("stageFile", stage_path());
  json.field("stageEnabled", stage_enabled());
  json.field("stageSignalFile", stage_signal_path());
  json.field("monotonicClock", "CLOCK_MONOTONIC");
  StageSignalState signals[8];
  const std::size_t count = stage_signal_states(signals, 8);
  json.begin_array("signalGuards");
  for (std::size_t index = 0; index < count; ++index) {
    json.element_object();
    json.field("signal", signals[index].name);
    json.field("number", static_cast<long long>(signals[index].number));
    json.field("queryOk", signals[index].query_ok);
    json.field("handlerIsOurs", signals[index].handler_is_ours);
    json.end_object();
  }
  json.end_array();
  json.end_object();
  return json.good();
}

void format_ping(char *response, std::size_t response_size) {
  std::size_t used = 0;
  JsonWriter json(response, response_size, used);
  json.begin_object();
  json.field("ok", true);
  json.field("pong", true);
  json.field("service", "crprobe-ios");
  json.field("protocol_version", kProtocolVersion);
  json.field("engineAttached", engine_attached());
  json.field("port", static_cast<unsigned>(server_port()));
  json.field("pid", static_cast<long long>(::getpid()));
  json.field("uptimeMs", server_uptime_ms());
  json.end_object();
  if (!json.good()) {
    std::snprintf(response, response_size, "{\"ok\":false,\"error\":\"response-buffer-overflow\"}");
  }
}


// probe_control_receive.{h,cpp} so the original capacity/EOF/trailing-byte



//
// Android parses `env <id> <verb>` before any other dispatch and answers
// multi-status/multi-stop/batch-* from the resident lane (cr_replay_probe.cpp:
// 6432-6467, 7899-7906). The resident entries frame and write their response
// directly to the client socket, so the caller must skip send_line().
//
// The engine half is installed at bootstrap by install_resident_host(); the
// adapter forwards to the same bridge primitives the single-match verbs use.
// When the engine is not attached every op fails closed inside the module;
// the route itself is live either way.
bool serve_resident_direct(int fd, const char *command) {
  if (command == nullptr) return false;
  std::int32_t slot_id = -1;
  const char *nested = nullptr;
  if (resident_parse_env_prefix(command, &slot_id, &nested)) {
    resident_handle_env_command(fd, slot_id, nested);
    return true;
  }
  char token[64] = {};
  first_token(command, token, sizeof(token));
  if (std::strcmp(token, "multi-status") == 0) {
    resident_send_multi_status(fd);
    return true;
  }
  if (std::strcmp(token, "multi-stop") == 0) {
    resident_stop_mode(fd);
    return true;
  }
  if (std::strcmp(token, "batch-v1") == 0) {
    resident_handle_batch_session(fd, false, false);
    return true;
  }
  if (std::strcmp(token, "batch-zlib-v1") == 0) {
    resident_handle_batch_session(fd, false, true);
    return true;
  }
  if (std::strcmp(token, "batch-fast-v1") == 0) {
    resident_handle_batch_session(fd, true, false);
    return true;
  }
  if (std::strcmp(token, "batch-fast-zlib-v1") == 0) {
    resident_handle_batch_session(fd, true, true);
    return true;
  }
  // Android's resident-mode gate for unprefixed verbs; false when inactive.
  return resident_reject_unprefixed(fd, command);
}

bool serve_persistent_session(int fd, char *response) {
  if (!send_line(fd, "{\"ok\":true,\"session\":\"control-session.v1\"}")) return false;
  for (;;) {
    // Android handle_persistent_control_session (7827-7844): a fresh 4096-byte
    // command buffer per iteration, no carry-over between recv chunks.
    char command[4096] = {};
    if (!receive_live_control_command(fd, command, sizeof(command))) return false;
    if (std::strcmp(command, "session-close") == 0) {
      send_line(fd, "{\"ok\":true,\"sessionClosed\":true}");
      return true;
    }
    bool resident_handled = false;
    {
      ControlLaneGuard lane;
      resident_handled = serve_resident_direct(fd, command);
      if (!resident_handled) {
        response[0] = '\0';
        dispatch_command(command, response, kMaxResponseBytes);
      }
    }
    if (resident_handled) continue;
    if (!send_buffered_response(fd, response, kMaxResponseBytes)) return false;
  }
}

void serve_connection(int fd) {
  const int one = 1;
  ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
  ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

  char *response = static_cast<char *>(std::malloc(kMaxResponseBytes));
  char *command = static_cast<char *>(std::malloc(kMaxRequestBytes));
  if (command == nullptr || response == nullptr) {
    std::free(command);
    std::free(response);
    send_line(fd, "{\"ok\":false,\"error\":\"out-of-memory\"}");
    return;
  }

  // Android run_control_server one-shot reader (7880-7896): EOF serves the
  // accumulated partial line and a full buffer serves the truncated command.
  receive_control_request_once(fd, command, kMaxRequestBytes);
  if (std::strcmp(command, "session-v1") == 0) {
    serve_persistent_session(fd, response);
  } else {
    bool resident_handled = false;
    {
      ControlLaneGuard lane;
      resident_handled = serve_resident_direct(fd, command);
      if (!resident_handled) {
        response[0] = '\0';
        dispatch_command(command, response, kMaxResponseBytes);
      }
    }
    if (!resident_handled) send_buffered_response(fd, response, kMaxResponseBytes);
  }
  std::free(response);
  std::free(command);
}


void run_control_server(std::uint16_t port) {
  const int server_fd = ::socket(AF_INET, SOCK_STREAM, 0);
  if (server_fd < 0) {
    CRPROBE_LOGE("socket() failed errno=%d", errno);
    return;
  }
  const int one = 1;
  ::setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  ::setsockopt(server_fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));

  struct sockaddr_in address = {};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = htons(port);
  if (::bind(server_fd, reinterpret_cast<const struct sockaddr *>(&address), sizeof(address)) != 0) {
    CRPROBE_LOGE("bind(127.0.0.1:%u) failed errno=%d", static_cast<unsigned>(port), errno);
    ::close(server_fd);
    return;
  }
  if (::listen(server_fd, 4) != 0) {
    CRPROBE_LOGE("listen() failed errno=%d", errno);
    ::close(server_fd);
    return;
  }

  g_port.store(port, std::memory_order_relaxed);
  g_start_ms.store(now_ms(), std::memory_order_relaxed);
  g_listening.store(true, std::memory_order_release);
  CRPROBE_LOGI("control server listening on 127.0.0.1:%u pid=%d protocol=%s", static_cast<unsigned>(port),
               static_cast<int>(::getpid()), kProtocolVersion);

  for (;;) {
    const int client_fd = ::accept(server_fd, nullptr, nullptr);
    if (client_fd < 0) {
      if (errno == EINTR) continue;
      CRPROBE_LOGE("accept() failed errno=%d", errno);
      break;
    }
    serve_connection(client_fd);
    ::shutdown(client_fd, SHUT_RDWR);
    ::close(client_fd);
  }
  g_listening.store(false, std::memory_order_release);
  ::close(server_fd);
  g_port.store(0, std::memory_order_relaxed);
  g_start_ms.store(0, std::memory_order_relaxed);
}


void *control_server_main(void *raw_port) {
  pthread_setname_np("crprobe-ios-control");
  run_control_server(static_cast<std::uint16_t>(reinterpret_cast<std::uintptr_t>(raw_port)));
  pthread_mutex_lock(&g_server_mutex);
  g_server_worker_running = false;
  pthread_mutex_unlock(&g_server_mutex);
  return nullptr;
}

}  // namespace

void control_lane_lock() { pthread_mutex_lock(&g_control_lane_mutex); }
void control_lane_unlock() { pthread_mutex_unlock(&g_control_lane_mutex); }

bool server_listening() { return g_listening.load(std::memory_order_acquire); }

std::uint16_t server_port() {
  return server_listening() ? g_port.load(std::memory_order_relaxed) : 0;
}

std::uint64_t server_uptime_ms() {
  const std::uint64_t started = server_listening() ? g_start_ms.load(std::memory_order_relaxed) : 0;
  return started == 0 ? 0 : now_ms() - started;
}


int server_start(std::uint16_t port) {
  if (!runner_carrier_latch_ready()) {
    CRPROBE_LOGE("control server refused: carrier latch is not closed");
    return 3;
  }
  pthread_mutex_lock(&g_server_mutex);
  if (g_server_worker_running) {
    pthread_mutex_unlock(&g_server_mutex);
    return 0;
  }
  pthread_t thread = {};
  const int error = pthread_create(&thread, nullptr, &control_server_main,
                                   reinterpret_cast<void *>(static_cast<std::uintptr_t>(port)));
  if (error != 0) {
    CRPROBE_LOGE("pthread_create(control server) failed: %d", error);
    pthread_mutex_unlock(&g_server_mutex);
    return 2;
  }
  g_server_worker_running = true;
  pthread_detach(thread);
  pthread_mutex_unlock(&g_server_mutex);
  return 0;
}

// iOS counterpart of Android handle_control_command (cr_replay_probe.cpp:6778-7803).
// Live install/call path: serve_connection :260/:293 -> dispatch_command :400;
// engine verbs then route through engine_dispatch :629 (bridge :10956+).
void dispatch_command(const char *command, char *response, std::size_t response_size) {
  if (response == nullptr || response_size < 64) return;
  if (command == nullptr || *command == '\0') {
    format_error(response, response_size, "empty-command", "", false);
    return;
  }
  
  // handle_engine_instance_command first (cr_replay_probe.cpp:6788), before any
  // match or attachment gate, so the engine-instance identity verb answers even
  // while no client engine is attached. Only the exact token is consumed.
  if (engine_instance_status_command(command, response, response_size)) return;
  // Android cr_replay_probe.cpp:6797-6830 multi-status/multi-stop. iOS has no
  // resident multi-match mode (the engine owns one live scene), so both answer
  // the same legacy-headless shape the Android probe returns when resident mode
  // is not active. They are handled here, before the engine dispatch, so they
  // stay available while a match is configured.
  if (std::strcmp(command, "multi-status") == 0) {
    std::size_t used = 0;
    JsonWriter json(response, response_size, used);
    json.begin_object();
    json.field("ok", true);
    json.field("mode", "legacy-headless");
    json.field("capacity", 16);
    json.field("occupied", 0);
    json.field("active", false);
    json.begin_array("slots");
    json.end_array();
    json.end_object();
    if (json.good()) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strcmp(command, "multi-stop") == 0) {
    std::size_t used = 0;
    JsonWriter json(response, response_size, used);
    json.begin_object();
    json.field("ok", true);
    json.field("mode", "legacy-headless");
    json.field("active", false);
    json.end_object();
    if (json.good()) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strcmp(command, "normal-scene-sample-reset") == 0) {
    
    // attachment gate.
    if (engine_normal_scene_sample_reset_json(response, response_size)) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strcmp(command, "attest") == 0) {
    // Android handle_control_command:7051-7057 has no carrier-latch
    // precondition: attestation reports the real installed/ready=false fields.
    if (format_attestation_response(response, response_size)) return;
    format_error(response, response_size, "could-not-collect-attestation", command, true);
    return;
  }
  if (std::strcmp(command, "ping") == 0) {
    format_ping(response, response_size);
    return;
  }
  // Probe-only diagnostics (NOT part of the frozen 12-method surface). They are
  // always available, attached or not, so task-10 can ask a live client which
  // anchors are still missing.
  if (std::strcmp(command, "bridge") == 0) {
    if (bridge_status_json(response, response_size)) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strcmp(command, "gaps") == 0) {
    if (bridge_gaps_json(response, response_size)) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strcmp(command, "selfmatch-dryrun") == 0) {
    if (selfmatch_dry_run_json(response, response_size)) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strncmp(command, "selfmatch", 9) == 0 && (command[9] == '\0' || command[9] == ' ')) {
    if (selfmatch_run_json(command + 9, response, response_size)) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strncmp(command, "loc-sources", 11) == 0) {
    const char *args = command + 11;
    while (*args == ' ' || *args == '\t') ++args;
    if (selfmatch_locations_json(args, response, response_size)) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strcmp(command, "stage") == 0) {
    if (format_stage_json(response, response_size)) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strcmp(command, "stage-rearm") == 0) {
    const std::size_t rearmed = stage_rearm_signal_guards();
    std::size_t used = 0;
    JsonWriter json(response, response_size, used);
    json.begin_object();
    json.field("ok", true);
    json.field("rearmed", static_cast<long long>(rearmed));
    json.field("stageSignalFile", stage_signal_path());
    json.field("note", "the probe's fatal-signal guards are (re)installed; a takeover by the app's own crash "
                       "reporter is recorded in the marker file");
    json.end_object();
    if (json.good()) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strncmp(command, "diag-terminate", 14) == 0) {
    const char *mode = command + 14;
    while (*mode == ' ' || *mode == '\t') ++mode;
    int which = 0;
    const char *label = "sigsegv";
    if (std::strcmp(mode, "abort") == 0) {
      which = 1;
      label = "abort";
    } else if (std::strcmp(mode, "exit0") == 0 || std::strcmp(mode, "exit") == 0) {
      which = 2;
      label = "exit0";
    } else if (std::strcmp(mode, "sigsegv") != 0) {
      format_error(response, response_size, "diag-terminate-usage", command, true);
      return;
    }
    stage_note("0", "diag-terminate", label);
    std::size_t used = 0;
    JsonWriter json(response, response_size, used);
    json.begin_object();
    json.field("ok", true);
    json.field("controlExperiment", true);
    json.field("terminating", label);
    json.field("delayMs", 300);
    json.field("pid", static_cast<long long>(::getpid()));
    json.field("stageFile", stage_path());
    json.field("note", "the reply is sent first; the client then terminates itself 300 ms later so the harness's "
                       "death detector can be calibrated against a KNOWN death mode");
    json.end_object();
    if (!json.good()) {
      format_error(response, response_size, "diagnostic-failed", command, true);
      return;
    }
    pthread_t thread = {};
    if (pthread_create(&thread, nullptr, &terminate_main, reinterpret_cast<void *>(static_cast<std::intptr_t>(which))) ==
        0) {
      pthread_detach(thread);
    }
    return;
  }
  if (std::strcmp(command, "observe-criteria") == 0) {
    if (observe_criteria_json(response, response_size)) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strcmp(command, "observe-atomic-criteria") == 0) {
    if (observe_atomic_criteria_json(response, response_size)) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strcmp(command, "observe-fixture") == 0) {
    if (observe_fixture_status_json(response, response_size)) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strcmp(command, "call-selftest") == 0) {
    if (bridge_call_selftest_json(response, response_size)) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strncmp(command, "read-u64", 8) == 0) {
    const char *spec = command + 8;
    while (*spec == ' ' || *spec == '\t') ++spec;
    if (bridge_read_json(*spec != '\0' ? spec : nullptr, response, response_size)) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strncmp(command, "read-u8 ", 8) == 0 || std::strncmp(command, "read-u32 ", 9) == 0) {
    // Width-explicit read of an arbitrary address (the engine has 1-byte fields).
    const bool is_u8 = command[5] == 'u' && command[6] == '8';
    const char *spec = command + (is_u8 ? 8 : 9);
    while (*spec == ' ' || *spec == '\t') ++spec;
    std::uint64_t address = std::strtoull(spec, nullptr, 0);
    const char *reason = "";
    std::uint64_t value = 0;
    bool ok = false;
    if (is_u8) {
      std::uint8_t byte = 0;
      ok = read_u8(address, &byte);
      value = byte;
      if (!ok) reason = "read-failed";
    } else {
      std::uint32_t word = 0;
      ok = read_u32(address, &word);
      value = word;
      if (!ok) reason = "read-failed";
    }
    std::size_t used = 0;
    JsonWriter json(response, response_size, used);
    json.begin_object();
    json.field("ok", ok);
    json.field("width", static_cast<long long>(is_u8 ? 1 : 4));
    json.field("address", static_cast<unsigned long long>(address));
    if (ok) json.field("value", static_cast<unsigned long long>(value));
    else json.field("error", reason);
    json.end_object();
    if (json.good()) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strncmp(command, "read-field ", 11) == 0) {
    // read-field <anchor> <width> <base-hex>
    char anchor[128] = {};
    unsigned long width = 0;
    char base_text[64] = {};
    if (std::sscanf(command + 11, "%127s %lu %63s", anchor, &width, base_text) == 3) {
      const std::uint64_t base = std::strtoull(base_text, nullptr, 0);
      if (bridge_read_field_json(anchor, static_cast<std::size_t>(width), base, response, response_size)) return;
    }
    format_error(response, response_size, "read-field-usage", command, true);
    return;
  }
  if (std::strncmp(command, "call-anchor ", 12) == 0) {
    const char *anchor = command + 12;
    while (*anchor == ' ' || *anchor == '\t') ++anchor;
    if (bridge_call_anchor_json(anchor, response, response_size)) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strcmp(command, "width-selftest") == 0) {
    if (bridge_width_selftest_json(response, response_size)) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (std::strncmp(command, "ptr-probe", 9) == 0) {
    const char *spec = command + 9;
    while (*spec == ' ' || *spec == '\t') ++spec;
    if (bridge_pointer_probe_json(*spec != '\0' ? spec : nullptr, response, response_size)) return;
    format_error(response, response_size, "diagnostic-failed", command, true);
    return;
  }
  if (engine_attached() && eta_combat_command(command, response, response_size)) return;
  char token[64] = {};
  first_token(command, token, sizeof(token));
  // status is not attachment-gated on Android: it reports the empty state with
  // ok=true (cr_replay_probe.cpp:7059).
  const bool status_verb = std::strcmp(token, "status") == 0;
  if ((engine_attached() || is_normal_tick_command(token) || status_verb) &&
      engine_dispatch(command, response, response_size)) {
    return;
  }
  const bool recognized = is_engine_command(token);
  if (recognized) {
    // Every engine-backed method stays fail-closed until the client engine is
    // attached; the wire error string is part of the host contract.
    format_error(response, response_size, "engine-not-attached", command, true);
    return;
  }
  // Android cr_replay_probe.cpp:7792-7802 returns the command list for an
  // unknown token instead of an attachment error.
  format_error(response, response_size,
               "commands: configure REPLAY_JSON, configure-native REPLAY_JSON, player-local-status, "
               "normal-scene-sample-reset, player-local-deploy OWNER CARD_ID X Y, player-local-hand OWNER "
               "HAND_INDEX X Y, status, attest, touch status, render on|off|status, observe, observe-rich, "
               "observe-atomic, session-v1, reset, step N, advance-native N, play DELAY ADVANCE COUNT [OWNER "
               "HAND_INDEX X Y]..., transition DELAY ADVANCE COUNT [PLAYER CARD PD X Y]..., deploy PLAYER CARD "
               "PD X Y [DELAY], activate-ability OWNER OBJECT_INDEX SECONDARY_INDEX [DELAY], "
               "replay-schedule-card OWNER CARD_ID X Y EXECUTE_TICK, replay-schedule-ability OWNER NAME_HINTS "
               "EXECUTE_TICK, replay-schedule-status SEQUENCE, replay-schedule-clear, inject JSON, speed "
               "0.25|0.5|1|2|4, pause, resume",
               command, false);
}

}  // namespace crprobe
