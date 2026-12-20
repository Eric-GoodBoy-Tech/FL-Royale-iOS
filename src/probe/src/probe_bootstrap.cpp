#include "probe_bootstrap.h"

#include <dlfcn.h>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <unistd.h>
#if defined(FIRSTLIGHT_LOCAL_APP)
#include <cerrno>
#include <sys/socket.h>
#endif

#include "probe_engine_bridge.h"
#include "probe_local_engine_hooks.h"
#include "probe_battle_picker_bridge.h"
#include "probe_buildtime_patch_generated.h"
#include "probe_local_state.h"
#include "probe_local_session.h"
#include "probe_replay.h"
#include "probe_main_battle_button_observer.h"
#include "probe_log.h"
#include "probe_protocol.h"
#include "probe_server.h"
#include "probe_cold_home_scene.h"
#include "probe_cold_clone_adapter.h"
#include "probe_stage.h"
#include "probe_resident_host.h"
#include "probe_observe.h"
#include <cstdio>
#include <atomic>

#include "probe_hook.h"
#include "probe_hook.h"
#include "probe_attestation.h"
#include "probe_native_step_carrier.h"

namespace {

pthread_once_t g_bootstrap_once = PTHREAD_ONCE_INIT;
int g_bootstrap_rc = 1;

#if defined(FIRSTLIGHT_LOCAL_APP)
// The Android product removes INTERNET before the stock client runs
// (tools/patch_local_runtime.py:63-68). Deny Internet sockets at the same
// acquisition boundary when dyld binds the local product's imports.
int local_app_socket(int domain, int type, int protocol) {
  if (domain != AF_INET && domain != AF_INET6) return ::socket(domain, type, protocol);
  static std::atomic<unsigned> denied{0};
  if (denied.fetch_add(1, std::memory_order_relaxed) == 0) {
    CRPROBE_LOGI("local-app offline socket refused family=%d", domain);
  }
  errno = EPERM;
  return -1;
}

__attribute__((used, section("__DATA,__interpose")))
static const decltype(&::socket) kLocalAppSocketInterpose[] = {&local_app_socket, &::socket};
#endif

// ---------------------------------------------------------------------------
// AppKit automatic-termination hold (task-59, DECLARED CONTROL).
//
// Evidence: in run D1 the client was launched with `open -g -n` (window on an
// invisible space => "No windows open yet") and AppKit enabled automatic
// termination at t+0.8 s; at t+12.6 s it logged "Attempting sudden termination
// (1st attempt)" and exited the process cleanly on its own -- with no probe
// command involved. That is a confound for every measurement that needs the
// client to stay up for more than a few seconds.
//
// When CRPROBE_HOLD_AUTOTERMINATION=1 is passed by the harness, this calls the
// DOCUMENTED Foundation API NSDisableAutomaticTermination(reason) (resolved with
// dlsym; the app already links Foundation/AppKit). It does not touch the engine,
// does not inject anything, and fails open: the outcome is written to the stage
// marker file either way.
// ---------------------------------------------------------------------------

typedef void (*DisableAutomaticTerminationFn)(void *reason);
typedef void *(*ObjcGetClassFn)(const char *name);
typedef void *(*SelRegisterNameFn)(const char *name);
typedef void *(*ObjcMsgSendStrFn)(void *receiver, void *selector, const char *argument);

void hold_automatic_termination() {
  const char *enabled = std::getenv("CRPROBE_HOLD_AUTOTERMINATION");
  if (enabled == nullptr || *enabled == '\0' || std::strcmp(enabled, "0") == 0) return;
  // AppKit may or may not be in RTLD_DEFAULT's scope for a Catalyst app, so try
  // the documented name, the underscore-prefixed variant, and an explicit
  // dlopen of AppKit before giving up.
  DisableAutomaticTerminationFn disable_fn = nullptr;
  const char *names[] = {"NSDisableAutomaticTermination", "_NSDisableAutomaticTermination",
                         "NSDisableSuddenTermination", "_NSDisableSuddenTermination"};
  for (const char *candidate : names) {
    disable_fn = reinterpret_cast<DisableAutomaticTerminationFn>(dlsym(RTLD_DEFAULT, candidate));
    if (disable_fn != nullptr) break;
  }
  if (disable_fn == nullptr) {
    void *appkit = dlopen("/System/Library/Frameworks/AppKit.framework/AppKit", RTLD_NOW | RTLD_GLOBAL);
    for (const char *candidate : names) {
      disable_fn = reinterpret_cast<DisableAutomaticTerminationFn>(dlsym(appkit, candidate));
      if (disable_fn != nullptr) break;
    }
  }
  ObjcGetClassFn get_class = reinterpret_cast<ObjcGetClassFn>(dlsym(RTLD_DEFAULT, "objc_getClass"));
  SelRegisterNameFn register_sel = reinterpret_cast<SelRegisterNameFn>(dlsym(RTLD_DEFAULT, "sel_registerName"));
  ObjcMsgSendStrFn msg_send = reinterpret_cast<ObjcMsgSendStrFn>(dlsym(RTLD_DEFAULT, "objc_msgSend"));
  if (disable_fn == nullptr || get_class == nullptr || register_sel == nullptr || msg_send == nullptr) {
    crprobe::stage_note("0", "hold-autotermination",
               "unavailable (NSDisableAutomaticTermination/objc runtime not resolvable); the client keeps the "
               "OS default lifetime");
    return;
  }
  void *nsstring_class = get_class("NSString");
  void *selector = register_sel("stringWithUTF8String:");
  if (nsstring_class == nullptr || selector == nullptr) {
    crprobe::stage_note("0", "hold-autotermination", "unavailable (NSString/selector missing)");
    return;
  }
  void *reason = msg_send(nsstring_class, selector, "crprobe-e2e3: keep the client up for the experiment");
  disable_fn(reason);
  crprobe::stage_note("0", "hold-autotermination",
             "NSDisableAutomaticTermination(reason) called: the OS may no longer quit this client on its own "
             "while the experiment runs");
  CRPROBE_LOGI("hold-autotermination: NSDisableAutomaticTermination called");
}

#if !defined(FIRSTLIGHT_LOCAL_APP)
std::uint16_t selected_port() {
  // Diagnostic-only listener override. The product shape ignores it and uses
  // the original g_engine_instance_port value from initialize_engine_instance.
  const char *value = std::getenv("CRPROBE_IOS_PORT");
  if (value == nullptr || *value == '\0') value = std::getenv("CR_CONTROL_PORT");
  if (value != nullptr && *value != '\0') {
    const long parsed = std::strtol(value, nullptr, 10);
    if (parsed > 0 && parsed < 65536) return static_cast<std::uint16_t>(parsed);
    CRPROBE_LOGE("ignoring invalid control port %s", value);
  }
  return crprobe::engine_instance_port();
}
#endif

// ---------------------------------------------------------------------------
// CU-000176 runner-hook carriers (B14-C04)
// ---------------------------------------------------------------------------
// Android installs a nine-entry runner_hooks table in install_hooks()
// (cr_replay_probe.cpp:9194-9219, installed at :9220): entries 1,2,4,5,6,7,8
// are the seven build-time carriers below, entry 3 is the build-time setter
// slot and entry 9 is the B01 native-step carrier. Each cave tail-calls the
// adapter with the entry's own ABI (x0-x7/SP/LR untouched) and the cave
// trampoline replays the displaced prologue word and continues at site+4, so
// the stock body runs exactly once. The adapters are the install/binding half;
// the Android hook bodies (CU-000155/166-171/174) remain with their own CUs.
// A zero slot is a plain `b` to the trampoline, so an unpatched image is stock.
enum RunnerIndex {
  kRunnerNativeReplay = 0,
  kRunnerReplayJsonSetter = 1,
  kRunnerControllerLifecycle = 2,
  kRunnerControllerFullUpdate = 3,
  kRunnerControllerClock = 4,
  kRunnerControllerAlternateUpdate = 5,
  kRunnerGameStateLoad = 6,
};

struct RunnerCarrierState {
  std::atomic<std::uint64_t> entries{0};
  std::atomic<std::uint64_t> stock_calls{0};
  std::atomic<std::uint64_t> trampoline{0};
  bool installed = false;
  bool published = false;
};
RunnerCarrierState g_runner_state[crprobe::buildtime_patch::kRunnerCarrierCount];

std::uint32_t runner_fnv1a32(const std::uint8_t *bytes, std::size_t size) {
  std::uint32_t value = 0x811C9DC5u;
  for (std::size_t index = 0; index < size; ++index) {
    value ^= bytes[index];
    value *= 0x01000193u;
  }
  return value;
}

// The stamped cave (code, magic8, schema, FNV-1a-32), same shape as
// probe_hook.h's authority/setter verification but per generated carrier.
bool runner_cave_ok(std::uint64_t base, const crprobe::buildtime_patch::RunnerHookCarrier &carrier) {
  std::uint8_t stamp[16] = {};
  if (!crprobe::read_bytes(base + carrier.cave_offset + crprobe::buildtime_patch::kRunnerCaveStampOffset,
                           stamp, sizeof(stamp))) return false;
  if (std::memcmp(stamp, carrier.magic, 8) != 0) return false;
  std::uint32_t schema = 0, crc = 0;
  std::memcpy(&schema, stamp + 8, sizeof(schema));
  std::memcpy(&crc, stamp + 12, sizeof(crc));
  if (schema != crprobe::buildtime_patch::kSchema || crc != carrier.cave_code_fnv1a32) return false;
  std::uint8_t code[crprobe::buildtime_patch::kRunnerCaveCodeSize] = {};
  if (!crprobe::read_bytes(base + carrier.cave_offset, code, sizeof(code))) return false;
  return runner_fnv1a32(code, sizeof(code)) == crc;
}

// Adapters: entry counter, then the Android hook body with the cave trampoline
// as `original`. The trampoline is published before the slot, so a nonzero
// slot always has a valid target; the null guard only covers a corrupt write.
// Entry 2 keeps its own body (CU-000155: LOGI + original).
extern "C" void crprobe_runner_native_replay(void *owner, void *battle, void *command_array) {
  RunnerCarrierState &state = g_runner_state[kRunnerNativeReplay];
  state.entries.fetch_add(1, std::memory_order_relaxed);
  const auto original = reinterpret_cast<void (*)(void *, void *, void *)>(
      state.trampoline.load(std::memory_order_acquire));
  if (original == nullptr) return;
  if (crprobe::crprobe_runner_native_replay_body(owner, battle, command_array, original)) {
    state.stock_calls.fetch_add(1, std::memory_order_relaxed);
  }
}

extern "C" void crprobe_runner_replay_json_setter(void *self, void *payload) {
  RunnerCarrierState &state = g_runner_state[kRunnerReplayJsonSetter];
  state.entries.fetch_add(1, std::memory_order_relaxed);
  const auto original = reinterpret_cast<void (*)(void *, void *)>(
      state.trampoline.load(std::memory_order_acquire));
  if (original == nullptr) return;
  state.stock_calls.fetch_add(1, std::memory_order_relaxed);
  // CU-000155 body: LOGI + original (cr_replay_probe.cpp:7937-7940).
  CRPROBE_LOGI("replay setter called: self=%p payload=%p", self, payload);
  original(self, payload);
}

extern "C" void crprobe_runner_controller_lifecycle(void *controller) {
  RunnerCarrierState &state = g_runner_state[kRunnerControllerLifecycle];
  state.entries.fetch_add(1, std::memory_order_relaxed);
  const auto original = reinterpret_cast<void (*)(void *)>(
      state.trampoline.load(std::memory_order_acquire));
  if (original == nullptr) return;
  state.stock_calls.fetch_add(1, std::memory_order_relaxed);
  crprobe::crprobe_runner_lifecycle_body(controller, original);
}

extern "C" void crprobe_runner_controller_full_update(void *controller, float delta_seconds) {
  RunnerCarrierState &state = g_runner_state[kRunnerControllerFullUpdate];
  state.entries.fetch_add(1, std::memory_order_relaxed);
  const auto original = reinterpret_cast<void (*)(void *, float)>(
      state.trampoline.load(std::memory_order_acquire));
  if (original == nullptr) return;
  state.stock_calls.fetch_add(1, std::memory_order_relaxed);
  (void)crprobe::crprobe_runner_full_update_body(controller, delta_seconds, original);
}

extern "C" void crprobe_runner_controller_clock(void *controller, float delta_seconds) {
  RunnerCarrierState &state = g_runner_state[kRunnerControllerClock];
  state.entries.fetch_add(1, std::memory_order_relaxed);
  const auto original = reinterpret_cast<void (*)(void *, float)>(
      state.trampoline.load(std::memory_order_acquire));
  if (original == nullptr) return;
  state.stock_calls.fetch_add(1, std::memory_order_relaxed);
  crprobe::crprobe_runner_clock_body(controller, delta_seconds, original);
}

extern "C" void crprobe_runner_controller_alternate_update(void *controller, float delta_seconds) {
  RunnerCarrierState &state = g_runner_state[kRunnerControllerAlternateUpdate];
  state.entries.fetch_add(1, std::memory_order_relaxed);
  const auto original = reinterpret_cast<void (*)(void *, float)>(
      state.trampoline.load(std::memory_order_acquire));
  if (original == nullptr) return;
  state.stock_calls.fetch_add(1, std::memory_order_relaxed);
  (void)crprobe::crprobe_runner_alternate_update_body(controller, delta_seconds, original);
}

extern "C" void crprobe_runner_game_state_load(void *manager, void *battle, void *command_array,
                                                void *auxiliary) {
  RunnerCarrierState &state = g_runner_state[kRunnerGameStateLoad];
  state.entries.fetch_add(1, std::memory_order_relaxed);
  const auto original = reinterpret_cast<void (*)(void *, void *, void *, void *)>(
      state.trampoline.load(std::memory_order_acquire));
  if (original == nullptr) return;
  state.stock_calls.fetch_add(1, std::memory_order_relaxed);
  crprobe::crprobe_runner_game_state_load_body(manager, battle, command_array, auxiliary, original);
}

const void *const kRunnerAdapters[crprobe::buildtime_patch::kRunnerCarrierCount] = {
    reinterpret_cast<const void *>(&crprobe_runner_native_replay),
    reinterpret_cast<const void *>(&crprobe_runner_replay_json_setter),
    reinterpret_cast<const void *>(&crprobe_runner_controller_lifecycle),
    reinterpret_cast<const void *>(&crprobe_runner_controller_full_update),
    reinterpret_cast<const void *>(&crprobe_runner_controller_clock),
    reinterpret_cast<const void *>(&crprobe_runner_controller_alternate_update),
    reinterpret_cast<const void *>(&crprobe_runner_game_state_load),
};

bool install_runner_carriers(std::uint64_t base) {
  if (base == 0) return false;
  bool all = true;
  for (std::size_t index = 0; index < crprobe::buildtime_patch::kRunnerCarrierCount; ++index) {
    const crprobe::buildtime_patch::RunnerHookCarrier &carrier = crprobe::buildtime_patch::kRunnerHookCarriers[index];
    std::uint32_t site = 0, continuation = 0;
    if (!crprobe::read_u32(base + carrier.site_offset, &site) || site != carrier.site_word ||
        !crprobe::read_u32(base + carrier.site_offset + 4, &continuation) ||
        continuation != carrier.continuation_word || !runner_cave_ok(base, carrier)) {
      all = false;
      continue;
    }
    bool mapped = false, readable = false, writable = false, executable = false;
    if (!crprobe::address_region_facts(base + carrier.slot_offset, &mapped, &readable, &writable,
                                       &executable) ||
        !mapped || !readable || !writable || executable) {
      all = false;
      continue;
    }
    g_runner_state[index].trampoline.store(
        base + carrier.cave_offset + crprobe::buildtime_patch::kRunnerStockTrampolineOffset,
        std::memory_order_release);
    const std::uint64_t callback = reinterpret_cast<std::uint64_t>(kRunnerAdapters[index]);
    std::uint64_t existing = 0;
    if (!crprobe::read_u64(base + carrier.slot_offset, &existing) ||
        (existing != 0 && existing != callback)) {
      all = false;
      continue;
    }
    if (existing == 0) {
      std::memcpy(reinterpret_cast<void *>(static_cast<std::uintptr_t>(base + carrier.slot_offset)),
                  &callback, sizeof(callback));
    }
    std::uint64_t actual = 0;
    if (!crprobe::read_u64(base + carrier.slot_offset, &actual) || actual != callback) {
      all = false;
      continue;
    }
    g_runner_state[index].installed = true;
    g_runner_state[index].published = true;
  }
  return all;
}

// Entries 3 and 9 keep their existing carriers; the receipts verify the same
// bytes the runtime publisher checks, never a fabricated state.
bool runner_setter_carrier(std::uint64_t base) {
  std::uint32_t word = 0;
  if (!crprobe::read_u32(base + crprobe::buildtime_patch::kSetterSiteOffset, &word) ||
      word != crprobe::buildtime_patch::kSetterSiteWord) return false;
  return crprobe::verify_native_hook_cave(base);
}

bool runner_native_step_carrier(std::uint64_t base) {
  std::uint32_t entry = 0, cave_word = 0, continuation = 0;
  const auto delta = static_cast<std::int64_t>(crprobe::native_step_carrier::kCave) -
                     static_cast<std::int64_t>(crprobe::native_step_carrier::kEntry);
  const std::uint32_t expected = 0x14000000u | (static_cast<std::uint32_t>(delta >> 2) & 0x3ffffffu);
  if (!crprobe::read_u32(base + crprobe::native_step_carrier::kEntry, &entry) || entry != expected) return false;
  if (!crprobe::read_u32(base + crprobe::native_step_carrier::kCave + 0x20, &cave_word) ||
      cave_word != crprobe::native_step_carrier::kOriginal) return false;
  const auto back = static_cast<std::int64_t>(crprobe::native_step_carrier::kEntry + 4) -
                     static_cast<std::int64_t>(crprobe::native_step_carrier::kCave + 36);
  const std::uint32_t expected_branch = 0x14000000u | (static_cast<std::uint32_t>(back >> 2) & 0x3ffffffu);
  if (!crprobe::read_u32(base + crprobe::native_step_carrier::kCave + 0x24, &continuation)) return false;
  return continuation == expected_branch;
}

crprobe::InstallHooksReceipt runner_install_receipt(std::uint64_t base) {
  crprobe::InstallHooksReceipt receipt = {};
  receipt.runner_total = 9;
  if (base == 0) return receipt;
  for (std::size_t index = 0; index < crprobe::buildtime_patch::kRunnerCarrierCount; ++index) {
    if (g_runner_state[index].published) ++receipt.runner_published;
    if (g_runner_state[index].installed) ++receipt.runner_installed;
  }
  if (runner_setter_carrier(base) && crprobe::offline_error_suppression_armed()) {
    ++receipt.runner_installed;
    ++receipt.runner_published;
  }
  if (runner_native_step_carrier(base) && crprobe::probe_native_step_carrier_published()) {
    ++receipt.runner_installed;
    ++receipt.runner_published;
  }
  receipt.runner_table_ok = receipt.runner_installed == receipt.runner_total &&
                            receipt.runner_published == receipt.runner_total;
  return receipt;
}

crprobe::InstallHooksReceipt install_hooks_impl(std::uint64_t base) {
  if (base != 0) (void)install_runner_carriers(base);
  return runner_install_receipt(base);
}

// B-38 runtime gate: Android verify_native_hook_table (probe_hook.h:36-46) is
// reached from install_hooks at initialize_probe_runtime_once (cr_replay_probe.cpp
// :9319-9331). iOS has no libg/install_inline_hook, so the same ordered-table
// verification runs once against the live main image BEFORE server_start (C13
// install -> latch -> serve) and reports (never fabricates) whether the two
// build-time sites are armed.
void report_hook_table_registration() {
  crprobe::EngineImage image = {};
  crprobe::engine_image(&image);
  static const crprobe::NativeHookSite kSites[] = {
      {crprobe::buildtime_patch::kAuthoritySiteOffset, crprobe::buildtime_patch::kAuthoritySiteWord, "authority"},
      {crprobe::buildtime_patch::kSetterSiteOffset, crprobe::buildtime_patch::kSetterSiteWord, "setter"},
      {crprobe::buildtime_patch::kColdHomeUpdateSiteOffset,
       crprobe::buildtime_patch::kColdHomeUpdateSiteWord, "home-update"},
  };
  const std::size_t count = sizeof(kSites) / sizeof(kSites[0]);
  const std::size_t matched = image.located ? crprobe::count_native_hook_table(image.base, kSites, count) : 0;
  const bool table_ok = image.located && matched == count;
  const bool cave_ok = image.located && crprobe::verify_native_hook_cave(image.base);
  char note[192] = {};
  std::snprintf(note, sizeof(note),
                "main=%s sites=%zu/%zu cave=%d table=%s (Android probe_hook.h:36-46)",
                image.located ? "located" : "absent", matched, count, cave_ok ? 1 : 0,
                table_ok ? "verified" : "fail-closed");
  CRPROBE_LOGI("hook-table registration: %s", note);
  crprobe::stage_note("0", "hook-table-registration", note);
  // CU-000176: the nine-entry runner_hooks table (Android :9194-9219).
  std::size_t runner_shape = 0;
  if (image.located) {
    for (std::size_t index = 0; index < crprobe::buildtime_patch::kRunnerCarrierCount; ++index) {
      const crprobe::buildtime_patch::RunnerHookCarrier &carrier =
          crprobe::buildtime_patch::kRunnerHookCarriers[index];
      std::uint32_t site = 0;
      if (crprobe::read_u32(image.base + carrier.site_offset, &site) && site == carrier.site_word &&
          runner_cave_ok(image.base, carrier)) ++runner_shape;
    }
    if (runner_setter_carrier(image.base)) ++runner_shape;
    if (runner_native_step_carrier(image.base)) ++runner_shape;
  }
  const auto receipt = runner_install_receipt(image.base);
  char runner_note[192] = {};
  std::snprintf(runner_note, sizeof(runner_note),
                "runner-hooks=%u/%u published=%u shape=%zu/9 table=%s (Android runner_hooks:9194-9219)",
                receipt.runner_installed, receipt.runner_total, receipt.runner_published,
                runner_shape, receipt.runner_table_ok ? "verified" : "fail-closed");
  CRPROBE_LOGI("runner hook table: %s", runner_note);
  crprobe::stage_note("0", "runner-hook-table", runner_note);
  crprobe::stage_note("0", "install-hooks", runner_note);
}

// RT-02 verification harness (env-gated, production path unchanged). When
// CRPROBE_RT02_LIVE=1 the probe itself runs eta + configure + status + one
// boundary + one stock step in the real client process, without a debugger
// attached, and logs the receipts. It stops at tick 1 so the real
// FLPlatformRuntime carrier can enter the boundary for that fresh tick
// (verification.log drives that entry through the embedded lib_flai_runtime).
void rt02_log(const char *tag, const char *json) {
  CRPROBE_LOGI("RT02_LIVE %s %s", tag != nullptr ? tag : "?", json != nullptr ? json : "<null>");
}

void *rt02_live_main(void *) {
  const char *wait = std::getenv("CRPROBE_RT02_LIVE_WAIT_MS");
  const int wait_ms = wait != nullptr ? std::atoi(wait) : 8000;
  if (wait_ms > 0) usleep(static_cast<useconds_t>(wait_ms) * 1000u);
  constexpr std::size_t kCapacity = 2u * 1024u * 1024u;
  char *buffer = static_cast<char *>(std::malloc(kCapacity));
  if (buffer == nullptr) return nullptr;
  buffer[0] = '\0';
  crprobe::dispatch_command("eta-verify-image", buffer, kCapacity);
  rt02_log("eta", buffer);
  crprobe::dispatch_command("configure", buffer, kCapacity);
  rt02_log("configure", buffer);
  if (std::strstr(buffer, "\"ok\":true") != nullptr) {
    crprobe::dispatch_command("status", buffer, kCapacity);
    rt02_log("status", buffer);
    crprobe::dispatch_command("local-runtime-before-step", buffer, kCapacity);
    rt02_log("boundary0", buffer);
    crprobe::dispatch_command("step 1", buffer, kCapacity);
    rt02_log("step1", buffer);
  }
  std::free(buffer);
  return nullptr;
}

// H-B: the picker request callback has the void() shape the Android observer
// used; the bridge returns whether the click is owned, which the observer does
// not need (it always takes the matched branch).
void request_battle_picker_from_click() {
  (void)crprobe::battlepicker::RequestBattlePickerFromGameThread();
}

// main_battle_button_observer.inc:17-18: the picker branch is gated on
// g_local_boot_ready && g_local_deck_storage. The single definition of that
// predicate is crprobe::battlepicker::ClickRouteReady(), installed below and
// read by the product face's request entry. It is not re-implemented here.
void bootstrap_once() {
  // cr_replay_probe.cpp:9413-9417 (JNI_OnLoad, FIRSTLIGHT_LOCAL_APP): the
  // product arms the ONE offline-control flag before the engine initializes.
  // This iOS process only runs the offline local app, so bootstrap is that
  // same process-start domain; the flag survives every later mode transition.
  crprobe::cold_home::initialize_offline_control_session();
  // CU-000154/000181: JNI_OnLoad calls initialize_engine_instance() before
  // any handler is reachable (cr_replay_probe.cpp:9418). The same mapping
  // supplies the listener port at :9329 and the engine-status port field.
  crprobe::initialize_engine_instance();
#if defined(FIRSTLIGHT_LOCAL_APP)
  {
    crprobe::EngineImage image{};
    crprobe::engine_image(&image);
    if (image.located) (void)crprobe::replay::install_battle_log(image.base);
  }
#endif
  // CU-000176 install_hooks (Android cr_replay_probe.cpp:9150-9317): the
  // ordered nine-entry runner_hooks table segment, installed here - the same
  // position as Android's install_hooks call in initialize_probe_runtime_once
  // (:9319-9331) - and before every other install family below. Failure is
  // fail-closed: unverified sites keep their zero slots and stock bodies.
  {
    crprobe::EngineImage install_image = {};
    crprobe::engine_image(&install_image);
    if (install_image.located) (void)install_runner_carriers(install_image.base);
  }
  // CU-000190 install site (Android cr_replay_probe.cpp:9282-9283): bind the
  // native-touch callbacks and arm the UIKit anchor at process start, so the
  // incomplete-binding gate runs before any touch can be intercepted.  A false
  // return while UIApplication is still absent is expected: the installer
  // registers the dyld add-image retry (probe_native_touch.cpp:587).
  const bool touch_installed = crprobe::install_probe_native_touch();
  CRPROBE_LOGI("native touch install hook=%d", touch_installed ? 1 : 0);
  crprobe::stage_note("0", "native-touch-install",
                       touch_installed ? "installed" : "deferred (image watch armed)");
  // CU-000210 install site (Android JNI_OnLoad -> cr_replay_probe.cpp:9422):
  // install the battle-picker request route at process start. The client
  // presentation half is resolved by name at request time, so a missing host
  // fails closed exactly like a legacy APK without BattlePickerRouter.
  const bool picker_installed = crprobe::battlepicker::InstallBattlePickerAbiHost();
  CRPROBE_LOGI("battle picker route installed=%d", picker_installed ? 1 : 0);
  crprobe::stage_note("0", "battle-picker-route",
                       picker_installed ? "installed (client symbol crprobe_battle_picker_request)"
                                        : "fail-closed (no request route)");

  // H-B: bind the BattlePage click policy and publish the build-time EXTRA
  // carrier.  configure() binds the stock entry sentinel, the picker request
  // and the local-session gate; publish_buildtime_carrier() verifies the
  // 0x38384c site word + cave-51 stamp before writing slot 0x101609aa8.
  // An unpatched/stale app leaves the slot zero and the cave forwards the
  // stock body, so a real BattlePage click can never be dropped.
  {
    crprobe::EngineImage image = {};
    crprobe::engine_image(&image);
    const char *reason = "image-absent";
    bool configured = false;
    bool published = false;
    if (image.located) {
      auto original = reinterpret_cast<probe_main_battle_button_observer::MainBattlePageClick>(
          image.base + crprobe::buildtime_patch::kBattleSiteOffset);
      configured = probe_main_battle_button_observer::configure(
          original, &request_battle_picker_from_click,
          &crprobe::battlepicker::ClickRouteReady, &reason);
      if (configured) {
        published = probe_main_battle_button_observer::publish_buildtime_carrier(&reason);
      }
    }
    CRPROBE_LOGI("battle page click carrier configured=%d slot=%d reason=%s",
                 configured ? 1 : 0, published ? 1 : 0, reason);
    crprobe::stage_note("0", "battle-page-click-carrier",
                         published ? "installed (site 0x38384c -> cave 51 -> slot 0x101609aa8)"
                                   : reason);
  }
  // CU-000171: the last carrier that only configure used to publish. The
  // product shape has no configure verb, and the shell sends none, so the
  // build-time step slot is published here, where every other build-time
  // carrier is published. The publisher verifies the patched entry word, the
  // cave original/continuation stamp and the slot's RW mapping, and writes
  // nothing when any of them is absent (fail-closed: the cave stub keeps the
  // stock body). The armed boundary still needs the eta attestation at
  // commit, so this publication never grants an unverified owner.
  {
    crprobe::EngineImage image = {};
    crprobe::engine_image(&image);
    const bool published = image.located && crprobe::probe_native_step_publish(image.base);
    const bool present = image.located && crprobe::probe_native_step_image_present();
    CRPROBE_LOGI("native step carrier present=%d published=%d", present ? 1 : 0,
                 published ? 1 : 0);
    crprobe::stage_note("0", "native-step-carrier",
                         published ? "installed (site 0x711bac -> cave 0x136a700 -> slot 0x1609b68)"
                                   : "fail-closed (entry word or cave stamp absent)");
  }
  // RT-01: install the resident engine adapter before the control server is
  // reachable. Pure table publication: no engine call, no engine write; every
  // op still fails closed when the client image is not located.
  crprobe::install_resident_host();
  // C13 D3 (ratified behavior change): install -> latch -> serve.  The control
  // server MUST NOT accept before every install and the carrier latch is done.
  // server_start() is therefore called after report_hook_table_registration()
  // and latch_runner_carriers() below, not here.
  // Offline connection-error suppression (faithful port of the Android original's
  // setter-block + pending-clear + dialog-dismiss set).  No-op when the main image
  // is not located or CRPROBE_OFFLINE_SUPPRESS=0.
  crprobe::arm_offline_error_suppression();
  // Cold-scene local authority (Android cr_replay_probe.cpp:9247
  // install_cold_clone_owner_hook -> cold_player_scene.inc:65-74): publish the
  // verified build-time __DATA slot once at process start, exactly like the
  // setter above.  Unpatched/stale app => logged fail-closed, stock body stays.
  crprobe::arm_cold_scene_authority();
  const bool home_engine_bound = crprobe::rt03_bind_cold_home_engine();
  CRPROBE_LOGI("cold-home engine bound=%d", home_engine_bound ? 1 : 0);
  // C03-B (C03-D decision A): the cold-home update carrier.  Called directly
  // here instead of through cold_clone::install_owner_hook, which has no
  // caller (its kColdCloneOwnerUpdateHookOffset=0x4113D0 row is located, so
  // the reason is the missing caller, not a missing anchor).  The install
  // verifies the build-time site/stub/slot and binds the STOCK TRAMPOLINE
  // before it publishes the pointer; on any missing anchor the slot stays zero
  // and the stock Home frame stays untouched (fail-closed, exact anchor logged).
  {
    crprobe::EngineImage image = {};
    crprobe::engine_image(&image);
    const bool installed =
        image.located && crprobe::cold_home::install_cold_home_update(image.base);
    const bool receipt = crprobe::cold_home::home_update_installed();
    CRPROBE_LOGI("cold-home update carrier installed=%d receipt=%d",
                 installed ? 1 : 0, receipt ? 1 : 0);
    crprobe::stage_note("0", "cold-home-update-carrier",
                         installed ? "installed (site 0x36ebc8 -> cave 0x1368be0 -> slot 0x1603ff8)"
                                   : "fail-closed (kColdHomeUpdate* anchor absent)");
  }
  // B01 (CU-000227/228): the owner-update carrier. Same build-time mechanism
  // as the two carriers above: site 0x4113d0 (the client module-update
  // singleton tick) -> cave 0x1368c60 -> slot 0x101609ab8.
  // install_owner_update() verifies the site word, the pinned site+4
  // continuation, the cave stamp and slot writability, binds the STOCK
  // TRAMPOLINE first and only then publishes the adapter. Unarmed/stale app
  // => logged fail-closed and the stock tick stays untouched.
  {
#if !defined(FIRSTLIGHT_LOCAL_APP)
    const int pins = crprobe::cold_clone::bind_installed_research_pins();
    CRPROBE_LOGI("cold-clone research runner pins rc=%d", pins);
#endif
    // CU-000227/228: bind every original owner gate to the one committed local
    // session at the same install point. Each predicate is read live; an
    // unbound predicate clamps/services nothing instead of inventing state.
    crprobe::cold_clone::Pacing pacing{};
    pacing.backgrounded = crprobe::probe_local_command_pacing_backgrounded;
    pacing.queued_frames = crprobe::probe_local_command_pacing_queued;
    pacing.running = crprobe::probe_local_command_pacing_running;
    pacing.manager_present = crprobe::probe_local_command_pacing_manager_present;
    pacing.result_shown = crprobe::probe_local_command_pacing_result_shown;
    pacing.process_commands = crprobe::probe_local_command_process_current;
    const bool pacing_bound = crprobe::cold_clone::bind_pacing(pacing);
    // CU-000226: link-edge equivalent for cold_clone_diagnostic.cpp Run.
    // The original compiles the runner into the same research library, so the
    // adapter's :249 call always has a callee; bind the same in-image body
    // before publishing the owner-update slot. bind_runner refuses a
    // different runner, so the one-shot admission owner cannot change.
    const bool runner_bound = crprobe::cold_clone::bind_research_runner();
    crprobe::EngineImage image = {};
    crprobe::engine_image(&image);
    const bool installed =
        image.located && crprobe::cold_clone::install_owner_update(image.base);
    const bool receipt = crprobe::cold_clone::owner_update_installed();
    CRPROBE_LOGI("owner-update carrier installed=%d receipt=%d pacing=%d runner=%d",
                 installed ? 1 : 0, receipt ? 1 : 0, pacing_bound ? 1 : 0,
                 runner_bound ? 1 : 0);
    crprobe::stage_note("0", "owner-update-carrier",
                        installed && pacing_bound && runner_bound
                            ? "installed (site 0x4113d0 -> cave 0x1368c60 -> slot 0x1609ab8; pacing "
                              "bound; research runner bound)"
                            : "fail-closed (owner-update carrier, pacing or research runner "
                              "binding absent)");
  }
  // Local-engine observer units (Android install_hooks, cr_replay_probe.cpp:
  // 9247/9319-9331; local_ai_deck_button.inc:53-62 is the AI-deck unit). iOS
  // cannot patch __TEXT, so the same units are installed by binding the located
  // stock entries once here; the live local verbs fail closed without a binding.
  // C18-B: statically located offline-indicator show/hide pair plus the stock
  // getter that resolves root (mode gate on singleton+0x30, controller at
  // singleton+0x20, root at controller+0x38). B21-C01 adds the exact show
  // hook as a build-time BL carrier (0x17E0C -> cave -> slot), armed by
  // install_local_offline_ui once these show/hide/root bytes are verified.
  // B21-C02 removed the frame-edge fallback: no frame edge drives the
  // indicator, so an unarmed slot keeps the stock show unchanged. The runtime
  // writes no __TEXT and never fabricates a show.
  {
    crprobe::localstate::LocalOfflineIndicatorDriver offline_driver;
    if (crprobe::engine_attached()) {
      crprobe::EngineImage offline_image = {};
      crprobe::engine_image(&offline_image);
      offline_driver = crprobe::localstate::bind_local_offline_indicator(offline_image.base);
    } else {
      offline_driver = crprobe::localstate::bind_local_offline_indicator(0);
    }
    char offline_note[256] = {};
    std::snprintf(offline_note, sizeof(offline_note),
                  "show=%s hide=%s rootWitness=%s showRva=0x%llx hideRva=0x%llx "
                  "bind-stage (show-site armed below)",
                  offline_driver.show_verified ? "located" : "absent",
                  offline_driver.hide_verified ? "located" : "absent",
                  offline_driver.root_witness_verified ? "located" : "absent",
                  static_cast<unsigned long long>(offline_driver.show_rva),
                  static_cast<unsigned long long>(offline_driver.hide_rva));
    CRPROBE_LOGI("local offline indicator anchor: %s", offline_note);
    crprobe::stage_note("0", "local-offline-indicator", offline_note);
  }
  const bool local_hooks_bound = crprobe::install_local_engine_bindings();
  CRPROBE_LOGI("local engine bindings: ai_deck_installed=%d (Android install_hooks; no code write)",
               local_hooks_bound ? 1 : 0);
  {
    const crprobe::localstate::LocalOfflineShowEntryState offline_show =
        crprobe::localstate::local_offline_show_entry_state();
    char show_note[192] = {};
    std::snprintf(show_note, sizeof(show_note),
                  "site=0x17e0c show=%s primary=%s (unarmed: stock show unchanged)",
                  offline_show.installed ? "armed" : "unarmed",
                  offline_show.installed ? "show-site-sync-0-frame" : "stock-show-unchanged");
    CRPROBE_LOGI("local offline show site: %s", show_note);
    crprobe::stage_note("0", "local-offline-show-site", show_note);
  }
  // Runtime telemetry rings. The installer binds the observation/step producers
  // and reports (never fabricates) the static anchor attestation state.
  {
    char telemetry_reason[384] = {};
    const bool telemetry_bound =
        crprobe::install_runtime_telemetry_hooks(telemetry_reason, sizeof(telemetry_reason));
    CRPROBE_LOGI("runtime telemetry hooks bound=%d %s", telemetry_bound ? 1 : 0, telemetry_reason);
    crprobe::stage_note("0", "runtime-telemetry-hooks",
                         telemetry_bound ? "bound" : telemetry_reason);
  }
  report_hook_table_registration();
  // C13 D3: close the carrier latch (single writer) and only then let the
  // socket accept connections.  An attest that somehow runs before this point
  // fails closed with attestation-not-ready (probe_server.cpp dispatch).
  if (!crprobe::latch_runner_carriers()) {
    CRPROBE_LOGE("carrier latch did not close; refusing to start the control server");
    g_bootstrap_rc = 3;
    return;
  }
#if !defined(FIRSTLIGHT_LOCAL_APP)
  const std::uint16_t port = selected_port();
  g_bootstrap_rc = crprobe::server_start(port);
  if (g_bootstrap_rc == 0) {
    CRPROBE_LOGI("bootstrap started control worker port=%u engineAttached=%d", static_cast<unsigned>(port),
                 crprobe::engine_attached() ? 1 : 0);
  } else {
    CRPROBE_LOGE("bootstrap failed port=%u rc=%d", static_cast<unsigned>(port), g_bootstrap_rc);
  }
#else
  // CU-000177: the product compile shape has no control server (Android
  // cr_replay_probe.cpp:9328-9330). Installs and the carrier latch above
  // still ran; no socket is bound and no accept thread is created.
  g_bootstrap_rc = 0;
  CRPROBE_LOGI("bootstrap ready (FIRSTLIGHT_LOCAL_APP: control server compiled out)");
#endif
  const char *live = std::getenv("CRPROBE_RT02_LIVE");
  if (live != nullptr && live[0] == '1') {
    pthread_t thread = {};
    if (pthread_create(&thread, nullptr, &rt02_live_main, nullptr) == 0) pthread_detach(thread);
  }
}

}  // namespace

