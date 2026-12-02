#pragma once

// ============================================================================
// LIVE handle + authoritative enumeration (task-65).
//
// The handle is a pure-read three-step chain, proven at runtime in two
// independent client processes (task-61 / ERRATA §52.1):
//

//   ctrl = *(u64)(g + 0x20)

//   mgr  = *(u64)(ctrl + 0x90)          ; only interpretable once the gate passed
//   state= int32(g + 0x30)              ; releasing set = bits 3,4,8,9 (mask 0x318)
//
// Why the pre-gate is mandatory (ERRATA §52.2, task-62 §0): in state 1,

// `+0x90` reads 0x2 -- a plain field, NOT a manager. 519/519 samples in
// task-62 read 0x2 there. Reading +0x90 without the gate is a false positive,
// so this module refuses to interpret it and reports needs_gap instead.
//
// Then the AUTHORITATIVE entity enumeration (task-56 ruling):
//   world   = *(mgr + 0xa8)             ; often 0 in A1/A2 -> needs_gap world-null
//   players = *(world + 0xe0 + 8*owner)
//   om      = *(player0 + 0x10)
//   objects = *(om + 0x08); cap = int32(om + 0x10); count = int32(om + 0x14)
//
// Everything here is read-only: no memory writes, no engine calls, and every
// failure is a structured needs_gap carrying the reading that failed.
// ============================================================================

#include <cstddef>
#include <cstdint>

#include "probe_json.h"

namespace crprobe {

// TEST-ONLY base override anchor name (fixture only; never in the evidence
// table). Consulted only while the TEST-ONLY override table is armed.
inline constexpr const char *kTestLiveBaseAnchor = "kLiveHandleBaseAddress";

struct LiveHandle {
  // resolution state
  bool resolved = false;          // every gate passed and mgr != 0
  bool image_located = false;     // engine_image() found the main executable
  bool base_overridden = false;   // TEST-ONLY fixture base
  std::uint64_t base = 0;

  // readings (all of them are reported, even on failure: no silent step)
  bool g_read = false;
  std::uint64_t g = 0;
  bool vptr_g_read = false;
  std::uint64_t vptr_g = 0;
  std::uint64_t vptr_g_expected = 0;
  bool vptr_g_ok = false;
  bool ctrl_read = false;
  std::uint64_t ctrl = 0;
  bool vptr_ctrl_read = false;
  std::uint64_t vptr_ctrl = 0;
  std::uint64_t vptr_ctrl_expected = 0;
  bool vptr_gate_ok = false;      // ★ the hard pre-gate
  // Read for diagnostics ONLY and never interpreted unless vptr_gate_ok: it is
  // exactly the 0x2 false positive A2 measured 519/519 times.
  bool untrusted_plus0x90_read = false;
  std::uint64_t untrusted_plus0x90 = 0;
  bool state_read = false;
  std::int32_t state = -1;
  bool state_gate_ok = false;
  std::uint64_t mgr = 0;
  bool mgr_ok = false;

  // world (mgr+0xa8): read once the handle resolved; 0 means world-null.
  bool world_read = false;
  std::uint64_t world = 0;

  // failure
  char gap[40] = {};
  char reason[256] = {};
};

// Pure-reads the live handle out of the client image. Returns true only when
// every gate passed; false means `gap`/`reason` name the failing step and the
// readings collected so far. Never writes memory and never calls the engine.
bool live_handle_resolve(LiveHandle *out);

// The handle resolved by the most recent live_handle_resolve() call (success or
// failure), so the observe encoder can report the readings next to the data.
const LiveHandle *last_live_handle();

// {"base":..,"g":..,"vptrG":..,"vptrGExpected":..,"vptrGateOk":..,
//  "untrustedPlus0x90":..,"state":..,"stateGateOk":..,"mgr":..,"world":..,
//  "resolved":..,"gap":..,"reason":..}
void write_live_handle_json(JsonWriter &json, const LiveHandle &handle);

}  // namespace crprobe
