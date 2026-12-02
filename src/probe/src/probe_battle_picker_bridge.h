#pragma once

// iOS/macCatalyst counterpart of
// FL-Royale/baseline/native_runner/probe/battle_picker_bridge.h.
//
// Android (battle_picker_bridge.cpp:14-28) resolves
// com/firstlight/offline/BattlePickerRouter during JNI_OnLoad and calls
// BattlePickerRouter.requestFromNative(long) from the game thread. The Java
// half (on_device/java/com/firstlight/offline/BattlePickerRouter.java:44-205)
// presents the AI picker, preloads the selected policy on a worker and reports
// back through the two JNI exports. iOS has no JavaVM and this dylib forbids
// jni.h / liblog (probe_engine_bridge.h:21, probe_log.h:5), so the JNI router
// class is replaced by a host-installed presentation interface. The contract
// is the same: one tokenised in-flight request, one mailbox, no game object
// touched outside the game thread.
//
// Invariants preserved verbatim from the Android unit:
//   * only the five catalog ids are accepted; the list matches

//     hog26_proactive / hog26_measured);
//   * one in-flight request at a time: a second Battle click while a request
//     is active or a ready record is queued returns true (the picker already
//     owns the click) without calling the host;
//   * ready requires request_id > 0, a matching active id, a valid ai id and
//     model_generation > 0; a duplicate ready is dropped;
//   * ready/cancel only write the mailbox / active id, never game objects;
//   * TakeReadyBattleRequest is a destructive read and is game-thread only.

#include <cstdint>