namespace crprobe {
namespace battlepicker {

// main_battle_button_observer.inc:17-18: the ONE definition of the original
// click gate. Both terms are the live original globals on this port: the host
// boot entry latches the first (crprobe_host_local_boot_ready ->
// session_set_boot_ready) and the Home scene binds the second
// (start_cold_home_scene -> bind_home_deck_storage). It is bound into the
// native BattlePage click observer in bootstrap_once() and read by the product
// face's request entry (probe_local_session.inc), so every click carrier
// evaluates the same predicate at click time. The request bodies never
// evaluate it, and a failed gate consumes no request id or host state.
bool ClickRouteReady() {
  return localstate::session_boot_ready() && cold_home::home_deck_storage() != nullptr;
}

}  // namespace battlepicker
}  // namespace crprobe

namespace crprobe {

InstallHooksReceipt install_hooks(std::uint64_t base) { return install_hooks_impl(base); }

bool runner_hook_table_published() {
  EngineImage image = {};
  engine_image(&image);
  return image.located && runner_install_receipt(image.base).runner_table_ok;
}

std::size_t runner_hook_receipts(RunnerHookReceipt *out, std::size_t capacity) {
  static const struct {
    const char *hook;
    int entry;
    int index;
  } kHooks[] = {
      {"game_state_load", 8, kRunnerGameStateLoad},
      {"game_state_step", 9, -1},
      {"native_replay_runner", 1, kRunnerNativeReplay},
      {"replay_json_setter", 2, kRunnerReplayJsonSetter},
  };
  EngineImage image = {};
  engine_image(&image);
  const bool setter = image.located && runner_setter_carrier(image.base) && offline_error_suppression_armed();
  const bool step = image.located && runner_native_step_carrier(image.base) && probe_native_step_carrier_published();
  std::size_t total = 0;
  for (const auto &row : kHooks) {
    const bool installed = row.index < 0
                               ? step
                               : (row.index < static_cast<int>(buildtime_patch::kRunnerCarrierCount) &&
                                  g_runner_state[row.index].installed);
    if (out != nullptr && total < capacity) out[total] = {row.hook, row.entry, installed};
    ++total;
  }
  // Entry 3 is the build-time pending-event setter carrier; it is not one of
  // the five contract hooks but it belongs to the nine-entry table receipt.
  if (out != nullptr && total < capacity) out[total] = {"game_app_pending_event_setter", 3, setter};
  ++total;
  return total;
}

bool runner_hook_carrier_installed(const char *hook) {
  if (hook == nullptr) return false;
  RunnerHookReceipt rows[8] = {};
  const std::size_t count = runner_hook_receipts(rows, 8);
  for (std::size_t index = 0; index < count; ++index) {
    if (std::strcmp(rows[index].hook, hook) == 0) return rows[index].installed;
  }
  return false;
}

}  // namespace crprobe

