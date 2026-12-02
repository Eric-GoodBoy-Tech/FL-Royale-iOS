// probe_render_gate.mm -- G6 iOS frame-presentation render gate (isolated file).
//
// WHY THIS FILE EXISTS
//   The Android probe controls rendering by interposing the eglSwapBuffers GOT
//   (cr_replay_probe.cpp:1510 cr_render_gate_swap_buffers / :1539
//   set_render_suppressed). iOS/macCatalyst has no EGL symbol -- the client
//   links Metal only -- so set_rendering has no target on the Android slot.

//   is the real iOS present path. This file locates it at runtime and installs
//   the gate there.
//
// WHERE THE GATE LANDS (the located G6 anchor)
//   The macCatalyst client main executable ("Nulls Royale") defines the renderer
//   view class `MetalView : UIView` whose layout is (otool -oV, __objc_const):
//     ivars:  _displayLink(CADisplayLink) @8  _renderPassDescriptor @16
//             _skipNextFrameCounter @24  _lastRequestedMaxFPS @28
//             _paused(BOOL) @32  _metalLayer(CAMetalLayer) @40  ...
//     method: -[MetalView setupCADisplayLinkForScreen:]
//     property: metalLayer  (T@"CAMetalLayer",R,N,V_metalLayer)
//   The presentation chain it drives is the standard one, and its selectors are


//   Two swizzles therefore cover the present path without touching engine code:
//     -[CAMetalLayer nextDrawable]              -> frame acquisition / the gate
//     -[_MTLCommandBuffer presentDrawable:]     -> the actual present (counted)
//   This is the same anchor the (Simulator) prior art swizzled in

//
// SEMANTICS (Android parity)
//   set_render_suppressed(true) must PAUSE presentation, not corrupt it. The
//   Android gate parks the frame thread in the swapBuffers hook. Here the frame
//   thread parks inside -[CAMetalLayer nextDrawable] while suppressed and is
//   released by a broadcast from the control thread. That preserves the frame
//   loop (once released, frames continue) -- the acceptance the G6 anchor asks
//   for ("replace the method and prove frames still run").
//
// CONTROL
//   * C API (probe_render_gate.h): crprobe_render_gate_set / _stats / _available.
//   * Env at load: CRPROBE_RENDER_GATE=1 arms the gate already suppressed.
//   * Env at load: CRPROBE_RENDER_GATE_LOG=1 starts a stderr telemetry thread
//     (used by the standalone runtime proof; silent otherwise).

#import <objc/runtime.h>

#include "probe_render_gate.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <atomic>
#include <pthread.h>

// Offline connection-error suppression tick (defined in probe_engine_bridge.cpp).
// The iOS frame anchor is -[CAMetalLayer nextDrawable], so this is where the
// per-frame pending-clear + 250ms dialog-dismiss run (Android counterpart:
// cr_render_gate_swap_buffers -> dismiss_native_dialogs_if_needed,
// cr_replay_probe.cpp:1516).
extern "C" void crprobe_modal_suppress_frame_tick(void);

// Consumes one accepted configure-native JSON before the next swap.
extern "C" void crprobe_native_render_frame_tick(void);

// Android cr_render_gate_swap_buffers:1515 observe_normal_start_controller_on_frame_thread:

extern "C" void crprobe_normal_start_observer_frame_tick(void);

