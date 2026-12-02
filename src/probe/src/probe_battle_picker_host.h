#pragma once

// iOS/macCatalyst presentation half of the battle picker.
//
// Android (BattlePickerRouter.java:44-205) is a static JVM class: it presents
// the AI picker, checks that the selected model asset exists, preloads the
// policy on a worker, revalidates the model lease/generation and then calls the
// native `nativeOnBattleReady` export.  iOS has no JavaVM and this dylib
// forbids jni.h, so the same half is a process-lifetime C symbol:
//
//   extern "C" bool crprobe_battle_picker_request(std::uint64_t request_id);
//
// `probe_bootstrap.cpp` installs the ABI host route at process start
// (`InstallBattlePickerAbiHost`), which resolves exactly that symbol per
// request.  This translation unit implements the symbol, so the chain
// RequestBattlePickerFromGameThread -> this callback -> UI selection -> ORT
// preload -> crprobe_battle_picker_native_on_ready/_on_cancelled is real
// product code.  H-B installs the legal build-time click carrier at


// probe_main_battle_button_observer::configure().  A real BattlePage click
// therefore reaches the picker on a patched app.  H-B did not run a live
// simulator/device click, so the remaining explicit triggers are the probe
// verb `local-main-battle-click` and the host harness; the real path is
// statically wired, not live-proven.  See

//
// Presentation is replaceable so a host that already owns a product face (for
// example the SwiftUI shell) can supply its own UI while keeping this callback
// and its preload/selection-token logic.  The default presenter is UIKit on
// macCatalyst and AppKit on macOS.
//

//   * F4: this TU defines crprobe_battle_picker_request in the same dylib as
//     the bridge, so BattlePickerHostInstalled()/hostCallbacksAvailable is
//     true whenever the product dylib is built.  It proves "route + built-in
//     presentation half installed", not "an external client-owned callback
//     exists".  Only the bridge-only absent-host test (no host.mm) sees false.
//   * F6 (mechanism substitution, recorded): g_model_generation is a host-local
//     commit counter used to reject a superseded selection token; it is NOT an
//     ORT PolicyLease or an ORT generation check.  The observable contract
//     "ready only for the current selection" is carried by the token pair here


//     carrier and PreloadQueue() waits for it for MODEL_WAIT_SECONDS = 120 s
//     (BattlePickerRouter.java:29/135).  A timeout cancels the request through
//     nativeOnBattleCancelled, and the late load's commit is rejected by the
//     token check, so no ready follows the cancel.
//   * F8: the host reads <exe-dir>/firstlight/{ai_catalog.json,
//     production_tensor_schema_uint8.json, binding_fullshape_uint8.json,
//     v4_*.onnx}; the app build scripts do not stage that tree today.  The
//     harness stages it under src/probe/build/battle-picker-host/firstlight.
//
// Threading: request() may be called from the game thread.  `available`,
// `present` and the default UI run on the main thread.  The selected/cancelled
// callbacks may be invoked from any thread and are safe to call later; a
// presenter must invoke exactly one of them for `request_id`, or the bridge
// keeps the click active until the scene teardown below.

#include <cstddef>
#include <cstdint>

namespace crprobe {
namespace battlepicker {

// One row of firstlight/ai_catalog.json plus its model-artifact availability.
// The strings are borrowed from the host's catalog storage and are valid only
// for the duration of BattlePickerPresenter::present; an asynchronous presenter
// must copy them.
struct PickerChoice {
  const char *id = nullptr;
  const char *label = nullptr;
  const char *description = nullptr;
  bool available = false;
};

using PickerSelectedFn = void (*)(void *context, std::uint64_t request_id, const char *ai_id);
using PickerCancelledFn = void (*)(void *context, std::uint64_t request_id);

struct BattlePickerPresenter {
  void *context = nullptr;
  // Called on the main thread before a request is accepted.  False means the
  // host cannot present right now (Android: !isUsable(activity)), so the
  // bridge declines the click and lets the caller keep the stock path.
  bool (*available)(void *context) = nullptr;
  // Called on the main thread.  Returns false when presentation itself failed;
  // the host then reports the request as cancelled.  A true return means the
  // presenter owns the request and must invoke selected or cancelled later.
  bool (*present)(void *context, const PickerChoice *choices, std::size_t count,
                  std::uint64_t request_id, PickerSelectedFn selected,
                  PickerCancelledFn cancelled) = nullptr;
};

// Installs a presentation half.  A null pointer restores the platform default.
// Returns false when a non-null presenter is missing either callback.
bool InstallBattlePickerPresenter(const BattlePickerPresenter *presenter);

// True when the active presenter can present right now.  Main thread only
// (the default presenter inspects the key window / NSApp).
bool BattlePickerPresenterAvailable();


// runs without an app run loop, so CurrentSceneToken() yields nullptr and the
// scene-token match branch of BattlePickerSceneTeardown would be unreachable.
// Pins the identity recorded by the next requests; nullptr restores the
// platform lookup.  Product code never calls this.
void BattlePickerSetSceneTokenOverrideForTest(void *scene_token);

// iOS lifecycle counterpart of the Android Activity being destroyed
// (BattlePickerRouter.java:78-80 isUsable, :162-163 activity == currentGameActivity).
//
// Android has no teardown hook: the router is a static JVM class that outlives
// every Activity, and an in-flight request is cancelled by the isUsable /
// currentGameActivity rechecks in showOnUiThread/preload/finishReady.  iOS
// scenes do go away, so this TU observes UISceneDidDisconnectNotification and
// UIApplicationWillTerminateNotification (NSApplicationWillTerminateNotification
// on macOS) and calls this function -- the real lifecycle caller that F5
// recorded as missing.
//
// `scene_token` is the identity captured by the current scene at request time;
// request exactly once (nativeOnBattleCancelled) and invalidates its token, so a
// preload that finishes later cannot commit ready.  `terminate`
// additionally drops the bridge route and mailbox through
// ShutdownBattlePickerBridge; a plain scene disconnect keeps the route
// installed, exactly as the Android router class survives Activity recreation.
//
// Safe from any thread; the notification blocks run on the main queue.
void BattlePickerSceneTeardown(void *scene_token, bool terminate);

}  // namespace battlepicker
}  // namespace crprobe

extern "C" {

// The client-provided symbol resolved by
// crprobe::battlepicker::InstallBattlePickerAbiHost().  Default visibility
// survives the probe's -fvisibility=hidden, exactly like the ready/cancel
// exports in probe_battle_picker_bridge.h.
__attribute__((visibility("default")))
bool crprobe_battle_picker_request(std::uint64_t request_id);

}  // extern "C"
