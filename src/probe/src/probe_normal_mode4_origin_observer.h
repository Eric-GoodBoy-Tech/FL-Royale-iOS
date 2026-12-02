#pragma once

// ============================================================================
// iOS counterpart of FL-Royale/baseline/native_runner/probe/
// normal_mode4_origin_observer.inc (CU-000297, Android lines 15-41).
//
// Android lifecycle: exact-build, behaviour-preserving origin probe for the live
// battle-context mode-4 path. The c8dfd0 setter is only eight bytes and cannot
// take the sixteen-byte inline trampoline, so the hook sits on the immediate
// next call at kNormalMode4OriginOffset 0x00c8e2c4 (reached from c90c3c with
// LR=c90c40; cr_replay_probe.cpp:9266-9271). It logs bounded metadata and always
// forwards.
//
// iOS 1:1 origin: 0x411B54. Real bytes (pinned pristine client
// efc0701b...ccf9): 100411b54 a9be4ff4 stp x20,x19,[sp,#-0x20]!;
// 100411b58 a9017bfd stp x29,x30,[sp,#0x10]; ... bl 0x4118A0 (the shared
// +0x78/+0x80/+0x88 clear); 100411b68 52800028 mov w8,#1;
// 100411b6c b9001268 str w8,[x19,#0x10]. Same clear+state-1 body and same
// one-argument ABI as Android 0xC8E2C4. The real mode-4 site is the
// "setter -> immediate next call" pair 0x41424C bl 0x4118F0(x20,4,0) then
// 0x414254 bl 0x411B54(x20); the preceding predicate 0x414164 reads the
// singleton through 0x4102E4 (singleton+0x48). 0x411B54 is a shared helper
// with four BL callers (0x3851D4/0x388328/0x3883FC/0x414254); the observer
// records callerRva, so non-mode-4 replay clears stay visible and the
// mode-4 event is the 0x414254 caller.
//   pending before/after  singleton+0x34
//   context presence      singleton+0x48  (object slot the client reads at
//                        0x4102E4 and predicates on at 0x414164; presence
//                        semantics correspond to Android's contextBefore)
//   replay presence       singleton+0x78  (produced by 0x4117DC)
//   controller after      singleton+0x20
//   caller RVA            return address - image base
//
// +0x78 producer: 0x4117DC (2 args, caller 0x2C11A8 = dispatcher message-id
// 27706). It clears +0x78 via vtable+0x8, builds the replay JSON (0xE69B50
// with a 100-byte limit), stores it at +0x78, attaches it to
// singleton+0x20 / manager+0x2F8, sets +0x54=-1, +0x34=4 and +0x10=3.
// 0x4117DC is NOT this unit's install origin: +0x10 is the replay state
// enum (0/1/3/4), and state 3 is a different state, not a renumbering of 1.
// The 1-arg 0x411B54 (state 1) is the installer; 0x4118A0 is the shared
// clear helper.
// ============================================================================

#include <cstddef>
#include <cstdint>

namespace probe_normal_mode4_origin_observer {

struct Layout {
  std::size_t singleton_span = 0x80;
  std::size_t pending_field = 0x34;
  std::size_t context_field = 0x48;  // shared context/profile slot (same value as Android)
  std::size_t replay_field = 0x78;   // replay JSON; created/cleared by 0x1004117DC
  bool replay_attested = true;
  std::size_t controller_field = 0x20;
};

using NormalMode4Origin = void (*)(void *singleton);
using ReplayManagerGetter = void *(*)();

// Android :15-41, forwarding to the original exactly once.
void hook(void *singleton);

// Publishes the original, the singleton getter and the image base. Returns
// false (hook inert) when the original is null.
bool configure(NormalMode4Origin original, ReplayManagerGetter replay_manager_getter,
               std::uint64_t image_base, const Layout &layout, const char **reason);

NormalMode4Origin bound_original();

}  // namespace probe_normal_mode4_origin_observer