// B19: the stock original for the configure-native submit path. Android calls
// g_original_replay_json_setter directly (cr_replay_probe.cpp:1664), not the
// hook body; this returns the cave stock trampoline the accepted B14 entry-2
// carrier published. Null until install_runner_carriers succeeds.
extern "C" void *crprobe_runner_replay_json_setter_original(void) {
  return reinterpret_cast<void *>(
      g_runner_state[kRunnerReplayJsonSetter].trampoline.load(std::memory_order_acquire));
}

// The four controller bodies plus the load body now run at the stock carrier
// sites; the legacy probe-frame lease must stand down or the same body would
// run twice per frame (call-count contract).
extern "C" int crprobe_runner_controller_hooks_installed(void) {
  return (g_runner_state[kRunnerControllerLifecycle].installed &&
          g_runner_state[kRunnerControllerFullUpdate].installed &&
          g_runner_state[kRunnerControllerClock].installed &&
          g_runner_state[kRunnerControllerAlternateUpdate].installed &&
          g_runner_state[kRunnerGameStateLoad].installed)
             ? 1
             : 0;
}

extern "C" CRPROBE_IOS_EXPORT int crprobe_ios_bootstrap(void) {
  // pthread_once is the reentrancy guard: exactly one caller ever runs
  // bootstrap_once(), even if the constructor and a dlopen()ing host race.
  pthread_once(&g_bootstrap_once, &bootstrap_once);
  return g_bootstrap_rc;
}

