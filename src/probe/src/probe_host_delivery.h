#pragma once


//
// Android calls Java statics from the native bodies (JNI CallStaticVoidMethod):
//   LocalBattleRuntime.updatePlayerDeck(deck)        local_app_scene.inc:190-202
//   LocalBattleRuntime.useCurrentDeckForAllAi(deck)  local_ai_deck_button.inc:37-44
//   LocalBattleRuntime.showOfflineFeatureNotice()    local_home_navigation.inc:81-85
//   LocalBattleRuntime.showRenamePlayer()            local_home_navigation.inc:138-146
//
// iOS has no JVM. The host module (lib_flai_host.dylib) is the analogue and is
// reachable by symbol, exactly like the JNI static table: the call stays
// synchronous into the host's thread-posted body. A probe-only build simply
// has no host, so each delivery is a no-op; the probe-local publication stays
// the evidence and no UI is fabricated.
//
// Header-only and inline so the two probe translation units that own the
// producers (probe_local_state.cpp via probe_local_session.inc, and
// probe_engine_bridge.cpp) share one definition contract without adding a new
// build source. Each entry owns its own symbol cache (the cache is a static at
// the call site, never one shared cache per pointer type).

#include <atomic>
#include <dlfcn.h>

namespace crprobe {
namespace host_delivery {

using DeckFn = void (*)(const char *);
using VoidFn = void (*)(void);

template <typename Fn>
Fn resolve(const char *symbol, std::atomic<Fn> &cache) {
  Fn function = cache.load(std::memory_order_acquire);
  if (function == nullptr) {
    function = reinterpret_cast<Fn>(dlsym(RTLD_DEFAULT, symbol));
    if (function != nullptr) cache.store(function, std::memory_order_release);
  }
  return function;
}

}  // namespace host_delivery
}  // namespace crprobe

// local_app_scene.inc:190-202 every changed 30-frame publish -> updatePlayerDeck.
extern "C" inline void crprobe_deliver_update_player_deck(const char *deck) {
  if (deck == nullptr) return;
  static std::atomic<::crprobe::host_delivery::DeckFn> cached{nullptr};
  auto function = ::crprobe::host_delivery::resolve<::crprobe::host_delivery::DeckFn>(
      "FLHostUpdatePlayerDeck", cached);
  if (function != nullptr) function(deck);
}

// local_ai_deck_button.inc:32-51 every handled click -> useCurrentDeckForAllAi.
extern "C" inline void crprobe_deliver_use_current_deck_for_all_ai(const char *deck) {
  if (deck == nullptr) return;
  static std::atomic<::crprobe::host_delivery::DeckFn> cached{nullptr};
  auto function = ::crprobe::host_delivery::resolve<::crprobe::host_delivery::DeckFn>(
      "FLHostUseCurrentDeckForAllAI", cached);
  if (function != nullptr) function(deck);
}


// consumed by the host adapter. Notify it after a successful enqueue so the
// consumer runs at the producing edge instead of polling; a missing host
// leaves the bounded FIFO for a later adapter.
extern "C" inline void crprobe_notify_host_request_available(void) {
  static std::atomic<::crprobe::host_delivery::VoidFn> cached{nullptr};
  auto function = ::crprobe::host_delivery::resolve<::crprobe::host_delivery::VoidFn>(
      "FLHostHostRequestAvailable", cached);
  if (function != nullptr) function();
}

// The picker request ended without a ready (model preload failed/timed out or
// the scene went away). The probe session owns the ordered queue and the
// host notify; this entry only lets the bridge producer enqueue the state
// without linking the session translation unit (the picker harness builds
// the bridge alone, where a missing export is a no-op).
extern "C" inline void crprobe_deliver_battle_start_cancelled(void) {
  static std::atomic<::crprobe::host_delivery::VoidFn> cached{nullptr};
  auto function = ::crprobe::host_delivery::resolve<::crprobe::host_delivery::VoidFn>(
      "crprobe_host_local_queue_battle_start_cancelled", cached);
  if (function != nullptr) function();
}
