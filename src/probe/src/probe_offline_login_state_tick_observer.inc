// iOS port of offline_login_state_tick_observer.inc (CU-000304..305).
//
// Bounded, read-only. Samples at entry only, then invokes the original exactly
// once. Include next to the connection-tick binding site and call
// configure(layout, original) before hook() can ever run.

#include "probe_offline_login_state_tick_observer.h"

#include <atomic>
#include <cstdio>

#include <pthread.h>

#include "probe_log.h"
#include "probe_offline_login_pointer_guard.h"

namespace offline_login_state_tick_observer {

namespace guard = probe_offline_login_pointer_guard;

inline std::atomic<std::uint32_t> g_calls{0};
inline std::atomic<std::uint32_t> g_events{0};
inline std::atomic<std::int32_t> g_last_application{-1000000};
inline std::atomic<std::int32_t> g_last_transport{-1000000};
inline std::atomic<std::int32_t> g_last_transport_failure{-1000000};
inline std::atomic<std::int32_t> g_last_handshake_ready{-1000000};

namespace {

inline std::atomic<NormalStartLoginTick> g_original{nullptr};
inline ConnectionLayout g_layout{};
inline std::atomic<bool> g_configured{false};

}  // namespace

inline Snapshot read_snapshot(void *connection, const ConnectionLayout &layout) {
  Snapshot result;
  if (connection == nullptr || !layout.attested) return result;
  if (!guard::readable_range(connection, layout.connection_span)) return result;
  const std::uint8_t *const bytes = static_cast<std::uint8_t *>(connection);
  result.application = __atomic_load_n(
      reinterpret_cast<std::int32_t *>(const_cast<std::uint8_t *>(bytes) + layout.application_field),
      __ATOMIC_ACQUIRE);
  result.handshake_ready =
      __atomic_load_n(const_cast<std::uint8_t *>(bytes) + layout.handshake_field, __ATOMIC_ACQUIRE) != 0 ? 1 : 0;
  std::uint64_t transport = 0;
  if (!guard::read_at(reinterpret_cast<std::uint64_t>(connection) + layout.transport_field, &transport)) {
    return result;
  }
  if (!guard::readable_range(reinterpret_cast<const void *>(transport), layout.transport_span)) {
    return result;
  }
  result.transport = __atomic_load_n(
      reinterpret_cast<std::int32_t *>(reinterpret_cast<std::uint8_t *>(transport) +
                                       layout.transport_state_field),
      __ATOMIC_ACQUIRE);
  std::uint8_t failure = 0;
  if (guard::read_at(transport + layout.transport_failure_field, &failure)) {
    result.transport_failure = failure != 0 ? 1 : 0;
  }
  return result;
}

inline void hook(void *connection, float delta_seconds) {
  NormalStartLoginTick original = g_original.load(std::memory_order_acquire);
  if (original == nullptr || !g_configured.load(std::memory_order_acquire)) return;
  const std::uint32_t call = g_calls.fetch_add(1, std::memory_order_relaxed) + 1;
  const Snapshot current = read_snapshot(connection, g_layout);
  const bool application_changed =
      g_last_application.exchange(current.application, std::memory_order_acq_rel) != current.application;
  const bool transport_changed =
      g_last_transport.exchange(current.transport, std::memory_order_acq_rel) != current.transport;
  const bool failure_changed = g_last_transport_failure.exchange(current.transport_failure,
                                                                 std::memory_order_acq_rel) !=
                               current.transport_failure;
  const bool handshake_changed = g_last_handshake_ready.exchange(current.handshake_ready,
                                                                 std::memory_order_acq_rel) !=
                                 current.handshake_ready;
  const bool changed = application_changed || transport_changed || failure_changed || handshake_changed;
  if ((call <= 8 || changed || call % 120 == 0) &&
      g_events.fetch_add(1, std::memory_order_relaxed) < 64) {
    CRPROBE_LOGI("offline-login tick call=%u appState=%d transportState=%d transportFailure=%d "
                 "handshakeReady=%d changed=%d layoutAttested=%d tid=%ld",
                 call, current.application, current.transport, current.transport_failure,
                 current.handshake_ready, changed ? 1 : 0, g_layout.attested ? 1 : 0,
                 static_cast<long>(pthread_mach_thread_np(pthread_self())));
  }
  original(connection, delta_seconds);
}

inline bool configure(const ConnectionLayout &layout, NormalStartLoginTick original,
                      const char **reason) {
  if (reason != nullptr) *reason = "ok";
  if (original == nullptr) {
    if (reason != nullptr) *reason = "original-tick-null";
    return false;
  }
  g_layout = layout;
  g_original.store(original, std::memory_order_release);
  g_configured.store(true, std::memory_order_release);
  return true;
}

inline NormalStartLoginTick bound_original() { return g_original.load(std::memory_order_acquire); }

}  // namespace offline_login_state_tick_observer