extern "C" CRPROBE_IOS_EXPORT int crprobe_ios_server_port(void) {
  const int port = static_cast<int>(crprobe::server_port());
  return port;
}

extern "C" CRPROBE_IOS_EXPORT int crprobe_ios_is_local_app(void) {
#if defined(FIRSTLIGHT_LOCAL_APP)
  return 1;
#else
  return 0;
#endif
}

extern "C" CRPROBE_IOS_EXPORT int crprobe_ios_engine_attached(void) {
  return crprobe::engine_attached() ? 1 : 0;
}

extern "C" CRPROBE_IOS_EXPORT const char *crprobe_ios_protocol_version(void) {
  return crprobe::kProtocolVersion;
}

// S-A client-frame carrier counters. Entry counters count calls into the live
// client platform-runtime entries; body counters count the passes whose body
// actually ran (a deduped step observation or an engine-gated controller call
// increments the entry only). This keeps host evidence from reading an entry
// call as a body run.
namespace {
std::atomic<std::uint64_t> g_client_step_entries{0};
std::atomic<std::uint64_t> g_client_step_bodies{0};
std::atomic<std::uint64_t> g_client_controller_entries{0};
std::atomic<std::uint64_t> g_client_controller_bodies{0};
std::atomic<std::uint64_t> g_client_last_manager{0};
}  // namespace

