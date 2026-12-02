#include "probe_native_touch.h"

#include "probe_native_touch_layout.h"
#include "probe_log.h"

#include <pthread.h>

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>
#endif

namespace crprobe {
namespace {

enum class CaptureKind : std::int32_t { None = 0, Hand = 1, Arena = 2 };

struct GestureCapture {
  CaptureKind kind = CaptureKind::None;
  std::int32_t pointer_id = -1;
  std::int32_t owner = -1;
  std::int32_t hand_index = -1;
};

NativeTouchBindings g_bindings;
pthread_mutex_t g_bindings_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t g_touch_mutex = PTHREAD_MUTEX_INITIALIZER;
GestureCapture g_capture;
NativeTouchSelectionSnapshot g_selection;

// Binds are published by the probe server thread; touch delivery and the probe
// verb both read the callbacks.  A snapshot avoids a torn read without holding
// any lock across a callback.
NativeTouchBindings bindings_snapshot() {
  pthread_mutex_lock(&g_bindings_mutex);
  NativeTouchBindings copy = g_bindings;
  pthread_mutex_unlock(&g_bindings_mutex);
  return copy;
}

bool native_render_ready() {
  const NativeTouchBindings bindings = bindings_snapshot();
  return bindings.is_ready != nullptr && bindings.is_ready(bindings.context);
}

std::uint64_t native_render_generation() {
  const NativeTouchBindings bindings = bindings_snapshot();
  return bindings.generation == nullptr ? 0 : bindings.generation(bindings.context);
}

void clear_capture_locked() { g_capture = {}; }

void clear_selection_locked() {
  if (g_selection.owner != -1 || g_selection.hand_index != -1) {
    g_selection.owner = -1;
    g_selection.hand_index = -1;
    ++g_selection.revision;
  }
}

// --------------------------------------------------------------------------
// UIKit event conduit
//
// Android source of truth: native_touch_interceptor.cpp
//   :73-78    forward_original()      -> the saved -[UIApplication sendEvent:] IMP
//   :81-201   native_touch_game_app_hook() -> crprobe_send_event()
//   :222-266  install_native_touch_interceptor() -> native_touch_install_hook()
//
// Only the C face of the ObjC runtime is used, so this translation unit stays
// plain C++17 and the macOS slice of the dylib builds without UIKit.
// --------------------------------------------------------------------------
#if defined(__APPLE__)

using Id = void *;
using Sel = void *;

// 64-bit Darwin CGFloat is double; these mirror CGPoint/CGSize/CGRect layout.
struct CGPointLike {
  double x;
  double y;
};
struct CGSizeLike {
  double width;
  double height;
};
struct CGRectLike {
  CGPointLike origin;
  CGSizeLike size;
};

using ObjcSendId = Id (*)(Id, Sel);
using ObjcSendIdId = Id (*)(Id, Sel, Id);
using ObjcSendLong = long (*)(Id, Sel);
using ObjcSendULong = unsigned long (*)(Id, Sel);
using ObjcSendIdULong = Id (*)(Id, Sel, unsigned long);
using ObjcSendPointId = CGPointLike (*)(Id, Sel, Id);
using ObjcSendRect = CGRectLike (*)(Id, Sel);
using SendEventImp = void (*)(Id, Sel, Id);

// UITouchPhase values (UIKit headers are intentionally not imported).
constexpr long kTouchPhaseBegan = 0;
constexpr long kTouchPhaseMoved = 1;
constexpr long kTouchPhaseEnded = 3;
constexpr long kTouchPhaseCancelled = 4;
// UIEventTypeTouches == 0.
constexpr long kEventTypeTouches = 0;

constexpr std::size_t kMaxTrackedTouches = 8;

struct TrackedTouch {
  Id touch = nullptr;
  std::int32_t pointer_id = -1;
};
TrackedTouch g_tracked_touches[kMaxTrackedTouches];
pthread_mutex_t g_pointer_mutex = PTHREAD_MUTEX_INITIALIZER;
std::int32_t g_next_pointer_id = 1;

std::atomic<bool> g_hook_installed{false};
std::atomic<bool> g_hook_enabled{true};
std::atomic<bool> g_image_watch_registered{false};
pthread_mutex_t g_install_mutex = PTHREAD_MUTEX_INITIALIZER;
SendEventImp g_original_send_event = nullptr;

std::atomic<std::uint64_t> g_install_attempts{0};
std::atomic<std::uint64_t> g_install_failures{0};
std::atomic<std::uint64_t> g_events{0};
std::atomic<std::uint64_t> g_touches{0};
std::atomic<std::uint64_t> g_consumed_touches{0};
std::atomic<std::uint64_t> g_forwarded_touches{0};
std::atomic<std::uint64_t> g_suppressed_events{0};
std::atomic<std::uint64_t> g_unmapped_touches{0};

inline Id send_id(Id receiver, const char *selector) {
  return reinterpret_cast<ObjcSendId>(objc_msgSend)(receiver, sel_registerName(selector));
}

inline long send_long(Id receiver, const char *selector) {
  return reinterpret_cast<ObjcSendLong>(objc_msgSend)(receiver, sel_registerName(selector));
}

inline unsigned long send_ulong(Id receiver, const char *selector) {
  return reinterpret_cast<ObjcSendULong>(objc_msgSend)(receiver, sel_registerName(selector));
}

inline Id send_id_ulong(Id receiver, const char *selector, unsigned long argument) {
  return reinterpret_cast<ObjcSendIdULong>(objc_msgSend)(receiver, sel_registerName(selector), argument);
}

inline CGPointLike send_point_id(Id receiver, const char *selector, Id argument) {
  return reinterpret_cast<ObjcSendPointId>(objc_msgSend)(receiver, sel_registerName(selector), argument);
}

inline CGRectLike send_rect(Id receiver, const char *selector) {
  return reinterpret_cast<ObjcSendRect>(objc_msgSend)(receiver, sel_registerName(selector));
}

// Stable pointer id per UITouch object for the life of one gesture.  Android
// receives the Java pointer id in the JNI signature; UIKit instead hands us an
// object per finger, so the same finger keeps the same id until it lifts.
std::int32_t tracked_pointer_id(Id touch) {
  std::int32_t pointer_id = -1;
  pthread_mutex_lock(&g_pointer_mutex);
  for (const TrackedTouch &tracked : g_tracked_touches) {
    if (tracked.touch == touch && tracked.pointer_id >= 0) {
      pointer_id = tracked.pointer_id;
      break;
    }
  }
  pthread_mutex_unlock(&g_pointer_mutex);
  return pointer_id;
}

std::int32_t acquire_pointer_id(Id touch) {
  std::int32_t pointer_id = tracked_pointer_id(touch);
  if (pointer_id >= 0) return pointer_id;
  pthread_mutex_lock(&g_pointer_mutex);
  for (TrackedTouch &tracked : g_tracked_touches) {
    if (tracked.touch == nullptr) {
      pointer_id = g_next_pointer_id++;
      if (g_next_pointer_id > 1000000) g_next_pointer_id = 1;
      tracked.touch = touch;
      tracked.pointer_id = pointer_id;
      break;
    }
  }
  pthread_mutex_unlock(&g_pointer_mutex);
  return pointer_id;
}

void release_pointer_id(Id touch) {
  pthread_mutex_lock(&g_pointer_mutex);
  for (TrackedTouch &tracked : g_tracked_touches) {
    if (tracked.touch == touch) {
      tracked.touch = nullptr;
      tracked.pointer_id = -1;
      break;
    }
  }
  pthread_mutex_unlock(&g_pointer_mutex);
}

void reset_tracked_touches() {
  pthread_mutex_lock(&g_pointer_mutex);
  for (TrackedTouch &tracked : g_tracked_touches) {
    tracked.touch = nullptr;
    tracked.pointer_id = -1;
  }
  g_next_pointer_id = 1;
  pthread_mutex_unlock(&g_pointer_mutex);
}

std::int32_t action_for_phase(long phase) {
  switch (phase) {
    case kTouchPhaseBegan:
      return kNativeTouchDown;
    case kTouchPhaseMoved:
      return kNativeTouchMove;
    case kTouchPhaseEnded:
      return kNativeTouchUp;
    case kTouchPhaseCancelled:
      return kNativeTouchCancel;
    default:
      // Stationary (2) and the region phases (5..7) carry no pointer action;
      // Android's SurfaceView normalizes them away before the JNI entry.
      return -1;
  }
}

#else  // !__APPLE__

// This dylib is Darwin-only; the stubs keep a foreign host build honest.
constexpr std::int32_t action_for_phase(long) { return -1; }

#endif  // __APPLE__

} // namespace

void native_touch_bind(const NativeTouchBindings &bindings) {
  pthread_mutex_lock(&g_bindings_mutex);
  g_bindings = bindings;
  pthread_mutex_unlock(&g_bindings_mutex);
}

bool native_touch_event(std::int32_t action, std::int32_t x, std::int32_t y, std::int32_t pointer_id) {
  const bool ready = native_render_ready();
  const std::uint64_t generation = ready ? native_render_generation() : 0;
  bool consume = false;
  bool selected = false;
  bool submit = false;
  std::int32_t submit_owner = -1;
  std::int32_t submit_hand_index = -1;
  std::int32_t selected_owner = -1;
  std::int32_t selected_hand_index = -1;
  cr_native_touch::WorldPoint submit_point;

  pthread_mutex_lock(&g_touch_mutex);
  bool invalidated_captured_pointer = false;
  if (g_selection.generation != generation) {
    invalidated_captured_pointer = g_capture.kind != CaptureKind::None && g_capture.pointer_id == pointer_id;
    clear_capture_locked();
    clear_selection_locked();
    g_selection.generation = generation;
  }
  const bool captured_pointer = g_capture.kind != CaptureKind::None && g_capture.pointer_id == pointer_id;

  if (invalidated_captured_pointer) {
    // The matching DOWN belonged to the previous manager generation.
    consume = true;
  } else if (!ready) {
    // If native-render disappeared during a captured gesture, consume its tail
    // so the stock UI never receives an orphan UP/CANCEL.  Otherwise clear the
    // stale selection and leave the event completely untouched.
    if (captured_pointer) {
      consume = true;
      if (action == kNativeTouchUp || action == kNativeTouchCancel) {
        clear_capture_locked();
      }
    } else {
      clear_capture_locked();
    }
    clear_selection_locked();
  } else if (action == kNativeTouchDown && g_capture.kind == CaptureKind::None) {
    const cr_native_touch::HandHit hand =
        cr_native_touch::hand_at_pixel(cr_native_touch::kNativeRender1080x1920, x, y);
    if (hand.hit) {
      g_capture = {CaptureKind::Hand, pointer_id, hand.owner, hand.hand_index};
      consume = true;
    } else if (g_selection.owner >= 0 && g_selection.hand_index >= 0 &&
               cr_native_touch::arena_contains_pixel(cr_native_touch::kNativeRender1080x1920, x, y)) {
      g_capture = {CaptureKind::Arena, pointer_id, g_selection.owner, g_selection.hand_index};
      consume = true;
    }
  } else if (captured_pointer) {
    consume = true;
    if (action == kNativeTouchUp) {
      if (g_capture.kind == CaptureKind::Hand) {
        const cr_native_touch::HandHit hand =
            cr_native_touch::hand_at_pixel(cr_native_touch::kNativeRender1080x1920, x, y);
        if (hand.hit && hand.owner == g_capture.owner && hand.hand_index == g_capture.hand_index) {
          g_selection.owner = hand.owner;
          g_selection.hand_index = hand.hand_index;
          ++g_selection.revision;
          selected = true;
          selected_owner = hand.owner;
          selected_hand_index = hand.hand_index;
        }
      } else if (g_capture.kind == CaptureKind::Arena && g_selection.owner == g_capture.owner &&
                 g_selection.hand_index == g_capture.hand_index &&
                 cr_native_touch::arena_contains_pixel(cr_native_touch::kNativeRender1080x1920, x, y)) {
        submit = true;
        submit_owner = g_capture.owner;
        submit_hand_index = g_capture.hand_index;
        submit_point = cr_native_touch::arena_pixel_to_world(cr_native_touch::kNativeRender1080x1920, x, y);
      }
      clear_capture_locked();
    } else if (action == kNativeTouchCancel) {
      clear_capture_locked();
    } else if (action != kNativeTouchMove) {
      // Pointer DOWN/UP are normalized to 0/1 by the Java SurfaceView.
      // Unknown terminal-like actions are swallowed for this captured
      // pointer but do not mutate the selection.
    }
  }
  g_selection.gesture_captured = g_capture.kind != CaptureKind::None;
  const std::uint64_t selection_revision = g_selection.revision;
  pthread_mutex_unlock(&g_touch_mutex);

  if (selected) {
    CRPROBE_LOGI("selected native-render hand owner=%d slot=%d revision=%llu", selected_owner, selected_hand_index,
                 static_cast<unsigned long long>(selection_revision));
  }

  if (submit) {
    const NativeTouchBindings bindings = bindings_snapshot();
    const bool queued = bindings.submit_hand_action != nullptr &&
                        bindings.submit_hand_action(bindings.context, submit_owner, submit_hand_index,
                                                    submit_point.x, submit_point.y);
    if (queued) {
      pthread_mutex_lock(&g_touch_mutex);
      if (g_selection.owner == submit_owner && g_selection.hand_index == submit_hand_index) {
        clear_selection_locked();
      }
      const std::uint64_t revision = g_selection.revision;
      pthread_mutex_unlock(&g_touch_mutex);
      CRPROBE_LOGI("queued native-render placement owner=%d slot=%d world=(%d,%d) revision=%llu", submit_owner,
                   submit_hand_index, submit_point.x, submit_point.y,
                   static_cast<unsigned long long>(revision));
    } else {
      CRPROBE_LOGE("native-render placement queue rejected owner=%d slot=%d world=(%d,%d)", submit_owner,
                   submit_hand_index, submit_point.x, submit_point.y);
    }
  }

  return consume;
}

bool native_touch_map_view_point(double view_x, double view_y, double view_width, double view_height,
                                 std::int32_t *pixel_x, std::int32_t *pixel_y) {
  if (pixel_x == nullptr || pixel_y == nullptr) return false;
  if (!(view_width > 0.0) || !(view_height > 0.0)) return false;  // also rejects NaN
  const cr_native_touch::Layout &layout = cr_native_touch::kNativeRender1080x1920;
  const double layout_width = static_cast<double>(layout.screen_width);
  const double layout_height = static_cast<double>(layout.screen_height);
  const double scale_x = view_width / layout_width;
  const double scale_y = view_height / layout_height;
  // Uniform aspect-fit, exactly how the 1080x1920 logical surface is presented:
  // the shorter axis is letterboxed, so a border pixel never maps into a cell.
  const double scale = scale_x < scale_y ? scale_x : scale_y;
  if (!(scale > 0.0)) return false;
  const double offset_x = (view_width - layout_width * scale) * 0.5;
  const double offset_y = (view_height - layout_height * scale) * 0.5;
  const double raw_x = (view_x - offset_x) / scale;
  const double raw_y = (view_y - offset_y) / scale;
  if (!std::isfinite(raw_x) || !std::isfinite(raw_y)) return false;
  const double rounded_x = std::floor(raw_x + 0.5);
  const double rounded_y = std::floor(raw_y + 0.5);
  // The layout hit tests reject out-of-screen points; keep the int cast defined.
  if (rounded_x < -2147483648.0 || rounded_x > 2147483647.0 || rounded_y < -2147483648.0 ||
      rounded_y > 2147483647.0) {
    return false;
  }
  *pixel_x = static_cast<std::int32_t>(rounded_x);
  *pixel_y = static_cast<std::int32_t>(rounded_y);
  return true;
}

bool native_touch_handle_ui_event(void *event_pointer) {
#if !defined(__APPLE__)
  (void)event_pointer;
  return false;
#else
  Id event = static_cast<Id>(event_pointer);
  if (event == nullptr) return false;
  g_events.fetch_add(1, std::memory_order_relaxed);
  if (send_long(event, "type") != kEventTypeTouches) return false;
  Id touches = send_id(event, "allTouches");
  if (touches == nullptr) return false;
  Id array = send_id(touches, "allObjects");
  if (array == nullptr) return false;
  const unsigned long count = send_ulong(array, "count");
  if (count == 0) return false;

  const NativeTouchBindings bindings = bindings_snapshot();
  bool any_relevant = false;
  bool all_consumed = true;
  for (unsigned long index = 0; index < count; ++index) {
    Id touch = send_id_ulong(array, "objectAtIndex:", index);
    if (touch == nullptr) continue;
    const std::int32_t action = action_for_phase(send_long(touch, "phase"));
    if (action < 0) {
      // Stationary / region phases carry no pointer action.  A touch we do
      // not already own still belongs to the stock UI, so the event must be
      // forwarded instead of silently starving that finger.
      if (tracked_pointer_id(touch) < 0) all_consumed = false;
      continue;
    }

    // Use the window's coordinate space: the native-render presenter is a
    // full-window MetalView, while -[UITouch view] can be a small subview
    // (button, HUD label) whose bounds are not the presentation frame.
    // locationInView:nil is documented as window coordinates.
    Id reference_view = send_id(touch, "window");
    Id coordinate_target = nullptr;
    if (reference_view == nullptr) {
      // The touch outlived its window: fall back to the view it began in.
      reference_view = send_id(touch, "view");
      coordinate_target = reference_view;
    }
    if (reference_view == nullptr) {
      g_unmapped_touches.fetch_add(1, std::memory_order_relaxed);
      all_consumed = false;
      continue;
    }

    const CGPointLike point = send_point_id(touch, "locationInView:", coordinate_target);
    const CGRectLike bounds = send_rect(reference_view, "bounds");
    std::int32_t pixel_x = 0;
    std::int32_t pixel_y = 0;
    const bool mapped =
        bindings.map_view_point != nullptr
            ? bindings.map_view_point(bindings.context, point.x, point.y, bounds.size.width, bounds.size.height,
                                      &pixel_x, &pixel_y)
            : native_touch_map_view_point(point.x, point.y, bounds.size.width, bounds.size.height, &pixel_x,
                                          &pixel_y);
    if (!mapped) {
      g_unmapped_touches.fetch_add(1, std::memory_order_relaxed);
      all_consumed = false;
      continue;
    }

    const std::int32_t pointer_id = acquire_pointer_id(touch);
    if (pointer_id < 0) {
      // All eight finger slots are busy: leave this event to the stock UI.
      all_consumed = false;
      continue;
    }

    any_relevant = true;
    g_touches.fetch_add(1, std::memory_order_relaxed);
    const bool consumed = native_touch_event(action, pixel_x, pixel_y, pointer_id);
    if (consumed) {
      g_consumed_touches.fetch_add(1, std::memory_order_relaxed);
    } else {
      g_forwarded_touches.fetch_add(1, std::memory_order_relaxed);
      all_consumed = false;
    }
    if (action == kNativeTouchUp || action == kNativeTouchCancel) release_pointer_id(touch);
  }

  if (!any_relevant) return false;
  if (all_consumed) g_suppressed_events.fetch_add(1, std::memory_order_relaxed);
  return all_consumed;
#endif
}

#if defined(__APPLE__)
namespace {

// Android forward_original(): hand the event back to the stock entry point.
//
// Consumption granularity: Android receives one pointer per MotionEvent, so a
// consumed pointer never reaches the stock GameApp entry.  A UIEvent can carry
// several UITouches, and UIKit has no per-touch delivery hook, so the whole
// event is swallowed only when every relevant touch was consumed.  If any
// finger is not ours the event is forwarded intact; a captured finger is then
// visible to the stock UI only during genuine multi-touch, never on a
// single-finger gesture.
void crprobe_send_event(Id self, Sel command, Id event) {
  if (native_touch_handle_ui_event(event)) return;  // consumed: stock UI never sees it
  SendEventImp original = g_original_send_event;
  if (original != nullptr) original(self, command, event);
}

void on_image_added(const struct mach_header *header, intptr_t slide) {
  (void)header;
  (void)slide;
  if (g_hook_installed.load(std::memory_order_acquire)) return;
  if (!g_hook_enabled.load(std::memory_order_acquire)) return;
  // Cheap gate: the add-image callback fires for every image dyld maps
  // (including the ~80 already resident at load).  Only when UIKit's
  // application class exists is a real install attempt worth recording.
  if (objc_getClass("UIApplication") == nullptr) return;
  (void)native_touch_install_hook();
}

void ensure_image_watch() {
  if (g_image_watch_registered.exchange(true, std::memory_order_acq_rel)) return;
  // Fires immediately for every already-loaded image and again for each image
  // dyld adds later, so the hook lands as soon as UIKit is present no matter
  // whether it was linked before or after this dylib.
  _dyld_register_func_for_add_image(&on_image_added);
}

} // namespace
#endif  // __APPLE__

bool native_touch_install_hook() {
#if !defined(__APPLE__)
  return false;
#else
  if (g_hook_installed.load(std::memory_order_acquire)) return true;
  if (!g_hook_enabled.load(std::memory_order_acquire)) return false;
  pthread_mutex_lock(&g_install_mutex);
  bool installed = g_hook_installed.load(std::memory_order_acquire);
  if (!installed) {
    g_install_attempts.fetch_add(1, std::memory_order_relaxed);
    Class application_class = objc_getClass("UIApplication");
    if (application_class != nullptr) {
      Method method = class_getInstanceMethod(application_class, sel_registerName("sendEvent:"));
      if (method != nullptr) {
        g_original_send_event = reinterpret_cast<SendEventImp>(method_getImplementation(method));
        method_setImplementation(method, reinterpret_cast<IMP>(&crprobe_send_event));
        g_hook_installed.store(true, std::memory_order_release);
        installed = true;
        CRPROBE_LOGI("native touch UIEvent hook installed -[UIApplication sendEvent:] original=%p",
                     reinterpret_cast<void *>(g_original_send_event));
      } else {
        CRPROBE_LOGE("native touch hook deferred: -[UIApplication sendEvent:] not found");
      }
    }
    if (!installed) g_install_failures.fetch_add(1, std::memory_order_relaxed);
  }
  pthread_mutex_unlock(&g_install_mutex);
  return installed;
#endif
}

bool native_touch_hook_installed() {
#if !defined(__APPLE__)
  return false;
#else
  return g_hook_installed.load(std::memory_order_acquire);
#endif
}


// Body parity in this function: incomplete-binding gate, bind publish, swizzle
// arm, and the deferred image-watch retry (ensure_image_watch) when UIKit is
// not loaded yet.
// Install-site parity: probe_bootstrap.cpp bootstrap_once() calls
// crprobe::install_probe_native_touch() (probe_engine_bridge.cpp) at process
// start with the callbacks already filled, matching the Android install from
// cr_replay_probe.cpp:9282-9283 (FirstLight_CR copy: 8413-8414).  The former
// load-time constructor that armed the swizzle without bindings is gone.
// Lifecycle: native_touch_install_hook() is idempotent; native_touch_uninstall()
// restores the saved IMP (callerless on both platforms); bindings are published
// under g_bindings_mutex.
bool install_native_touch_interceptor(const NativeTouchBindings &bindings) {
  // Android native_touch_interceptor.cpp:228-231 rejects an incomplete set
  // before touching the target prologue; the iOS conduit has the same gate.
  if (bindings.is_ready == nullptr || bindings.generation == nullptr ||
      bindings.submit_hand_action == nullptr) {
    CRPROBE_LOGE("native touch bindings are incomplete");
    return false;
  }
  native_touch_bind(bindings);
  g_hook_enabled.store(true, std::memory_order_release);
  const bool installed = native_touch_install_hook();
#if defined(__APPLE__)
  if (!installed) ensure_image_watch();
#endif
  return installed;
}

void native_touch_uninstall() {
#if defined(__APPLE__)
  g_hook_enabled.store(false, std::memory_order_release);
  pthread_mutex_lock(&g_install_mutex);
  if (g_hook_installed.load(std::memory_order_acquire) && g_original_send_event != nullptr) {
    Class application_class = objc_getClass("UIApplication");
    if (application_class != nullptr) {
      Method method = class_getInstanceMethod(application_class, sel_registerName("sendEvent:"));
      if (method != nullptr) {
        method_setImplementation(method, reinterpret_cast<IMP>(g_original_send_event));
      }
    }
  }
  g_original_send_event = nullptr;
  g_hook_installed.store(false, std::memory_order_release);
  pthread_mutex_unlock(&g_install_mutex);
  reset_tracked_touches();
#endif
  native_touch_clear_debug_state();
}

NativeTouchConduitStats native_touch_conduit_stats() {
  NativeTouchConduitStats stats;
#if defined(__APPLE__)
  stats.install_attempts = g_install_attempts.load(std::memory_order_relaxed);
  stats.install_failures = g_install_failures.load(std::memory_order_relaxed);
  stats.events = g_events.load(std::memory_order_relaxed);
  stats.touches = g_touches.load(std::memory_order_relaxed);
  stats.consumed = g_consumed_touches.load(std::memory_order_relaxed);
  stats.forwarded = g_forwarded_touches.load(std::memory_order_relaxed);
  stats.suppressed_events = g_suppressed_events.load(std::memory_order_relaxed);
  stats.unmapped_touches = g_unmapped_touches.load(std::memory_order_relaxed);
#endif
  return stats;
}


// snapshot under g_touch_mutex, gesture_captured derived from the live capture.
// Callers are probe-internal on both sides: the native-touch-status verb reads
// it through the included glue formatter (probe_native_touch_probe_glue.inc),
// the same role as Android's format_probe_native_touch_status.  Real UIKit
// touches drive the state through native_touch_event but never read it.
// Lifecycle: per call, no retained state; safe with no gesture.

NativeTouchSelectionSnapshot native_touch_selection_snapshot() {
  pthread_mutex_lock(&g_touch_mutex);
  NativeTouchSelectionSnapshot snapshot = g_selection;
  snapshot.gesture_captured = g_capture.kind != CaptureKind::None;
  pthread_mutex_unlock(&g_touch_mutex);
  return snapshot;
}


// capture + selection + gesture_captured cleared under g_touch_mutex, revision
// bumped only when a selection existed.
//
// Reference relationship: the Android helper is declaration + definition only
// and has no caller, so the unit carries no reference behavior.  The port keeps
// that shape deliberately: no product path and no probe verb calls this helper.
// The iOS-only debug surface that needs the same reset uses
// native_touch_clear_debug_state() below, so an iOS extra cannot turn this
// parity unit into a live probe-only call site.
// Lifecycle: idempotent, safe with no active touch; the generation token is
// retained, so re-entry keeps the reference DOWN/UP invalidation order.

void native_touch_clear_selection() {
  pthread_mutex_lock(&g_touch_mutex);
  clear_capture_locked();
  clear_selection_locked();
  g_selection.gesture_captured = false;
  pthread_mutex_unlock(&g_touch_mutex);
}


// Called by the native-touch-clear probe verb, by the visible-play "scene"
// driver (which latches g_stock_player_touch_active for its stock player
// scene and drops any stale replay selection first) and by
// native_touch_uninstall() teardown.  All three callers are probe/debug
// or callerless; none is a product path.  It deliberately repeats the clear
// instead of calling native_touch_clear_selection(), which must stay
// callerless like the reference helper.
void native_touch_clear_debug_state() {
  pthread_mutex_lock(&g_touch_mutex);
  clear_capture_locked();
  clear_selection_locked();
  g_selection.gesture_captured = false;
  pthread_mutex_unlock(&g_touch_mutex);
}


// bypassing install_native_touch_interceptor()'s gate and callback bind.  The
// install now runs once from probe_bootstrap.cpp bootstrap_once() through
// crprobe::install_probe_native_touch(), the same process-start position as
// Android's cr_replay_probe.cpp:9282-9283.

} // namespace crprobe
