#pragma once

// ============================================================================
// TEST-ONLY live-handle fixture (task-65). Off by default: it is reached only
// when CRPROBE_OBSERVE_FIXTURE=1 AND CRPROBE_FIXTURE_BREAK names a live case.
//
// It builds a heap mock of the CLIENT's live object graph using the SAME
// offsets the real path reads from the generated evidence table, then redirects
// the live handle with the TEST-ONLY base override
// (`kLiveHandleBaseAddress`). While any override is armed evidenceAvailable()
// is forced false, so this fixture can never make anything report ready.
//
// The mock lives on the HEAP, never in __DATA/__bss: in this image family
// __bss is read-only and writes there disappear silently (see
// porting/evidence/ipa-par/tools/dummy_par.c, which found this the hard way).
//
// Cases (CRPROBE_FIXTURE_BREAK):
//   live-ok     : every gate passes, 6 valid towers, players[] populated
//   live-vptr   : ctrl is the state-1 class (vptr base+0x13f9250) and +0x90 = 0x2
//                 -> needs_gap ctrl-not-controller, the 0x2 is NEVER a manager
//   live-mgr0   : gate passes, ctrl+0x90 == 0        -> needs_gap manager-null
//   live-world0 : handle resolves, mgr+0xa8 == 0     -> needs_gap world-null
//   live-comp   : every components[2] backlink is wrong -> no entity validates
//   live-type   : the component type getter returns 1 instead of 2
// ============================================================================

#include <cstdint>

namespace crprobe {

// True when CRPROBE_FIXTURE_BREAK names a live case (prefix "live").
bool observe_live_fixture_active();

// Builds the mock object graph and arms the base override. Idempotent.
bool observe_live_fixture_ensure();

// The mock image base (0 before ensure).
std::uint64_t observe_live_fixture_base();

// The knob name (diagnostics only).
const char *observe_live_fixture_knob();

}  // namespace crprobe