namespace {

using Id = void *;
using Sel = void *;
using NextImp = Id (*)(Id, Sel);
using PresentImp = Id (*)(Id, Sel, Id);
using PresentMinImp = Id (*)(Id, Sel, Id, double);

std::atomic<std::uint64_t> g_next_drawable_calls{0};
std::atomic<std::uint64_t> g_next_drawable_blocks{0};
std::atomic<std::uint64_t> g_presents{0};
std::atomic<bool> g_suppressed{false};
std::atomic<bool> g_installed{false};

NextImp g_orig_next_drawable = nullptr;
PresentImp g_orig_present_drawable = nullptr;
PresentMinImp g_orig_present_min = nullptr;
thread_local int g_present_min_depth = 0;

pthread_mutex_t g_gate_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t g_gate_cond = PTHREAD_COND_INITIALIZER;
pthread_mutex_t g_install_mutex = PTHREAD_MUTEX_INITIALIZER;

void gate_log(const char *format, ...) {
  va_list args;
  va_start(args, format);
  std::fputs("[crprobe-render-gate] ", stderr);
  std::vfprintf(stderr, format, args);
  std::fputc('\n', stderr);
  std::fflush(stderr);
  va_end(args);
}

int env_flag(const char *name) {
  const char *value = std::getenv(name);
  if (value == nullptr) return 0;
  return std::atoi(value) != 0 ? 1 : 0;
}

// ---- the located G6 anchor: -[CAMetalLayer nextDrawable] --------------------
// Android FL-Royale/baseline/native_runner/probe/cr_replay_probe.cpp:1510-1524
// cr_render_gate_swap_buffers: run the
// per-frame work, park while suppressed, then call the saved original.
// Body: the modal dismiss/pending-clear tick (crprobe_modal_suppress_frame_tick

// is :1623 clear inside :1511 -> :1515 observer -> :1516 dismiss) runs BEFORE
// the park; the gate mutex is released before the original call, so a release
// can broadcast while a frame is in flight (:122-128 vs Android :1518-1520).
// Per-frame parity (re-verified R-04): the native-render mailbox (:1511) has

// behind CR_OFFLINE_LOGIN_PARSE_PROBE, which is never defined in the reference


// with the client's own 250 ms dismiss-all, now also on the headless path so the

// Install: install_gate() (:182-219) method_setImplementation on
// -[CAMetalLayer nextDrawable] (:191), armed by gate_constructor (:245-256) at
// dylib load = Android install_hooks at cr_replay_probe.cpp:9158.
// Call: every client frame-present path (the swizzled selector is the client's;
// the exported API only reports/arms it).
// Lifecycle: process lifetime, idempotent install, suppression state under
// g_gate_mutex/g_gate_cond; Android has no uninstall for this gate either.
Id gate_next_drawable(Id self, Sel command) {
  const std::uint64_t call_index = g_next_drawable_calls.fetch_add(1, std::memory_order_relaxed) + 1;
  // Android cr_render_gate_swap_buffers:1515 runs the observer BEFORE the
  // dialog-dismiss tick at :1516. Android order is native-render mailbox
  // (:1511) first, then the observer (:1515), then the dismiss (:1516).
  crprobe_native_render_frame_tick();
  crprobe_normal_start_observer_frame_tick();
  crprobe_modal_suppress_frame_tick();
  if (g_suppressed.load(std::memory_order_acquire)) {
    pthread_mutex_lock(&g_gate_mutex);
    while (g_suppressed.load(std::memory_order_acquire)) {
      pthread_cond_wait(&g_gate_cond, &g_gate_mutex);
    }
    pthread_mutex_unlock(&g_gate_mutex);
    g_next_drawable_blocks.fetch_add(1, std::memory_order_relaxed);
  }
  if (g_orig_next_drawable == nullptr) return nullptr;
  Id drawable = g_orig_next_drawable(self, command);
  if (env_flag("CRPROBE_RENDER_GATE_LOG") != 0 && call_index % 120 == 0) {
    gate_log("frame nextDrawable#%llu -> %s",
             static_cast<unsigned long long>(call_index), drawable != nullptr ? "drawable" : "nil");
  }
  return drawable;
}

// ---- the present itself: -[_MTLCommandBuffer presentDrawable:] -------------
Id gate_present_drawable(Id self, Sel command, Id drawable) {
  if (g_present_min_depth == 0) g_presents.fetch_add(1, std::memory_order_relaxed);
  if (g_orig_present_drawable == nullptr) return nullptr;
  return g_orig_present_drawable(self, command, drawable);
}

// The selector the client actually presents with (present in __objc_methname
// as "presentDrawable:afterMinimumDuration:"); counted once per frame.
Id gate_present_drawable_min(Id self, Sel command, Id drawable, double duration) {
  g_presents.fetch_add(1, std::memory_order_relaxed);
  if (g_orig_present_min == nullptr) return nullptr;
  g_present_min_depth += 1;
  Id result = g_orig_present_min(self, command, drawable, duration);
  g_present_min_depth -= 1;
  return result;
}

// Android cr_replay_probe.cpp:1539-1556 set_render_suppressed, exact state
// machine: an unchanged state succeeds without touching the gate; the first
// change is refused unless the swap slot and its saved original are installed.
// iOS has no EGL/GOT slot; the gate is the -[CAMetalLayer nextDrawable]
// swizzle, so "installed" is g_installed plus the saved IMP.  The exported C
// API returns this bool (probe_render_gate.h:42), matching Android's
// set_render_suppressed return, and the live control handler consumes it as
// ok=succeeded (probe_engine_bridge.cpp engine_render_json).
bool set_render_suppressed(bool suppress) {
  pthread_mutex_lock(&g_gate_mutex);
  if (g_suppressed.load(std::memory_order_acquire) == suppress) {
    pthread_mutex_unlock(&g_gate_mutex);
    return true;
  }
  if (!g_installed.load(std::memory_order_acquire) || g_orig_next_drawable == nullptr) {
    pthread_mutex_unlock(&g_gate_mutex);
    gate_log("render gate refused: suppressed=%d (not installed)", suppress ? 1 : 0);
    return false;
  }
  g_suppressed.store(suppress, std::memory_order_release);
  if (!suppress) pthread_cond_broadcast(&g_gate_cond);
  pthread_mutex_unlock(&g_gate_mutex);
  gate_log("render gate changed: suppressed=%d", suppress ? 1 : 0);
  return true;
}

bool install_gate() {
  if (g_installed.load(std::memory_order_acquire)) return true;
  pthread_mutex_lock(&g_install_mutex);
  if (!g_installed.load(std::memory_order_acquire)) {
    Class layer_class = objc_getClass("CAMetalLayer");
    if (layer_class != nullptr) {
      Method method = class_getInstanceMethod(layer_class, sel_registerName("nextDrawable"));
      if (method != nullptr) {
        g_orig_next_drawable = reinterpret_cast<NextImp>(method_getImplementation(method));
        method_setImplementation(method, reinterpret_cast<IMP>(&gate_next_drawable));
      }
    }
    Class command_buffer_class = objc_getClass("_MTLCommandBuffer");
    if (command_buffer_class == nullptr) command_buffer_class = objc_getClass("MTLCommandBuffer");
    if (command_buffer_class != nullptr) {
      Method method = class_getInstanceMethod(command_buffer_class, sel_registerName("presentDrawable:"));
      if (method != nullptr) {
        g_orig_present_drawable = reinterpret_cast<PresentImp>(method_getImplementation(method));
        method_setImplementation(method, reinterpret_cast<IMP>(&gate_present_drawable));
      }
      Method min_method = class_getInstanceMethod(
          command_buffer_class, sel_registerName("presentDrawable:afterMinimumDuration:"));
      if (min_method != nullptr) {
        g_orig_present_min = reinterpret_cast<PresentMinImp>(method_getImplementation(min_method));
        method_setImplementation(min_method, reinterpret_cast<IMP>(&gate_present_drawable_min));
      }
    }
    if (g_orig_next_drawable != nullptr) {
      g_installed.store(true, std::memory_order_release);
      gate_log("installed G6 gate: -[CAMetalLayer nextDrawable] orig=%p ; -[%s presentDrawable:] orig=%p",
               reinterpret_cast<void *>(g_orig_next_drawable),
               command_buffer_class != nullptr ? class_getName(command_buffer_class) : "(none)",
               reinterpret_cast<void *>(g_orig_present_drawable));
    }
  }
  pthread_mutex_unlock(&g_install_mutex);
  return g_installed.load(std::memory_order_acquire);
}

void *gate_reporter(void *) {
  std::uint64_t last_calls = 0;
  std::uint64_t last_presents = 0;
  for (int i = 0; i < 900; ++i) {  // ~90s at 100ms
    struct timespec pause {};
    pause.tv_sec = 0;
    pause.tv_nsec = 100 * 1000 * 1000;
    nanosleep(&pause, nullptr);
    const std::uint64_t calls = g_next_drawable_calls.load(std::memory_order_relaxed);
    const std::uint64_t presents = g_presents.load(std::memory_order_relaxed);
    if (calls != last_calls || presents != last_presents) {
      gate_log("tick nextDrawable=%llu presents=%llu blocked=%llu suppressed=%d installed=%d",
               static_cast<unsigned long long>(calls), static_cast<unsigned long long>(presents),
               static_cast<unsigned long long>(g_next_drawable_blocks.load(std::memory_order_relaxed)),
               g_suppressed.load(std::memory_order_acquire) ? 1 : 0,
               g_installed.load(std::memory_order_acquire) ? 1 : 0);
      last_calls = calls;
      last_presents = presents;
    }
  }
  gate_log("reporter exit");
  return nullptr;
}

__attribute__((constructor)) void gate_constructor() {
  if (env_flag("CRPROBE_RENDER_GATE") != 0) {
    g_suppressed.store(true, std::memory_order_release);
  }
  install_gate();
  if (env_flag("CRPROBE_RENDER_GATE_LOG") != 0) {
    pthread_t reporter = 0;
    if (pthread_create(&reporter, nullptr, &gate_reporter, nullptr) == 0) {
      pthread_detach(reporter);
    }
  }
}

}  // namespace

