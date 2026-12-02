#pragma once

#include <cstdint>

// Probe-side counterpart of the Android native-render touch path
// (FL-Royale/baseline/native_runner/probe/native_touch_interceptor.cpp and
// native_touch_probe_glue.inc).
//
// The Android build installs a JNI inline hook at GameApp.nOnTouchEvent and
// consumes/forwards MotionEvents.  iOS has no Java/JNI event entry at all
// (`nm` on the client executable exposes no Java_* / JNI_OnLoad symbol; the
// host is a native app), so the Android hook has exactly one iOS counterpart:
// the UIKit event dispatcher -[UIApplication sendEvent:].  This module swizzles
// that method (an ObjC runtime install, the same class of anchor as
// probe_render_gate.mm) and translates every UITouch in the UIEvent into the
// Android pointer-event shape (DOWN/UP/MOVE/CANCEL + x/y + pointer id).  An
// event that the state machine does not consume is forwarded to the saved
// original IMP, which is the iOS form of Android's forward_original().
//
// The platform-independent part -- hand hit-testing, arena capture, selection
// revision, generation scoping and the consume/forward decision -- is shared by
// both callers and also remains reachable through the `native-touch` control
// verb for probe-driven replay.
namespace crprobe {

struct NativeTouchBindings {
  // Returns true while a native-render match is live and not finalized.
  bool (*is_ready)(void *context) = nullptr;
  // Changes whenever configure/reset publishes a new manager; the selection is
  // scoped to this token so it cannot leak into a later match.
  std::uint64_t (*generation)(void *context) = nullptr;
  // Submits one hand action with the already-derived world coordinates.  The
  // Android port only enqueues here (+2 tick mailbox) and never waits on the
  // touch thread; the iOS bridge deploy entry is still synchronous.
  bool (*submit_hand_action)(void *context, std::int32_t owner, std::int32_t hand_index, std::int32_t world_x,
                             std::int32_t world_y) = nullptr;
  void *context = nullptr;
  // Optional UIKit->engine viewport mapping.  Receives the point in window
  // coordinates plus the window's bounds size (points) and must produce the
  // logical 1080x1920 input pixel.  When null the conduit uses the aspect-fit
  // mapping of native_touch_map_view_point(), which is what the native-render
  // presenter produces: the 1080x1920 logical surface is scaled uniformly and
  // letterboxed inside the client view.
  bool (*map_view_point)(void *context, double view_x, double view_y, double view_width, double view_height,
                         std::int32_t *pixel_x, std::int32_t *pixel_y) = nullptr;
};

struct NativeTouchSelectionSnapshot {
  std::int32_t owner = -1;
  std::int32_t hand_index = -1;
  std::uint64_t revision = 0;
  std::uint64_t generation = 0;
  bool gesture_captured = false;
};

// Actions match Android MotionEvent: DOWN=0, UP=1, MOVE=2, CANCEL=3.
enum NativeTouchAction : std::int32_t {
  kNativeTouchDown = 0,
  kNativeTouchUp = 1,
  kNativeTouchMove = 2,
  kNativeTouchCancel = 3,
};

void native_touch_bind(const NativeTouchBindings &bindings);

// Feeds one pointer event through the state machine.  Returns true when the
// event was consumed (the stock UI would not have received it).
bool native_touch_event(std::int32_t action, std::int32_t x, std::int32_t y, std::int32_t pointer_id);

// ---- UIKit event conduit (Android install_native_touch_interceptor + hook) ----
//
// Binds the callbacks and arms -[UIApplication sendEvent:].  Returns true only
// when the hook is installed; an incomplete binding set is rejected exactly
// like the Android installer (native_touch_interceptor.cpp:228-231).
bool install_native_touch_interceptor(const NativeTouchBindings &bindings);

// Idempotently arms the -[UIApplication sendEvent:] interception with the
// currently bound callbacks.  Called by install_native_touch_interceptor()
// and by the deferred dyld add-image retry.
bool native_touch_install_hook();

// Restores the original -[UIApplication sendEvent:] IMP, drops every tracked
// touch pointer and clears the selection/capture state.
void native_touch_uninstall();

bool native_touch_hook_installed();

// Translates one UIEvent through the state machine.  Returns true when every
// relevant touch in the event was consumed and the event must NOT reach the
// original -[UIApplication sendEvent:] implementation (Android: consume=true).
bool native_touch_handle_ui_event(void *event);

// Aspect-fit mapping from a UIView point (points) to the logical 1080x1920
// input pixel.  Public so the mapping can be host-tested without UIKit.
bool native_touch_map_view_point(double view_x, double view_y, double view_width, double view_height,
                                 std::int32_t *pixel_x, std::int32_t *pixel_y);

struct NativeTouchConduitStats {
  std::uint64_t install_attempts = 0;
  std::uint64_t install_failures = 0;
  std::uint64_t events = 0;
  std::uint64_t touches = 0;
  std::uint64_t consumed = 0;
  std::uint64_t forwarded = 0;
  std::uint64_t suppressed_events = 0;
  std::uint64_t unmapped_touches = 0;
};
NativeTouchConduitStats native_touch_conduit_stats();

NativeTouchSelectionSnapshot native_touch_selection_snapshot();
void native_touch_clear_selection();

// iOS-only debug reset (not a parity unit): the probe control surface uses it
// to drop a stale selection when the host clears it or drives a scene.  Kept

// relationship is "declaration + definition only, zero callers".
void native_touch_clear_debug_state();

} // namespace crprobe
