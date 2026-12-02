#pragma once

// ============================================================================
// Form-B self-built match (task-52).
//
// Sequence (evidence: porting/evidence/ipa-worldload2/recipe.json,
// porting/evidence/ipa-coldbuild/coldbuild.json):
//   ctxA = 0x89390()                      ctxB = 0x5b8204()
//   mgr  = calloc(1, 0x230)
//   ctor 0x710d18(mgr, 1, ctxA, ctxB, 0)  setup 0x710f90(mgr, 1)   (setup NOT skippable)
//   world = [mgr + 0xa8]                  (task-42)
//   location = world-load helper 0x7bb2a8(world)   -- taken from the engine's own
//              world-load chain; we never rebuild x25 (externally rebuilt x25 was
//              shown NOT equivalent: recipe `unverified` U1)
//   Ensure 0xcd0e8(location)              (without the preheat loadReplay crashes)
//   root = json_parse 0xe69b50(text, 0, 100)   (text = canonical MatchConfig JSON)
//   loadReplay 0x711808(mgr, root, 0, 0)
// Fences: for calls that enter the engine and may dereference (step 7), the
// pointers the callee is expected to consume are read and validated BEFORE the
// call. A failed fence means the call is NOT made (needs_gap + what is missing).
// A fence cannot cover dereferences deep inside the callee -- that is why the
// --upto/--skip switches exist.
//
// Every step is pre-checked: a missing address or an abnormal return value yields
// needs_gap + the step name. Nothing is guessed, nothing is rebuilt.
//
// The sequence never runs unless the probe is loaded by the client
// (engine_attached()) or the TEST-ONLY fixture is explicitly armed. In the
// self-host it answers engine-not-attached and performs no call at all.
// ============================================================================

#include <cstddef>
#include <cstdint>

namespace crprobe {

// Dry run: prints the planned calls, each step's anchor, whether the address is
// present and callable, and why not when it is not. No call is ever made.
bool selfmatch_dry_run_json(char *out, std::size_t capacity);

// Real run (gated, see the header comment). Never crashes: every step is
// pre-checked and every return value is validated.
// `args` may carry the partial-run switches:
//   --upto=N   run steps 1..N only (partial evidence, no call past N)
//   --skip=N   do not call step N at all; run 1..N-1 and stop (dependency)
bool selfmatch_run_json(const char *args, char *out, std::size_t capacity);

// The last successful self-built manager (0 when the sequence never completed).
std::uint64_t selfmatch_last_manager();

// Read-only location-source survey (task-59). Reports every candidate place the
// engine's internal world-load orchestrator could take a location from: the ctx
// chain (ctx+0x90 -> +0xa8), ctx fields (+0x1b0/+0x190/+0x2d8/+0xd0), the live
// manager getter, and (with --manager=on) a freshly built cold manager. It calls
// only getters/ctors already exercised by the sequence and reads memory through
// the fault-free primitive, so it can never crash and never guesses.
bool selfmatch_locations_json(const char *args, char *out, std::size_t capacity);

}  // namespace crprobe