extern "C" CRPROBE_RENDER_GATE_EXPORT int crprobe_render_gate_install(void) {
  return install_gate() ? 1 : 0;
}

extern "C" CRPROBE_RENDER_GATE_EXPORT int crprobe_render_gate_available(void) {
  return install_gate() ? 1 : 0;
}

extern "C" CRPROBE_RENDER_GATE_EXPORT int crprobe_render_gate_set(int suppress) {
  // Android cr_replay_probe.cpp:1539-1556 returns the state machine's bool to
  // the control handler, which writes ok=succeeded (cr_replay_probe.cpp:7029-
  // 7036) and appends the gate error when it refused. The header-owned C ABI
  
  // returned now and the live caller consumes it.
  return set_render_suppressed(suppress != 0) ? 1 : 0;
}

extern "C" CRPROBE_RENDER_GATE_EXPORT int crprobe_render_gate_suppressed(void) {
  return g_suppressed.load(std::memory_order_acquire) ? 1 : 0;
}

extern "C" CRPROBE_RENDER_GATE_EXPORT void crprobe_render_gate_stats(std::uint64_t *next_drawable_calls,
                                                                    std::uint64_t *next_drawable_blocks,
                                                                    std::uint64_t *presents) {
  if (next_drawable_calls != nullptr) *next_drawable_calls = g_next_drawable_calls.load(std::memory_order_relaxed);
  if (next_drawable_blocks != nullptr) *next_drawable_blocks = g_next_drawable_blocks.load(std::memory_order_relaxed);
  if (presents != nullptr) *presents = g_presents.load(std::memory_order_relaxed);
}