extern "C" CRPROBE_IOS_EXPORT int crprobe_client_step_frame(void) {
  // Start this client frame: clear any controller mark left by a frame whose
  // capture pass never consumed it, so the controller entry always runs once.
  crprobe::probe_client_frame_begin();
  g_client_step_entries.fetch_add(1, std::memory_order_relaxed);
  crprobe::MatchState state = {};
  if (!crprobe::engine_match_state(&state) || !state.valid || state.manager == 0) return 0;
  g_client_last_manager.store(state.manager, std::memory_order_relaxed);
  // A patched image owns this work at the real stock step. If publication
  // failed, the stock continuation still runs without probe work. A drawable
  // cannot supply the step's thread, cadence, or before/after ordering.
  if (crprobe::probe_native_step_image_present()) return 0;
  bool body_ran = false;
  if (!crprobe::probe_client_step_boundary(state.manager, false, true, &body_ran)) return 0;
  if (body_ran) g_client_step_bodies.fetch_add(1, std::memory_order_relaxed);
  return body_ran ? 1 : 0;
}

extern "C" CRPROBE_IOS_EXPORT int crprobe_client_controller_frame(void) {
  g_client_controller_entries.fetch_add(1, std::memory_order_relaxed);
  if (!crprobe::engine_attached()) return 0;
  // Controller pass publishes state/speed but must not drain mailboxes on the
  // native-step candidate; only stock step's callback may consume them.
  if (!crprobe::probe_client_controller_pass()) return 0;
  g_client_controller_bodies.fetch_add(1, std::memory_order_relaxed);
  return 1;
}

