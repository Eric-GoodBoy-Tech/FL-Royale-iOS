#pragma once

// probe_render_gate.h -- G6 iOS frame-presentation render gate (isolated file).
//
// Android parity target: cr_replay_probe.cpp:1510-1552
//   cr_render_gate_swap_buffers()  -- the per-frame EGL swapBuffers hook that
//                                     BLOCKS the frame thread while
//                                     g_render_suppressed is true.
//   set_render_suppressed(bool)    -- "render off"/"render on" control.
//
// iOS/macCatalyst has no EGL/GOT slot (the client links Metal only). The G6
// equivalent present path that this gate intercepts is:
//   -[CAMetalLayer nextDrawable]          (per-frame CAMetalDrawable acquisition)
// and it counts -[_MTLCommandBuffer presentDrawable:] as the actual present.
//
// This header only declares the C API. The implementation lives in
// probe_render_gate.mm and installs the ObjC method swizzles from a Darwin
// library constructor, so embedding libcrprobe_ios.dylib is enough to arm it.

#include <cstdint>

#ifdef __cplusplus
extern "C" {
#endif

#define CRPROBE_RENDER_GATE_EXPORT __attribute__((visibility("default")))

// Idempotently (re)attempt installation of the two ObjC swizzles.
// Returns 1 once -[CAMetalLayer nextDrawable] is intercepted, 0 otherwise
// (e.g. Metal/CAMetalLayer not yet loaded).
CRPROBE_RENDER_GATE_EXPORT int crprobe_render_gate_install(void);

// 1 if the interception is armed (attempts installation first).
CRPROBE_RENDER_GATE_EXPORT int crprobe_render_gate_available(void);

// Render gate: suppress != 0 blocks the present path (frame thread parks in
// -nextDrawable) exactly like the Android eglSwapBuffers gate; 0 releases it.
// Returns 1 when the Android set_render_suppressed() state machine accepted
// the change (unchanged state, or a change applied while the gate is
// installed), 0 when it refused (gate not installed). Android returns the same
// bool to its control handler (cr_replay_probe.cpp:1539-1556).
CRPROBE_RENDER_GATE_EXPORT int crprobe_render_gate_set(int suppress);

// Current suppression state (0/1).
CRPROBE_RENDER_GATE_EXPORT int crprobe_render_gate_suppressed(void);

// Counters observed on the live present path. Any pointer may be NULL.
CRPROBE_RENDER_GATE_EXPORT void crprobe_render_gate_stats(std::uint64_t *next_drawable_calls,
                                                          std::uint64_t *next_drawable_blocks,
                                                          std::uint64_t *presents);

#ifdef __cplusplus
}
#endif