namespace crprobe {
namespace battlepicker {

// battle_picker_bridge.cpp:8-12 (ReadyBattleRequest); 49 keeps the Android
// capacity (48 characters plus NUL).
struct ReadyBattleRequest {
  std::uint64_t request_id = 0;
  std::int64_t model_generation = 0;
  char ai_id[49] = {};
};

// The iOS half that BattlePickerRouter.java provides on Android.
//
// request: called on the game thread with a request id the bridge has already
// recorded as active. The host owns UI-thread dispatch and policy preloading
// (BattlePickerRouter.java:53-54, 121-156) and must return true when it has
// taken ownership of the click, false when it declines or cannot present.
// After returning true it must eventually call OnNativeBattleReady or
// OnNativeBattleCancelled exactly once for that id. The bridge calls the host
// without its mutex, so callbacks may arrive on any thread and a synchronous
// callback from inside request() is supported (the implementation and its tests
// exercise both orders). (Android's requestFromNative returns false only after
// reverting its pending CAS, BattlePickerRouter.java:56-59.)
//
// The bridge copies this struct. `context` must stay valid for the process
// lifetime, matching the Android router class, which is a static JVM class.
struct BattlePickerHost {
  void *context = nullptr;
  bool (*request)(void *context, std::uint64_t request_id) = nullptr;
  // iOS-only: the product face may already own the AI selection (the shell's
  // AI page).  Android's picker dialog is then replaced by that page, but the
  // request id, the model preload and the ready mailbox stay the bridge's.
  // Called with an id the bridge has recorded active; must run the same
  // finishReady hand-off (preload + nativeOnBattleReady).  Null keeps the
  // click-only presentation route.
  bool (*select)(void *context, std::uint64_t request_id, const char *ai_id) = nullptr;
};

// Android: InitBattlePickerBridge(JavaVM*, JNIEnv*) -> FindClass +
// GetStaticMethodID (battle_picker_bridge.cpp:42-68). iOS: installs the host
// presentation half.
//
// Fail-closed and idempotent, like the Android original: a null host (or a
// host without `request`) leaves the bridge disabled and returns false; once a
// usable host is installed a second call reports true only for the same
// (request, context) pair and never replaces the installed host.
bool InitBattlePickerBridge(const BattlePickerHost *host);

// Process-init install site (Android: JNI_OnLoad -> cr_replay_probe.cpp:9422).
//
// The Android init resolves the router class by name (FindClass) and leaves
// the bridge disabled when the class is absent. iOS has no JavaVM, so the
// presentation half of BattlePickerRouter.java:44-205 is a client-provided C
// symbol:
//
//   extern "C" bool crprobe_battle_picker_request(std::uint64_t request_id);
//
// This installs a host whose request resolves that symbol with dlsym at call
// time (the client image may load after this dylib) and returns false while it
// is missing -- the exact fail-closed behaviour of a legacy APK without the
// router class. A client that provides the symbol must then report the result
// through crprobe_battle_picker_native_on_ready/_on_cancelled below.
bool InstallBattlePickerAbiHost();

// True while a request route is installed and its presentation symbol is
// resolvable (Android: g_router_class != null).
//
// EXACT LIMITATION (F4): in the product dylib probe_battle_picker_host.mm
// defines crprobe_battle_picker_request in the same image, so
// dlsym(RTLD_DEFAULT, ...) always succeeds once host.mm is linked.  A true
// result therefore proves "route installed + built-in presentation half
// loadable", not "an external/client-owned callback is present".  The
// bridge-only absent-host test (no host.mm) is the only build where this

// H-A/report.md.
bool BattlePickerHostInstalled();

// iOS-only lifecycle counterpart of a UIKit scene disconnect: the Android JVM
// class cannot go away, a scene's picker host can. Drops the host and the
// whole mailbox. The request-id counter stays monotonic so a later host can
// never receive an id that was already handed out.
//

// observes UISceneDidDisconnectNotification and UIApplicationWillTerminateNotification
// (NSApplicationWillTerminateNotification on macOS). A scene disconnect only
// cancels the in-flight request through nativeOnBattleCancelled and keeps the
// route installed, exactly as the Android router class survives Activity
// recreation; a terminate notification calls this function.  In-flight race:
// RequestBattlePickerFromGameThread copies g_host under the mutex and calls
// host.request() after releasing it; shutdown can clear g_host and the scene
// host may free `context` while that call is in flight.  Terminate is the last
// notification of the process, so the window is bounded; any other caller must
// quiesce in-flight requests first, or keep `context` alive for the process
// lifetime.
void ShutdownBattlePickerBridge();

// battle_picker_bridge.cpp:70-113. Call only on the game thread for a
// dynamically verified main-lobby Battle click while the offline local-match
// route is armed. True means the picker owns this click. This and
// RequestBattlePickerSelection below are the two carriers of ONE body: the
// original has a single entry (the click observer calls it and it calls
// BattlePickerRouter.requestFromNative). They differ only in which host
// callback the body invokes -- never in the one-request guard, the id
// allocation, the rollback or the return contract.
bool RequestBattlePickerFromGameThread();

// The same one-request/tokenised hand-off when the product face already owns
// the AI selection (iOS-only carrier of the body above; Android's modal
// picker is replaced by the face's own page). The bridge records the request
// id and calls the host's `select` callback, which must preload that model
// and report OnNativeBattleReady/OnNativeBattleCancelled exactly once. The
// caller never supplies a fixture: prepareMatch builds it from the engine
// deck, exactly as the Android picker's finishReady path. Returns false when
// the id is not a catalog id, no selection route is installed, or the host
// declines. A second call while a request is pending is not a new request;
// it returns true because the picker already owns it.
bool RequestBattlePickerSelection(const char *ai_id);

// battle_picker_bridge.cpp:115-123. Game thread only; destructive read.
bool TakeReadyBattleRequest(ReadyBattleRequest *out);

// battle_picker_bridge.cpp:125-130. Use when the native lobby/match generation
// changes before a handoff. Clears the active id AND a queued ready under the
// bridge mutex; a dropped start attempt is projected once on the ordered host
// channel (battle_start_cancelled), so the product face leaves its waiting
// state. Re-entry is admitted once the presentation half has released the
// request it was preloading: this bridge token is free immediately, but the
// host keeps its own one-pending guard for up to the bounded 120 s preload --
// the counterpart of Java's pendingRequest, which only finishReady/cancel
// clear, not the native forget (battle_picker_bridge.cpp:125-130).
void ForgetBattlePickerRequest();

// battle_picker_bridge.cpp:23-29.
bool ValidAiId(const char *id);

// main_battle_button_observer.inc:17-18 -- the ONE definition of the original
// click gate (g_local_boot_ready && g_local_deck_storage). It is bound into
// the native BattlePage click observer and evaluated by every click carrier
// at click time, before the request body above: the native observer, the
// local-main-battle-click verb, and the product face's request entry, which
// the shell calls synchronously from its Battle click. The request bodies
// never evaluate it: a non-click caller of the request unit is not gated on
// Home, a failed gate consumes nothing, so no caller is permanently declined.
// Defined at the picker-route install site (probe_bootstrap.cpp, next to the
// observer configure() call).
bool ClickRouteReady();

// Android JNI exports (battle_picker_bridge.cpp:134-169). Callable from any
// thread; both only write the mailbox / active id.
void OnNativeBattleReady(std::uint64_t request_id, const char *ai_id,
                         std::int64_t model_generation);
void OnNativeBattleCancelled(std::uint64_t request_id);

}  // namespace battlepicker
}  // namespace crprobe

extern "C" {

// Stable C entry points for the ObjC++ picker, mirroring the JNI symbol pair
// Java_com_firstlight_offline_BattlePickerRouter_nativeOnBattleReady /
// ..._nativeOnBattleCancelled. The dylib is built with -fvisibility=hidden
// (build.sh:227-228), so these carry the same default visibility the JNI
// have on Android.
__attribute__((visibility("default")))
void crprobe_battle_picker_native_on_ready(std::uint64_t request_id,
                                           const char *ai_id,
                                           std::int64_t model_generation);
__attribute__((visibility("default")))
void crprobe_battle_picker_native_on_cancelled(std::uint64_t request_id);

}  // extern "C"
