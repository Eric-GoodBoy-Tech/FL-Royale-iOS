#pragma once

// ============================================================================
// iOS counterpart of FL-Royale/baseline/native_runner/probe/
// offline_login_state_tick_observer.inc (CU-000304..305, Android lines 21-68).
//
// Android lifecycle: an inline hook at the pinned v15 connection tick
// (kNormalStartLoginTickOffset 0x00adcb10, cr_replay_probe.cpp:9229-9236). The
// observer samples the connection ONLY at entry, then invokes the original
// exactly once -- sampling after the original would risk dereferencing a
// connection the tick released (Android :1-3).
//
// iOS status (strict):
//   * no connection-tick entry site is located (no iOS counterpart of
//     0x00adcb10 in probe_offsets_generated.h), so install_site is an
//     integration dependency, not a probe-claimed hook;
//   * no iOS evidence pins the connection/transport object layout that the
//     Android body reads (connection+8/+0xc8/+0x10, transport+0xa8/+8), so
//     ConnectionLayout::attested defaults to false. While it is false
//     read_snapshot() returns the all -1 snapshot WITHOUT dereferencing the
//     connection; it never applies Android offsets to an iOS object.
//
// The original function pointer is published by the installer; hook() replays
// the Android body and forwards exactly once on every path.
// ============================================================================

#include <cstddef>
#include <cstdint>

namespace offline_login_state_tick_observer {

// Android :7-12.
struct Snapshot {
  std::int32_t application = -1;
  std::int32_t transport = -1;
  std::int32_t transport_failure = -1;
  std::int32_t handshake_ready = -1;
};

// Android :21-40. Every offset is the Android object fact; `attested` gates it.
struct ConnectionLayout {
  bool attested = false;
  std::size_t connection_span = 0xc9;
  std::size_t application_field = 8;
  std::size_t handshake_field = 0xc8;
  std::size_t transport_field = 0x10;
  std::size_t transport_span = 0xac;
  std::size_t transport_state_field = 0xa8;
  std::size_t transport_failure_field = 8;
};

using NormalStartLoginTick = void (*)(void *connection, float delta_seconds);

// Android :42-68 body. Call exactly once per tick, before the stock tick runs.
void hook(void *connection, float delta_seconds);

// Binds the stock tick and the layout evidence. Returns false (and leaves the
// hook inert) when `original` is null; a null original never silently drops the
// engine tick because hook() forwards only through it.
bool configure(const ConnectionLayout &layout, NormalStartLoginTick original,
               const char **reason);

// Android :21-40, exposed for fixture/evidence checks.
Snapshot read_snapshot(void *connection, const ConnectionLayout &layout);

// Current binding (null until configure() succeeded).
NormalStartLoginTick bound_original();

}  // namespace offline_login_state_tick_observer
