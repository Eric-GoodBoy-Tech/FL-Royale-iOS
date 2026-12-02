#pragma once

// Control-surface bootstrap for the crprobe-ios dylib.
//
// Two entry points exist on purpose and both are supported:
//   1. the exported symbol crprobe_ios_bootstrap(), for a host that dlopen()s

//   2. a Darwin library constructor (__attribute__((constructor))), so
//      embedding the dylib in the client binary (or a launch-time load)
//      starts the probe without any client call.
//
// Both converge on one pthread_once. Concurrent calls from several threads are
// safe, and any later call after success is a no-op returning the cached rc.

#include <cstddef>
#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

#define CRPROBE_IOS_EXPORT __attribute__((visibility("default")))

// Returns 0 when the control server is listening, non-zero on failure.
//   0 ready | 1 socket/bind/listen failed | 2 accept thread failed
CRPROBE_IOS_EXPORT int crprobe_ios_bootstrap(void);

// 0 before bootstrap, otherwise the bound control port (default 26789).
CRPROBE_IOS_EXPORT int crprobe_ios_server_port(void);

// The immutable build mode, independent of bootstrap and control availability.
CRPROBE_IOS_EXPORT int crprobe_ios_is_local_app(void);

// 1 once a real engine image is located and hooked; 0 in this wave.
CRPROBE_IOS_EXPORT int crprobe_ios_engine_attached(void);

// "cr-native-control.v1"
CRPROBE_IOS_EXPORT const char *crprobe_ios_protocol_version(void);

// S-A client-frame carrier entries. The live client platform runtime
// (FLPlatformRuntime nextFrameGeneration, called by run_device_match) binds
// these directly with dlsym. They are ordinary in-process calls, not probe
// verbs and not the polling observe lease. The status JSON reports entry and
// body counters separately (stepEntries/stepBodies, controllerEntries/
// controllerBodies); a deduped or gated call increments the entry only.
CRPROBE_IOS_EXPORT int crprobe_client_step_frame(void);
CRPROBE_IOS_EXPORT int crprobe_client_controller_frame(void);
CRPROBE_IOS_EXPORT const char *crprobe_client_carrier_status(void);

#ifdef __cplusplus
}
#endif

#ifdef __cplusplus

namespace crprobe {


// (Android cr_replay_probe.cpp:9194-9219, installed at :9220). Entries 1,2,4,


// table index; `installed` means the carrier's site word, cave stamp and
// callback slot verified on this image.
struct RunnerHookReceipt {
  const char *hook;
  int entry;
  bool installed;
};

struct InstallHooksReceipt {
  bool runner_table_ok;
  std::uint32_t runner_installed;
  std::uint32_t runner_total;
  std::uint32_t runner_published;
};

// Once per process from bootstrap_once(), before report/latch/serve. Fails
// closed: an unpatched/stale image leaves the slots zero and the stock bodies

// remaining install families are the individual installers called after it
// in the same Android order.
InstallHooksReceipt install_hooks(std::uint64_t base);

// Latched-at-install receipts read by the C13 v2 carrier snapshot.
std::size_t runner_hook_receipts(RunnerHookReceipt *out, std::size_t capacity);
bool runner_hook_carrier_installed(const char *hook);
bool runner_hook_table_published();

}  // namespace crprobe

#endif
