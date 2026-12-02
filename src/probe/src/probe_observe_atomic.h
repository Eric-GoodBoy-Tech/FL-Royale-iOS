#pragma once

// ============================================================================
// observe-atomic (task-66): ONE capture pass -> an ordinary envelope AND a rich
// v3 envelope of the SAME native state, plus the capture envelope that
// NativeClashEnv._validate_atomic_observation (A path) demands.
//
// Contract targets (FirstLight_CR/native_runner/cr_native_env.py):
//   * :2388-2440  atomic capture: schema/ok/atomic/maxObjects, one identity
//                 triple for capture+ordinary+rich, ordinary slots contiguous,
//                 ordinary counts == rich counts, rich non-truncated.
//   * :1945-2385  rich v3: EXACTLY 14 top-level fields, statusEnum literal,
//                 23 capabilities with exact statuses, 39 provenance names with
//                 exact statuses, 27-key live objects, per-object components
//                 with 4 container keys + 8 keys per slot and the substantive
//                 rules, hp/maxHp pairing, global uniqueness of
//                 nativeObjectId/entityKey, players[] x2, combatEvents.
//   * :742-770    combatEvents: the only field that must be HONEST. This capture
//                 emits shape A of ERRATA §56.1 -- instal/settle hooks are NOT
//                 installed, so hookSetInstalled=false, hookSetAttested=false,
//                 capability.status="unavailable", complete=true, events=[].
//                 Self-reporting installed/attested=true without a real hook is
//                 forgery and is never done here (ERRATA §56.4.3).
//
// Reuse, not a second pipeline: the ordinary side is the SAME `collect()` result
// the `observe` verb produces, and the rich object vector is the entity records
// from the SAME `enumerate_entities_om()` call (the authoritative
// mgr+0xa8 -> world+0xe0 -> player0+0x10 -> om path of ERRATA §57.5).
//
// Fail-closed by construction: before anything is written, the encoder checks
// its own payload against the contract (counts, per-slot identity five-tuple,
// uniqueness, component bounds, combat-envelope honesty, declaration tables). A
// capture that fails its own gate is REFUSED with a structured error -- never
// patched up, never padded.
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <optional>

#include "probe_json.h"

// The resident host types are defined at global scope by
// probe_resident_multimatch.h (C11/R-A); these forward declarations keep this
// header free of that implementation include.
struct ResidentTowerTroopRuntimeState;
struct ResidentCaptureSource;

namespace crprobe {

enum class ScheduledLane : std::int32_t;

// TEST-ONLY fault-injection knob (only honoured while the TEST-ONLY live fixture
// is armed AND CRPROBE_ATOMIC_BREAK is set). It exists to prove the self-check
// has discriminating power; it can never fire in a real client capture.
//   "drop-rich"  -> the rich envelope loses one object  => counts must not match
//   "mismatch"   -> rich slot 0 reports a different cardId => quintuple mismatch
//   "status"     -> combat capability says "derived" while installed=false
extern const char *const kAtomicBreakEnv;

struct AtomicInputs {
  std::uint64_t manager = 0;
  std::uint64_t world = 0;
  std::uint64_t tick_counter = 0;
  bool tick_counter_u32 = false;  // native GSM int32; standalone fixtures retain u64
  bool live = false;
  std::uint64_t steps = 0;
  bool tick_unverified = false;
  std::uint32_t generation = 0;
  std::uint32_t state_epoch = 0;
  std::uint32_t snapshot_handles = 0;  // original headless stored-snapshot count
  bool include_unattested_events = false; // explicit diagnostic variant only
  std::optional<ScheduledLane> required_identity_lane;  // original observe-atomic runner entries
};

struct AtomicReport {
  bool ok = false;
  const char *error = "";          // "needs_gap" | "atomic-selfcheck-failed" | ...
  char gap[40] = {};
  char missing[384] = {};
  char check[64] = {};             // failing self-check name
  std::uint32_t count = 0;
  std::uint32_t rejected_slots = 0;
  bool fixture = false;
  std::uint32_t checks_passed = 0;
  std::uint32_t checks_total = 0;
};

// Encodes one atomic capture. Returns true only when a complete capture was
// written AND it passed every self-check. On failure the response is a
// structured error object (never a partial capture).
bool encode_observe_atomic(const AtomicInputs &inputs, char *out, std::size_t capacity, AtomicReport *report);


// The original input domain (manager + generation) and output are preserved: a
// standalone `{"ok":true,"schema":"native-rich-telemetry.v3",...}` response
// over EVERY slot of the object vector (a null slot is emitted as
// {"slot":N,"null":true}); count is the vector count, returned the emitted slot
// count, truncated follows the 256-object/buffer bound. The iOS atomic encoder's
// nested diagnostic keeps its own extra contract.
// The shared tick builder supplies the epoch of its admitted capture owner.
bool encode_rich_observation(std::uint64_t manager, std::uint64_t generation, char *out,
                             std::size_t capacity, bool *complete_out = nullptr,
                             std::uint64_t capture_epoch = 0);

// The self-check table of the last encode attempt, as JSON:
// {"ok":bool,"passed":N,"total":M,"checks":[{"name":..,"pass":..,"detail":..},...]}
bool observe_atomic_criteria_json(char *out, std::size_t capacity);

// ---------------------------------------------------------------------------
// Resident host adapter accessors (C11 / block R-A).
//
// probe_observe_telemetry.inc owns the tower-troop runtime ring and the
// observation capture; both are anonymous to this translation unit.  These
// two entry points are the thin boundary the resident host binds, so a
// ResidentHostOps table never has to reach across a translation unit.  They
// forward to the exact same ring/capture helpers the atomic encoder uses and
// add no new named anchor, offset-table entry, hook or reader subsystem; the
// only new reads are the world+0x1e0/world+0x1b8/manager-queue reads in
// resident_capture_begin plus the one singleton ResidentCaptureContext.
// ---------------------------------------------------------------------------

// Android tower_troop_runtime_telemetry.inc:359-369 counterpart.  Copies the
// highest measured runtime per source object for the requested epoch/tick.
std::size_t resident_copy_tower_troop_runtimes(std::uint64_t generation, std::uint64_t state_epoch,
                                               std::int32_t tick, ResidentTowerTroopRuntimeState *out,
                                               std::size_t capacity);

// Android tower_troop_runtime_telemetry.inc:371-401 restore half used by
// resident_bind_slot(reset_telemetry) (resident_multimatch.inc:127).
void resident_restore_tower_troop_runtimes(std::uint64_t generation, std::uint64_t state_epoch,
                                           std::int32_t tick, const ResidentTowerTroopRuntimeState *states,
                                           std::size_t count);

// Builds the pull-based CRTF capture source for one bound resident manager.
// The records come from the same observe_collect_ordinary() pass the
// observe-atomic verb runs; a record the collectors could not validate makes
// the corresponding callback fail closed, never a fabricated field.
bool resident_capture_begin(void *manager, ResidentCaptureSource *source);

}  // namespace crprobe