extern "C" CRPROBE_IOS_EXPORT const char *crprobe_client_carrier_status(void) {
  static thread_local char text[640];
  std::uint64_t native_entries = 0, native_bodies = 0;
  bool native_armed = false;
  crprobe::probe_native_step_status(&native_entries, &native_bodies, &native_armed);
  std::snprintf(text, sizeof(text),
                "{\"ok\":true,\"carrier\":\"FLPlatformRuntime.nextFrameGeneration\","
                "\"stepEntries\":%llu,\"stepBodies\":%llu,\"nativeStepEntries\":%llu,"
                "\"nativeStepBodies\":%llu,\"nativeStepArmed\":%s,\"controllerEntries\":%llu,"
                "\"controllerBodies\":%llu,\"engineAttached\":%d,\"lastManager\":\"0x%llx\"}",
                static_cast<unsigned long long>(g_client_step_entries.load(std::memory_order_relaxed)),
                static_cast<unsigned long long>(g_client_step_bodies.load(std::memory_order_relaxed)),
                static_cast<unsigned long long>(native_entries),
                static_cast<unsigned long long>(native_bodies), native_armed ? "true" : "false",
                static_cast<unsigned long long>(g_client_controller_entries.load(std::memory_order_relaxed)),
                static_cast<unsigned long long>(g_client_controller_bodies.load(std::memory_order_relaxed)),
                crprobe::engine_attached() ? 1 : 0,
                static_cast<unsigned long long>(g_client_last_manager.load(std::memory_order_relaxed)));
  return text;
}

// Auto-start path. Keeping this the only constructor in the image means the
// dylib has exactly one bootstrap sequence regardless of how it is loaded.
__attribute__((constructor)) static void crprobe_ios_auto_bootstrap(void) {
  hold_automatic_termination();
  crprobe_ios_bootstrap();
}
