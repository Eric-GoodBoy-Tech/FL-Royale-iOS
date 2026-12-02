#pragma once

// ============================================================================
// iOS counterpart of FL-Royale/baseline/native_runner/probe/
// normal_26349_transition_observer.inc (CU-000296, Android lines 13-42).
//
// Android lifecycle: behaviour-preserving observer on the 26349 message path
// that can set pending mode 4 and immediately create a controller
// (kNormal26349TransitionOffset 0x00ad9070, cr_replay_probe.cpp:9272-9277). The
// function is also used by a delayed-dispatch path, so the caller RVA is
// recorded at entry. The observer samples the replay singleton BEFORE the
// original, calls it exactly once, then samples AFTER and logs mode, pending,
// controller subtype and battle manager with a 16-event bound.
//
// iOS mapping (all from pinned evidence):
//   singleton        = the located live singleton (kLiveSingletonGlobalOffset
//                      0x15C08C0), injected as a getter;
//   singleton+0x30   mode        kLiveStateFieldOffset    probe_offsets_generated.h:378
//   singleton+0x34   pending     RECIPE §2                probe_engine_bridge.cpp:6024
//   singleton+0x20   controller  kLiveControllerFieldOffset :376
//   controller+0x90  manager     kLiveManagerFieldOffset  :377
//   caller RVA       return address - image base.
// The Android controller+0x58 subtype is attested on iOS: the controller
// constructor 0x40A594 stores its kind argument at +0x58 (0x10040A6B0),
// the mode dispatcher 0x410630 passes w1=1 for mode 4 and w1=2 for mode
// 9/8, and the 26349 handler 0x2C6134 calls that dispatcher with mode 4/9.
// B13-C01 therefore publishes subtype_attested=true from the carrier
// install; no Android offset is applied to an unproven iOS object.
// ============================================================================

#include <cstddef>
#include <cstdint>

namespace probe_normal_26349_transition_observer {

struct SingletonLayout {
  std::size_t singleton_span = 0x50;
  std::size_t mode_field = 0x30;
  std::size_t pending_field = 0x34;
  std::size_t controller_field = 0x20;
};

struct ControllerLayout {
  std::size_t controller_span = 0x98;
  std::size_t subtype_field = 0x58;  // constructor kind 0x40A594 -> 0x10040A6B0; dispatcher 0x410630 w1=1/2
  bool subtype_attested = false;
  std::size_t manager_field = 0x90;
};

using Normal26349Transition = void (*)(void *owner, void *message);
using ReplayManagerGetter = void *(*)();

// Android :13-42, forwarding to the original exactly once.
void hook(void *owner, void *message);

// Publishes the original, the singleton getter and the image base used for the
// caller RVA. Returns false (hook inert) when the original is null.
bool configure(Normal26349Transition original, ReplayManagerGetter replay_manager_getter,
               std::uint64_t image_base, const SingletonLayout &singleton_layout,
               const ControllerLayout &controller_layout, const char **reason);

Normal26349Transition bound_original();

}  // namespace probe_normal_26349_transition_observer
