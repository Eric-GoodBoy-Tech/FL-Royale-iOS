#include "probe_selfmatch.h"

#include <dispatch/dispatch.h>
#include <pthread.h>


#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "probe_engine_bridge.h"
#include "probe_json.h"
#include "probe_log.h"
#include "probe_match_root_generated.h"
#include "probe_observe.h"
#include "probe_observe_entities.h"
#include "probe_stage.h"

namespace crprobe {
namespace {

// Step table: the planned self-built-match sequence (task-52 / ERRATA 41 S0-S9).
// `kind` here is the callable expectation: "function" steps are called,
// "constant" steps are values.
struct SelfMatchStep {
  const char *step;
  const char *name;
  const char *anchor;
  bool callable;
  const char *note;
};

constexpr SelfMatchStep kSteps[] = {
    {"1", "ctxA = ctxA_factory()", "kGameStateContextAFactory", true, "recipe step1"},
    {"2", "ctxB = ctxB_factory()", "kGameStateContextBFactory", true, "recipe step1"},
    {"3", "mgr = calloc(1, kGameStateManagerSize)", "kGameStateManagerSize", false, "coldbuild 3/3"},
    {"4", "ctor(mgr,1,ctxA,ctxB,0)", "kGameStateManagerCtor", true, "recipe step1 (5 args)"},
    {"5", "setup(mgr,1)", "kGameStateManagerSetup", true, "recipe step1, NOT skippable"},
    {"6", "world = [mgr+0xa8]", "kManagerWorldFieldOffset", false, "task-42 manager->world"},
    {"7", "key = LibgString(key_text)", "kLibgStringCtor", true,
     "ERRATA 39: key text at image+kLocationKeyStringOffset (default TrainingCamp, configurable)"},
    {"8", "loc = 0x50aed4(ctxA,&key,0)", "kLocationGetOrCreate", true,
     "ERRATA 39 R1: loc==0 => needs_gap, NEVER Ensure(0)"},
    {"9", "Ensure(loc)", "kLocationTileMapEnsure", true, "ERRATA 39: Ensure BEFORE any world-load"},
    {"10", "S2b Lookup(loc0)!=0", "kLocationLookup", true, "ERRATA 41 S2: preheat proof"},
    {"11", "S3a root1 = json_parse(&LibgString(text),0,100)", "kJsonParse", true,
     "ERRATA 41 S3; argument shape copied verbatim from loc55.py raw_root()"},
    {"12", "S3b loadReplay(mgr1,root1,0,0)", "kLoadReplay", true,
     "ERRATA 41 S3: expected INCOMPLETE but NO crash; the engine writes its own location to world+0xb8"},
    {"13", "S4 loc_eng = *(world+0xb8)", "kWorldLocationSlotOffset", false, "ERRATA 41 S4"},
    {"14", "S5 i32(loc_eng+0x40) == location id", "kLocationIdFieldOffset", false,
     "ERRATA 41 S5: the engine location self-identifies; default 15000199, configurable"},
    {"15", "S6 Ensure(loc_eng) + Lookup(loc_eng)!=0", "kLocationTileMapEnsure", true, "ERRATA 41 S6"},
    {"16", "S7 mgr2 + root2 + loadReplay", "kLoadReplay", true, "ERRATA 41 S7: second load = FULL"},
    {"17", "S8 acceptance: 6 slots, 4 princess / 2 king", "kWorldLocationSlotOffset", false,
     "ERRATA 41 S8 / 40.1: completion AND tower instances checked separately"},
    {"18", "S9 repeat the second phase (independent verification)", "kLoadReplay", true, "ERRATA 41 S9"},
};
constexpr std::uint32_t kStepCount = sizeof(kSteps) / sizeof(kSteps[0]);

// Field-change windows for the completeness counters. Same spans loc55.py used
// (snap(mgr, 0x230) / snap(world, 0x300)); ERRATA 41 S8 refs are 6 / 11.
constexpr std::size_t kManagerSpan = 0x230;
constexpr std::size_t kWorldSpan = 0x300;
constexpr std::uint32_t kManagerChangedRef = 6;
constexpr std::uint32_t kWorldChangedRef = 11;
constexpr std::size_t kMaxSnapshotWords = kWorldSpan / 8;
constexpr std::size_t kMaxReportedOffsets = 24;

std::uint64_t g_last_manager = 0;

bool fixture_armed() { return observe_fixture_enabled() && test_overrides_armed(); }

bool address_ready(const SelfMatchStep &step, char *reason, std::size_t reason_size, const char **kind_out) {
  std::uint64_t value = 0;
  const char *gap = "";
  if (!offset_lookup(step.anchor, &value, &gap)) {
    std::snprintf(reason, reason_size, "offset-missing");
    return false;
  }
  const char *kind = offset_kind(step.anchor);
  if (kind_out != nullptr) *kind_out = kind;
  if (step.callable && (kind == nullptr || std::strcmp(kind, "function") != 0)) {
    std::snprintf(reason, reason_size, "kind-not-callable");
    return false;
  }
  return true;
}

bool fail(JsonWriter &json, const char *error, const char *step, const char *reason, std::uint32_t done) {
  json.field("ok", false);
  json.field("error", error);
  if (step != nullptr) json.field("step", step);
  if (reason != nullptr) json.field("reason", reason);
  json.field("stepsDone", static_cast<long long>(done));
  json.field("note", "self-built match: every step is pre-checked; nothing is guessed");
  json.end_object();
  return json.good();
}

}  // namespace

namespace {

// ---------------------------------------------------------------------------
// Fence (task-59): a legitimate location object is a HEAP object, so "inside the
// engine image window" was the wrong criterion (task-57 root cause). The rule is
// now a property of the ADDRESS itself:
//
//   fence=object (default): aligned(8) AND non-null AND mapped AND readable AND
//                           WRITABLE AND not executable AND first word readable
//                           and non-zero AND != world.
//                           "writable" is what rejects every read-only region,
//                           including the engine image's __TEXT/__DATA_CONST.
//   fence=basic:            the same minus the readability/writability region
//                           requirement (aligned, mapped, readable, not
//                           executable, vptr readable, != world).
//
// Rejected by BOTH: 0, unaligned, unmapped, non-readable, executable (a code
// pointer is never an object), first-word-unreadable/zero, loc == world.
// ---------------------------------------------------------------------------

struct AddressFacts {
  bool mapped = false;
  bool readable = false;
  bool writable = false;
  bool executable = false;
};

struct FenceResult {
  bool ok = false;
  char failed[64] = {};
  char reason[160] = {};
  char criteria[16] = "object";
  std::uint64_t location = 0;
  std::uint64_t location_vptr = 0;
  AddressFacts facts;
};

FenceResult fence_location(std::uint64_t world, std::uint64_t location, bool strict) {
  FenceResult result;
  std::snprintf(result.criteria, sizeof(result.criteria), "%s", strict ? "object" : "basic");
  result.location = location;
  if (world == 0) {
    std::snprintf(result.failed, sizeof(result.failed), "world");
    std::snprintf(result.reason, sizeof(result.reason), "manager-world-unreadable");
    return result;
  }
  if (location == 0) {
    std::snprintf(result.failed, sizeof(result.failed), "location");
    std::snprintf(result.reason, sizeof(result.reason), "location-null (never Ensure(0))");
    return result;
  }
  if ((location & 7u) != 0) {
    std::snprintf(result.failed, sizeof(result.failed), "location");
    std::snprintf(result.reason, sizeof(result.reason), "location-unaligned");
    return result;
  }
  address_region_facts(location, &result.facts.mapped, &result.facts.readable, &result.facts.writable,
                       &result.facts.executable);
  if (!result.facts.mapped) {
    std::snprintf(result.failed, sizeof(result.failed), "location");
    std::snprintf(result.reason, sizeof(result.reason), "location-unmapped");
    return result;
  }
  if (!result.facts.readable) {
    std::snprintf(result.failed, sizeof(result.failed), "location");
    std::snprintf(result.reason, sizeof(result.reason), "location-in-non-readable-region");
    return result;
  }
  if (result.facts.executable) {
    std::snprintf(result.failed, sizeof(result.failed), "location");
    std::snprintf(result.reason, sizeof(result.reason), "location-in-executable-region (code pointer, not an object)");
    return result;
  }
  if (strict && !result.facts.writable) {
    std::snprintf(result.failed, sizeof(result.failed), "location");
    std::snprintf(result.reason, sizeof(result.reason),
                  "location-in-read-only-region (objects live in writable memory)");
    return result;
  }
  if (!read_u64(location, &result.location_vptr) || result.location_vptr == 0) {
    std::snprintf(result.failed, sizeof(result.failed), "location");
    std::snprintf(result.reason, sizeof(result.reason), "location-vptr-unreadable");
    return result;
  }
  if (location == world) {
    std::snprintf(result.failed, sizeof(result.failed), "location");
    std::snprintf(result.reason, sizeof(result.reason), "location-equals-world (relation not self-consistent)");
    return result;
  }
  result.ok = true;
  std::snprintf(result.reason, sizeof(result.reason), "ok");
  return result;
}

void write_fence_facts_json(JsonWriter &json, const FenceResult &fence) {
  json.field("criteria", fence.criteria);
  json.field("location", static_cast<unsigned long long>(fence.location));
  if (fence.location_vptr != 0) json.field("classSlot", static_cast<unsigned long long>(fence.location_vptr));
  json.begin_object("region");
  json.field("mapped", fence.facts.mapped);
  json.field("readable", fence.facts.readable);
  json.field("writable", fence.facts.writable);
  json.field("executable", fence.facts.executable);
  json.end_object();
}

void write_fence_json(JsonWriter &json, const FenceResult &fence) {
  json.begin_object("fence");
  json.field("step", "9");
  json.field("anchor", "kWorldLocationSlotOffset");
  json.field("ok", fence.ok);
  json.field(
      "checked",
      "loc != 0, loc 8-aligned, loc mapped+readable+writable (fence=object), loc not executable, *(loc) readable "
      "and non-zero, loc != world (ERRATA 41: no world+0xb8 equality; task-57: the engine location is a HEAP "
      "object, so 'inside the image window' was wrong and is no longer a criterion)");
  json.field("recipe", "ERRATA 39: loc=0x50aed4(ctxA,&key,0) -> Ensure(loc) -> mgr1 loadReplay writes world+0xb8");
  write_fence_facts_json(json, fence);
  if (!fence.ok) {
    json.field("failed", fence.failed);
    json.field("reason", fence.reason);
  }
  json.end_object();
}

// Resolves the manager used for fence evaluation: the self-built one when the
// sequence already ran, else the TEST-ONLY fixture's. 0 when there is no state.
std::uint64_t fence_state_manager() {
  const std::uint64_t manager = selfmatch_last_manager();
  if (manager != 0) return manager;
  if (!observe_fixture_enabled()) return 0;
  ObserveInputs inputs;
  if (!observe_fixture_inputs(&inputs)) return 0;
  return inputs.manager;
}

// ---------------------------------------------------------------------------
// Run options / partial-run switches.
//   --upto=N            complete steps 1..N, then return partial evidence
//   --skip=N            stop BEFORE step N (stepsDone = N-1, skippedStep = "N")
//   --location-id=N     expected i32(loc_eng+0x40)
//   --world-load=on|off direct 0x460db8 world-load inside step 10 (default OFF:
//                       the verified recipe does not call it before loadReplay)
//   --json-arg=libgstring|raw  the json_parse argument shape (default the
//                       LibgString struct copied from loc55.py raw_root())
//   --fence=object|basic       the location fence criteria (default object)
//   --thread=caller|main       run the sequence on this thread or the main queue
//   --main-timeout=ms          bound on the main-thread hand-off (default 20000)
// ---------------------------------------------------------------------------

struct RunOptions {
  bool upto_set = false;
  std::uint32_t upto = 0;
  bool skip_set = false;
  std::uint32_t skip = 0;
  std::int32_t location_id = 15000199;
  bool world_load = false;
  bool json_libgstring = true;
  bool fence_object = true;
  bool thread_main = false;
  std::uint32_t main_timeout_ms = 20000;
  // Also prime the world reachable through the ctx chain (ctx+0x90 -> +0xa8),
  // which is the object the ENGINE's own startup sequence uses for its world-load
  // (ERRATA 39.1: world = *(*(x19+0x90)+0xa8)).
  bool prime_ctx = false;
  // Refuse the attempt-1 loadReplay when world+0xb8 is 0. Evidence (task-59 D3):
  // loadReplay -> image+0x7bb658 (the documented x25==0 bypass) -> EXC_BAD_ACCESS
  // at [0+0xa8]. Default ON: a null-location world-load is a known crash, and the
  // probe must fail closed instead.
  bool require_b8 = true;
};

const char *next_token(const char *cursor, const char **token, std::size_t *length) {
  while (*cursor == ' ' || *cursor == '\t') ++cursor;
  if (*cursor == '\0') return nullptr;
  const char *begin = cursor;
  while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t') ++cursor;
  *token = begin;
  *length = static_cast<std::size_t>(cursor - begin);
  return cursor;
}

const char *value_of(const char *token, std::size_t length, const char *key) {
  const std::size_t key_length = std::strlen(key);
  if (length <= key_length) return nullptr;
  if (std::strncmp(token, key, key_length) != 0) return nullptr;
  return token + key_length;
}

RunOptions parse_run_options(const char *args) {
  RunOptions options;
  if (args == nullptr) return options;
  const char *cursor = args;
  const char *token = nullptr;
  std::size_t length = 0;
  while ((cursor = next_token(cursor, &token, &length)) != nullptr) {
    const char *value = value_of(token, length, "--upto=");
    if (value != nullptr) {
      options.upto_set = true;
      options.upto = static_cast<std::uint32_t>(std::strtoul(value, nullptr, 10));
      continue;
    }
    value = value_of(token, length, "--skip=");
    if (value != nullptr) {
      options.skip_set = true;
      options.skip = static_cast<std::uint32_t>(std::strtoul(value, nullptr, 10));
      continue;
    }
    value = value_of(token, length, "--location-id=");
    if (value != nullptr) {
      options.location_id = static_cast<std::int32_t>(std::strtol(value, nullptr, 10));
      continue;
    }
    value = value_of(token, length, "--world-load=");
    if (value != nullptr) {
      options.world_load = std::strncmp(value, "on", 2) == 0 || std::strncmp(value, "1", 1) == 0;
      continue;
    }
    value = value_of(token, length, "--json-arg=");
    if (value != nullptr) {
      options.json_libgstring = std::strncmp(value, "raw", 3) != 0;
      continue;
    }
    value = value_of(token, length, "--fence=");
    if (value != nullptr) {
      options.fence_object = std::strncmp(value, "basic", 5) != 0;
      continue;
    }
    value = value_of(token, length, "--thread=");
    if (value != nullptr) {
      options.thread_main = std::strncmp(value, "main", 4) == 0;
      continue;
    }
    value = value_of(token, length, "--main-timeout=");
    if (value != nullptr) {
      const unsigned long parsed = std::strtoul(value, nullptr, 10);
      options.main_timeout_ms = parsed > 120000ul ? 120000u : static_cast<std::uint32_t>(parsed);
      continue;
    }
    value = value_of(token, length, "--prime-ctx=");
    if (value != nullptr) {
      options.prime_ctx = std::strncmp(value, "on", 2) == 0 || std::strncmp(value, "1", 1) == 0;
      continue;
    }
    value = value_of(token, length, "--require-b8=");
    if (value != nullptr) {
      options.require_b8 = std::strncmp(value, "off", 3) != 0 && std::strncmp(value, "0", 1) != 0;
      continue;
    }
  }
  return options;
}

// TOWER_LAYOUT class grouping (4 princess / 2 king) for the S8 acceptance.
std::int32_t count_king_slots(const EntityRecord *records, std::uint32_t count) {
  std::int32_t kings = 0;
  for (std::uint32_t index = 0; index < count; ++index) {
    if (!records[index].validated) continue;
    if (records[index].slot == 0 || records[index].slot == 3) ++kings;
  }
  return kings;
}

// ---------------------------------------------------------------------------
// Completeness counters (ERRATA 41 S8 first half, task-58 §1 gap).
// Exactly the metric the verified lldb recipe used (loc55.py snap()/dm/dw):
// read every 8-byte word of the span, keep the non-zero ones, and count the
// offsets whose value changed across one loadReplay. This is a *field-change*
// proxy; it is reported SEPARATELY from the tower instance count (ERRATA 40.1).
// ---------------------------------------------------------------------------

struct FieldSnapshot {
  std::uint32_t count = 0;
  std::uint32_t offsets[kMaxSnapshotWords] = {};
  std::uint64_t values[kMaxSnapshotWords] = {};
};

void snapshot_fields(std::uint64_t address, std::size_t span, FieldSnapshot *out) {
  out->count = 0;
  if (address == 0) return;
  const std::uint32_t words = static_cast<std::uint32_t>(span / 8);
  for (std::uint32_t index = 0; index < words && index < kMaxSnapshotWords; ++index) {
    std::uint64_t value = 0;
    if (!read_u64(address + index * 8ull, &value)) continue;
    if (value == 0) continue;
    out->offsets[out->count] = index * 8;
    out->values[out->count] = value;
    ++out->count;
  }
}

struct FieldDelta {
  std::uint32_t changed = 0;
  std::uint32_t readable_before = 0;
  std::uint32_t readable_after = 0;
  std::uint32_t reported = 0;
  std::uint64_t offsets[kMaxReportedOffsets] = {};
};

std::uint64_t snapshot_value_at(const FieldSnapshot &snapshot, std::uint32_t offset, bool *found) {
  for (std::uint32_t index = 0; index < snapshot.count; ++index) {
    if (snapshot.offsets[index] == offset) {
      *found = true;
      return snapshot.values[index];
    }
  }
  *found = false;
  return 0;
}

FieldDelta diff_snapshots(const FieldSnapshot &before, const FieldSnapshot &after) {
  FieldDelta delta;
  delta.readable_before = before.count;
  delta.readable_after = after.count;
  for (std::uint32_t index = 0; index < before.count; ++index) {
    bool found = false;
    const std::uint64_t now = snapshot_value_at(after, before.offsets[index], &found);
    if (!found || now != before.values[index]) {
      ++delta.changed;
      if (delta.reported < kMaxReportedOffsets) delta.offsets[delta.reported++] = before.offsets[index];
    }
  }
  for (std::uint32_t index = 0; index < after.count; ++index) {
    bool found = false;
    (void)snapshot_value_at(before, after.offsets[index], &found);
    if (!found) {
      ++delta.changed;
      if (delta.reported < kMaxReportedOffsets) delta.offsets[delta.reported++] = after.offsets[index];
    }
  }
  return delta;
}

void write_delta_json(JsonWriter &json, const char *name, const FieldDelta &delta, std::uint32_t reference) {
  json.begin_object(name);
  json.field("changed", static_cast<long long>(delta.changed));
  json.field("reference", static_cast<long long>(reference));
  json.field("full", delta.changed >= reference);
  json.field("nonZeroWordsBefore", static_cast<long long>(delta.readable_before));
  json.field("nonZeroWordsAfter", static_cast<long long>(delta.readable_after));
  json.begin_array("changedOffsets");
  for (std::uint32_t index = 0; index < delta.reported; ++index) {
    json.element(static_cast<unsigned long long>(delta.offsets[index]));
  }
  json.end_array();
  json.end_object();
}

}  // namespace

// ---------------------------------------------------------------------------
// Dry run: no engine call is ever made.
// ---------------------------------------------------------------------------
bool selfmatch_dry_run_json(char *out, std::size_t capacity) {
  if (out == nullptr || capacity < 128) return false;
  (void)observe_fixture_ensure();  // TEST-ONLY: arm the fixture stubs when requested
  std::size_t used = 0;
  JsonWriter json(out, capacity, used);
  json.begin_object();
  json.field("ok", true);
  json.field("dryRun", true);
  json.field("testOnly", fixture_armed());
  json.field("engineAttached", engine_attached());
  json.field("gate", "runs only when loaded by the client; the TEST-ONLY fixture may stand in");
  json.field("fenceCriteria", "object (aligned + mapped + readable + writable + not executable + vptr readable + != world)");
  json.field("fenceAlternative", "basic (same without the writable/read-only test)");
  json.field("jsonParseArgument", "LibgString struct {i32 -1, i32 byteLength, u64 data} (loc55.py raw_root() shape)");
  json.field("directWorldLoad", "off by default: the verified recipe (ERRATA 41) does not call 0x460db8 before loadReplay");
  json.field("threadDefault", "caller (the socket handler thread); --thread=main hands the run to the main queue");

  std::uint32_t ready = 0;
  json.begin_array("steps");
  for (std::uint32_t index = 0; index < kStepCount; ++index) {
    const SelfMatchStep &step = kSteps[index];
    char reason[64] = {};
    const char *kind = "";
    const bool ok = address_ready(step, reason, sizeof(reason), &kind);
    if (ok) ++ready;
    std::uint64_t value = 0;
    const char *gap = "";
    (void)offset_lookup(step.anchor, &value, &gap);
    json.element_object();
    json.field("step", step.step);
    json.field("call", step.name);
    json.field("anchor", step.anchor);
    json.field("kind", kind != nullptr ? kind : "");
    json.field("addressPresent", ok);
    if (ok) {
      json.field("value", static_cast<long long>(value));
    } else {
      json.field("reason", reason);
    }
    json.field("note", step.note);
    json.end_object();
  }
  json.end_array();
  json.field("stepsReady", static_cast<long long>(ready));
  json.field("stepsTotal", static_cast<long long>(kStepCount));
  const bool addresses_ready = ready == kStepCount;
  json.field("addressesReady", addresses_ready);

  // executability is a SEPARATE verdict: a complete address table says nothing
  // about what happens inside a call.
  const std::uint64_t manager = fence_state_manager();
  bool executable = false;
  const char *executable_reason = "engine-not-attached (no state to fence)";
  FenceResult fence;
  FenceResult fence_basic;
  std::uint64_t observed_location = 0;
  bool have_slot = false;
  std::uint64_t source_off = 0;
  if (manager != 0) {
    std::uint64_t world_off = 0;
    const char *gap = "";
    std::uint64_t world = 0;
    if (!offset_lookup("kManagerWorldFieldOffset", &world_off, &gap) || !read_u64(manager + world_off, &world) ||
        world == 0) {
      executable_reason = "manager-world-unreadable";
    } else {
      const char *slot_gap = "";
      have_slot = offset_lookup("kWorldLocationSlotOffset", &source_off, &slot_gap);
      if (!have_slot) {
        executable_reason = "location-slot-anchor-missing";
      } else {
        std::uint64_t probe_loc = 0;
        (void)read_u64(world + source_off, &probe_loc);
        observed_location = probe_loc;
        fence = fence_location(world, probe_loc != 0 ? probe_loc : 1, true);
        fence_basic = fence_location(world, probe_loc != 0 ? probe_loc : 1, false);
        executable = fence.ok;
        executable_reason = fence.ok ? "fences-satisfied" : fence.reason;
      }
    }
  }
  json.field("executable", executable);
  json.field("executableReason", executable_reason);
  json.field("observedLocation", static_cast<unsigned long long>(observed_location));
  write_fence_json(json, fence);
  json.begin_object("fenceBasicVerdict");
  json.field("ok", fence_basic.ok);
  json.field("reason", fence_basic.reason);
  write_fence_facts_json(json, fence_basic);
  json.end_object();
  json.field("canRun", addresses_ready && executable);
  json.field("canRunNote", "addresses ready != safe to execute: a complete table says nothing about dereferences "
                           "inside the callee (task-53 crashed in step 7 this way)");
  json.field("stageFile", stage_path());
  json.field("stageEnabled", stage_enabled());
  json.field("stageSignalFile", stage_signal_path());
  StageSignalState signals[8];
  const std::size_t signal_count = stage_signal_states(signals, 8);
  json.begin_array("signalGuards");
  for (std::size_t index = 0; index < signal_count; ++index) {
    json.element_object();
    json.field("signal", signals[index].name);
    json.field("handlerIsOurs", signals[index].handler_is_ours);
    json.end_object();
  }
  json.end_array();
  json.begin_object("root");
  json.field("source", "match_factory.MatchConfig().to_json()");
  json.field("sha256", kMatchRootJsonSha256);
  json.field("bytes", static_cast<long long>(kMatchRootJsonLength));
  json.field("topKeys", kMatchRootTopKeys);
  json.end_object();
  json.begin_array("runtimeOnlyAnchors");
  json.element_object();
  json.field("anchor", "kGameStateManagerLiveValue");
  json.field("status", "运行期(自建)");
  json.field("note", "supplied by THIS sequence, not a static offset");
  json.end_object();
  json.element_object();
  json.field("anchor", "kObservationVectorOnManager");
  json.field("status", "已废弃");
  json.field("note", "superseded by the world-chain container (Y+0xf0)");
  json.end_object();
  json.end_array();
  json.end_object();
  if (!json.good()) {
    std::snprintf(out, capacity, "{\"ok\":false,\"error\":\"response-buffer-overflow\"}");
    return false;
  }
  return true;
}

namespace {

bool call_with_marker(const char *step, const char *anchor, std::uint64_t a0, std::uint64_t a1, std::uint64_t a2,
                      std::uint64_t a3, std::uint64_t a4, std::uint64_t *result, const char **reason) {
  stage_enter(step, anchor, a0);
  const bool ok = call_engine_named5(anchor, a0, a1, a2, a3, a4, result, reason);
  stage_leave(step, anchor, ok, result != nullptr ? *result : 0);
  return ok;
}

// The body of the sequence. Identical whether it runs on the socket thread or on
// the main thread (--thread=main), so the two are directly comparable.
bool selfmatch_run_body(const char *args, char *out, std::size_t capacity) {
  if (out == nullptr || capacity < 128) return false;
  (void)observe_fixture_ensure();
  const RunOptions options = parse_run_options(args);
  const RunOptions *partial = &options;
  std::size_t used = 0;
  JsonWriter json(out, capacity, used);
  json.begin_object();
  json.field("testOnly", fixture_armed());
  json.field("thread", options.thread_main ? "main" : "caller");
  json.field("fenceCriteria", options.fence_object ? "object" : "basic");
  json.field("jsonParseArgument", options.json_libgstring ? "libgstring-struct" : "raw-char-pointer");
  json.field("directWorldLoad", options.world_load);
  json.field("stageFile", stage_path());
  if (options.upto_set) json.field("upto", static_cast<long long>(options.upto));
  if (options.skip_set) json.field("skip", static_cast<long long>(options.skip));
  if (!engine_attached() && !fixture_armed()) {
    return fail(json, "engine-not-attached", nullptr,
                "the self-built match runs only when the probe is loaded by the client (or the TEST-ONLY "
                "fixture is armed); no call was made",
                0);
  }
  for (std::uint32_t index = 0; index < kStepCount; ++index) {
    char reason[64] = {};
    if (!address_ready(kSteps[index], reason, sizeof(reason), nullptr)) {
      return fail(json, "needs_gap", kSteps[index].step, reason, index);
    }
  }

  const auto stop_after = [&](std::uint32_t step) {
    return partial->upto_set && partial->upto >= 1 && partial->upto == step;
  };
  const auto stop_before = [&](std::uint32_t step) { return partial->skip_set && partial->skip == step; };
  const auto partial_upto = [&](std::uint32_t step) {
    json.field("ok", true);
    json.field("partial", true);
    json.field("stepsDone", static_cast<long long>(step));
    json.field("stoppedAt", kSteps[step - 1].step);
    json.field("note", "partial run: steps after this one were not attempted (explicit --upto)");
    json.end_object();
    return json.good();
  };
  const auto partial_skip = [&](std::uint32_t step) {
    json.field("ok", true);
    json.field("partial", true);
    json.field("stepsDone", static_cast<long long>(step - 1));
    json.field("skippedStep", kSteps[step - 1].step);
    json.field("stoppedAt", kSteps[step - 1].step);
    json.field("note", "partial run: step N was NOT called (explicit --skip); steps after it were not attempted");
    json.end_object();
    return json.good();
  };

  std::uint64_t call_result = 0;
  const char *call_reason = "";
  std::uint32_t done = 0;
  const char *gap = "";
  (void)gap;

  // ---- the engine-location pointer seen by the S4/S5 checks -----------------
  std::uint64_t location = 0;
  std::uint64_t world = 0;
  std::uint64_t manager = 0;
  std::uint64_t engine_location_id_value = 0;
  FieldDelta attempt1_manager;
  FieldDelta attempt1_world;
  FieldDelta attempt2_manager;
  FieldDelta attempt2_world;

  // ---- step 1 --------------------------------------------------------------
  if (stop_before(1)) return partial_skip(1);
  std::uint64_t ctx_a = 0;
  {
    const bool called = call_with_marker("1", "kGameStateContextAFactory", 0, 0, 0, 0, 0, &ctx_a, &call_reason);
    if (!called || ctx_a == 0) {
      return fail(json, "step-failed", "1",
                  !called ? (call_reason[0] != '\0' ? call_reason : "call-refused") : "ctxA-null", done);
    }
  }
  ++done;
  if (stop_after(1)) return partial_upto(1);

  // ---- step 2 --------------------------------------------------------------
  if (stop_before(2)) return partial_skip(2);
  std::uint64_t ctx_b = 0;
  {
    const bool called = call_with_marker("2", "kGameStateContextBFactory", 0, 0, 0, 0, 0, &ctx_b, &call_reason);
    if (!called || ctx_b == 0) {
      return fail(json, "step-failed", "2",
                  !called ? (call_reason[0] != '\0' ? call_reason : "call-refused") : "ctxB-null", done);
    }
  }
  ++done;
  if (stop_after(2)) return partial_upto(2);

  // ---- step 3 --------------------------------------------------------------
  if (stop_before(3)) return partial_skip(3);
  std::uint64_t manager_size = 0;
  if (!offset_lookup("kGameStateManagerSize", &manager_size, &gap) || manager_size == 0) {
    return fail(json, "needs_gap", "3", "kGameStateManagerSize", done);
  }
  stage_note("3", "calloc", "calloc(1, kGameStateManagerSize)");
  void *manager_raw = std::calloc(1, static_cast<std::size_t>(manager_size));
  if (manager_raw == nullptr) return fail(json, "step-failed", "3", "calloc-null", done);
  manager = reinterpret_cast<std::uint64_t>(manager_raw);
  ++done;
  if (stop_after(3)) return partial_upto(3);

  // ---- step 4 --------------------------------------------------------------
  if (stop_before(4)) return partial_skip(4);
  if (!call_with_marker("4", "kGameStateManagerCtor", manager, 1, ctx_a, ctx_b, 0, &call_result, &call_reason)) {
    return fail(json, "step-failed", "4", call_reason[0] != '\0' ? call_reason : "ctor-failed", done);
  }
  ++done;
  if (stop_after(4)) return partial_upto(4);

  // ---- step 5 --------------------------------------------------------------
  if (stop_before(5)) return partial_skip(5);
  if (!call_with_marker("5", "kGameStateManagerSetup", manager, 1, 0, 0, 0, &call_result, &call_reason)) {
    return fail(json, "step-failed", "5", call_reason[0] != '\0' ? call_reason : "setup-failed", done);
  }
  ++done;
  if (stop_after(5)) return partial_upto(5);

  // ---- step 6 --------------------------------------------------------------
  if (stop_before(6)) return partial_skip(6);
  if (!read_u64(manager + 0xa8, &world) || world == 0) {
    return fail(json, "step-failed", "6", "manager-world-null-after-ctor-setup", done);
  }
  ++done;
  if (stop_after(6)) return partial_upto(6);

  // ---- step 7: key = LibgString(key_text) (ERRATA 39) ----------------------
  if (stop_before(7)) return partial_skip(7);
  std::uint64_t key_buf[2] = {0, 0};
  std::uint64_t key_string = 0;
  {
    std::uint64_t string_off = 0;
    const char *gap2 = "";
    if (!offset_lookup("kLocationKeyStringOffset", &string_off, &gap2)) {
      return fail(json, "needs_gap", "7", "kLocationKeyStringOffset", done);
    }
    EngineImage image;
    std::memset(&image, 0, sizeof(image));
    engine_image(&image);
    const bool test_only = std::strcmp(offset_status("kLibgStringCtor"), "TEST-ONLY-fixture") == 0;
    key_string = test_only ? string_off : image.base + string_off;
  }
  if (!call_with_marker("7", "kLibgStringCtor", reinterpret_cast<std::uint64_t>(key_buf), key_string, 0, 0, 0,
                        &call_result, &call_reason)) {
    return fail(json, "step-failed", "7", call_reason[0] != '\0' ? call_reason : "libgstring-failed", done);
  }
  ++done;
  if (stop_after(7)) return partial_upto(7);

  // ---- step 8: loc = 0x50aed4(ctxA,&key,0); loc==0 => needs_gap, never Ensure(0)
  if (stop_before(8)) return partial_skip(8);
  if (!call_with_marker("8", "kLocationGetOrCreate", ctx_a, reinterpret_cast<std::uint64_t>(key_buf), 0, 0, 0,
                        &location, &call_reason)) {
    return fail(json, "step-failed", "8", call_reason[0] != '\0' ? call_reason : "get-or-create-failed", done);
  }
  ++done;
  if (stop_after(8)) return partial_upto(8);

  // ---- fence: validate the location object BEFORE entering the engine ------
  std::uint64_t slot_off = 0;
  const char *slot_gap = "";
  if (!offset_lookup("kWorldLocationSlotOffset", &slot_off, &slot_gap)) {
    json.field("ok", false);
    json.field("error", "needs_gap");
    json.field("step", "9");
    json.field("reason", "location-slot-anchor-missing");
    json.field("fenceFailed", "location-slot");
    json.field("stepsDone", static_cast<long long>(done));
    json.field("note", "the call was NOT made: world+0xb8 is the location relation the fence needs");
    json.end_object();
    return json.good();
  }
  const FenceResult fence = fence_location(world, location, options.fence_object);
  {
    char note[224];
    std::snprintf(note, sizeof(note),
                  "location=0x%llx criteria=%s ok=%d reason=%s region(mapped=%d readable=%d writable=%d "
                  "executable=%d)",
                  static_cast<unsigned long long>(location), fence.criteria, fence.ok ? 1 : 0, fence.reason,
                  fence.facts.mapped ? 1 : 0, fence.facts.readable ? 1 : 0, fence.facts.writable ? 1 : 0,
                  fence.facts.executable ? 1 : 0);
    stage_note("9", "fence", note);
  }
  if (!fence.ok) {
    json.field("ok", false);
    json.field("error", "needs_gap");
    json.field("step", location == 0 ? "8" : "9");
    json.field("reason", fence.reason);
    json.field("fenceFailed", fence.failed);
    json.field("stepsDone", static_cast<long long>(done));
    json.field("note", "the call was NOT made: the engine would dereference inputs that are not sane "
                       "(task-53 crashed in this area with EXC_BAD_ACCESS at 0x20)");
    write_fence_json(json, fence);
    json.end_object();
    return json.good();
  }
  if (stop_before(9)) return partial_skip(9);
  if (!call_with_marker("9", "kLocationTileMapEnsure", location, 0, 0, 0, 0, &call_result, &call_reason)) {
    return fail(json, "step-failed", "9", call_reason[0] != '\0' ? call_reason : "ensure-failed", done);
  }
  ++done;
  if (stop_after(9)) return partial_upto(9);

  // ---- step 10: Lookup(loc0) != 0 (+ optional direct world-load) -----------
  if (stop_before(10)) return partial_skip(10);
  std::uint64_t lookup0 = 0;
  if (!call_with_marker("10", "kLocationLookup", location, 0, 0, 0, 0, &lookup0, &call_reason) || lookup0 == 0) {
    return fail(json, "needs_gap", "10", "lookup(loc0)==0 after Ensure (preheat failed)", done);
  }
  std::uint64_t b8_after_direct = 0;
  if (options.world_load) {
    if (!call_with_marker("10", "kDirectWorldLoad", world, location, 0, 0, 1, &call_result, &call_reason)) {
      return fail(json, "step-failed", "10", call_reason[0] != '\0' ? call_reason : "direct-world-load-failed", done);
    }
    // 0x460db8's first effective instruction is `str x21,[x20,#0xb8]!` (ERRATA
    // 39.2), so after this call world+0xb8 must hold the location we passed.
    (void)read_u64(world + slot_off, &b8_after_direct);
    char note[160];
    std::snprintf(note, sizeof(note), "world+0xb8 after 0x460db8 = 0x%llx (passed loc0=0x%llx; equal=%d)",
                  static_cast<unsigned long long>(b8_after_direct), static_cast<unsigned long long>(location),
                  b8_after_direct == location ? 1 : 0);
    stage_note("10", "direct-world-load", note);
  }
  ++done;
  if (stop_after(10)) return partial_upto(10);

  // ---- step 11: root1 = json_parse(&LibgString(text), 0, 100) --------------
  if (stop_before(11)) return partial_skip(11);
  if (kMatchRootJsonLength < 2) return fail(json, "step-failed", "11", "root-text-too-short", done);
  std::uint64_t root_string[2] = {0, 0};
  std::uint64_t root_arg = 0;
  {
    // LibgString shape copied verbatim from the verified lldb recipe
    // (loc55.py raw_root(): struct.pack("<iiQ", -1, len, data)); a raw char*
    // makes the engine read the JSON text AS the struct (task-57 blocker B).
    std::int32_t magic = -1;
    std::int32_t length = static_cast<std::int32_t>(kMatchRootJsonLength);
    std::uint64_t data = reinterpret_cast<std::uint64_t>(kMatchRootJson);
    std::memcpy(&root_string[0], &magic, 4);
    std::memcpy(reinterpret_cast<char *>(&root_string[0]) + 4, &length, 4);
    root_string[1] = data;
    root_arg = options.json_libgstring ? reinterpret_cast<std::uint64_t>(root_string)
                                      : reinterpret_cast<std::uint64_t>(kMatchRootJson);
  }
  std::uint64_t root1 = 0;
  {
    const bool called = call_with_marker("11", "kJsonParse", root_arg, 0, 100, 0, 0, &root1, &call_reason);
    if (!called || root1 == 0) {
      return fail(json, "step-failed", "11",
                  !called ? (call_reason[0] != '\0' ? call_reason : "call-refused") : "json-parse-null", done);
    }
  }
  ++done;
  if (stop_after(11)) return partial_upto(11);

  // ---- step 12: S3b loadReplay(mgr1, root1, 0, 0) (expected INCOMPLETE) ----
  if (stop_before(12)) return partial_skip(12);
  std::uint64_t world_b8_before = 0;
  std::uint64_t world_b8_after = 0;
  std::uint64_t ctx_holder = 0;
  std::uint64_t ctx_world = 0;
  std::uint64_t ctx_world_b8 = 0;
  {
    // Read-only survey of the ctx chain, then (opt-in) prime it with the same
    // direct world-load the engine's own startup uses.
    (void)read_u64(ctx_a + 0x90, &ctx_holder);
    if (ctx_holder != 0) (void)read_u64(ctx_holder + 0xa8, &ctx_world);
    if (ctx_world != 0) (void)read_u64(ctx_world + slot_off, &ctx_world_b8);
    {
      char note[256];
      std::snprintf(note, sizeof(note),
                    "ctx=0x%llx *(ctx+0x90)=0x%llx ctxWorld=0x%llx ctxWorld+0xb8=0x%llx (ourWorld=0x%llx "
                    "ourWorld+0xb8=0x%llx)",
                    static_cast<unsigned long long>(ctx_a), static_cast<unsigned long long>(ctx_holder),
                    static_cast<unsigned long long>(ctx_world), static_cast<unsigned long long>(ctx_world_b8),
                    static_cast<unsigned long long>(world), static_cast<unsigned long long>(world_b8_before));
      stage_note("12", "ctx-chain", note);
    }
    if (options.prime_ctx && ctx_world != 0 && ctx_world_b8 == 0) {
      if (!call_with_marker("12", "kDirectWorldLoad", ctx_world, location, 0, 0, 1, &call_result, &call_reason)) {
        return fail(json, "step-failed", "12",
                    call_reason[0] != '\0' ? call_reason : "ctx-world-load-failed", done);
      }
      (void)read_u64(ctx_world + slot_off, &ctx_world_b8);
      char note[192];
      std::snprintf(note, sizeof(note), "ctxWorld+0xb8 after 0x460db8 = 0x%llx (loc0=0x%llx equal=%d)",
                    static_cast<unsigned long long>(ctx_world_b8), static_cast<unsigned long long>(location),
                    ctx_world_b8 == location ? 1 : 0);
      stage_note("12", "prime-ctx", note);
    }
  }
  {
    // The measured precondition (task-59 D3 + ERRATA 39.2/39.4 R4): loadReplay
    // internally runs the world-load orchestrator, whose caller at image+0x7bb654
    // reads the location it will store; with a 0 location it takes the
    // `cbz x25 -> +0x7bb658` path and faults at [0+0xa8]. Record it BEFORE the
    // call, and refuse the call when it is 0.
    (void)read_u64(world + slot_off, &world_b8_before);
    {
      char note[224];
      std::snprintf(note, sizeof(note),
                    "world=0x%llx world+0xb8=0x%llx loc0=0x%llx directWorldLoad=%d requireB8=%d",
                    static_cast<unsigned long long>(world), static_cast<unsigned long long>(world_b8_before),
                    static_cast<unsigned long long>(location), options.world_load ? 1 : 0,
                    options.require_b8 ? 1 : 0);
      stage_note("12", "precondition", note);
    }
    if (options.require_b8 && world_b8_before == 0) {
      json.field("ctxChainHolder", static_cast<unsigned long long>(ctx_holder));
  json.field("ctxWorld", static_cast<unsigned long long>(ctx_world));
  json.field("ctxWorldB8", static_cast<unsigned long long>(ctx_world_b8));
  json.field("worldB8AfterDirectWorldLoad", static_cast<unsigned long long>(b8_after_direct));
  json.field("worldB8BeforeLoad", static_cast<unsigned long long>(world_b8_before));
      json.field("loc0", static_cast<unsigned long long>(location));
      json.field("directWorldLoad", options.world_load);
      return fail(json, "needs_gap", "12",
                  "world+0xb8 is 0 before loadReplay: the engine's internal world-load orchestrator reads a NULL "
                  "location there (image+0x7bb654 -> cbz x25 -> +0x7bb658) and faults at [0+0xa8]; task-59 D3 "
                  "measured exactly that. Call 0x460db8(world,loc,0,0,1) first (--world-load=on) or pass "
                  "--require-b8=off to attempt the load anyway",
                  done);
    }
    FieldSnapshot before;
    FieldSnapshot before_world;
    snapshot_fields(manager, kManagerSpan, &before);
    snapshot_fields(world, kWorldSpan, &before_world);
    if (!call_with_marker("12", "kLoadReplay", manager, root1, 0, 0, 0, &call_result, &call_reason)) {
      return fail(json, "step-failed", "12", call_reason[0] != '\0' ? call_reason : "loadReplay-attempt1-failed", done);
    }
    (void)read_u64(world + slot_off, &world_b8_after);
    FieldSnapshot after;
    FieldSnapshot after_world;
    snapshot_fields(manager, kManagerSpan, &after);
    snapshot_fields(world, kWorldSpan, &after_world);
    attempt1_manager = diff_snapshots(before, after);
    attempt1_world = diff_snapshots(before_world, after_world);
    stage_note("12", "completeness-attempt1", "manager/world field changes recorded");
  }
  ++done;
  if (stop_after(12)) return partial_upto(12);

  // ---- step 13: S4 loc_eng = *(world+0xb8) --------------------------------
  if (stop_before(13)) return partial_skip(13);
  std::uint64_t world2 = 0;
  std::uint64_t loc_eng = 0;
  if (!read_u64(manager + 0xa8, &world2) || world2 == 0 || !read_u64(world2 + slot_off, &loc_eng) || loc_eng == 0) {
    return fail(json, "needs_gap", "13", "loc_eng = *(world+0xb8) is 0 after attempt1", done);
  }
  ++done;
  if (stop_after(13)) return partial_upto(13);

  // ---- step 14: S5 i32(loc_eng+0x40) == location id ------------------------
  if (stop_before(14)) return partial_skip(14);
  std::int32_t engine_location_id = 0;
  {
    std::uint64_t id_field = 0;
    const char *id_gap = "";
    if (!offset_lookup("kLocationIdFieldOffset", &id_field, &id_gap)) {
      return fail(json, "needs_gap", "14", "kLocationIdFieldOffset", done);
    }
    std::uint32_t raw_id = 0;
    if (!read_u32(loc_eng + id_field, &raw_id)) {
      return fail(json, "needs_gap", "14", "location id unreadable", done);
    }
    engine_location_id = static_cast<std::int32_t>(raw_id);
    if (engine_location_id != options.location_id) {
      char reason[96] = {};
      std::snprintf(reason, sizeof(reason), "location-id-mismatch: engine=%d expected=%d", engine_location_id,
                    options.location_id);
      return fail(json, "needs_gap", "14", reason, done);
    }
    engine_location_id_value = static_cast<std::uint64_t>(engine_location_id);
  }
  ++done;
  if (stop_after(14)) return partial_upto(14);

  // ---- step 15: S6 Ensure(loc_eng) + Lookup(loc_eng) != 0 ------------------
  if (stop_before(15)) return partial_skip(15);
  if (!call_with_marker("15", "kLocationTileMapEnsure", loc_eng, 0, 0, 0, 0, &call_result, &call_reason)) {
    return fail(json, "step-failed", "15", call_reason[0] != '\0' ? call_reason : "ensure(loc_eng)-failed", done);
  }
  std::uint64_t lookup_eng = 0;
  if (!call_with_marker("15", "kLocationLookup", loc_eng, 0, 0, 0, 0, &lookup_eng, &call_reason) || lookup_eng == 0) {
    return fail(json, "needs_gap", "15", "lookup(loc_eng)==0 after Ensure", done);
  }
  ++done;
  if (stop_after(15)) return partial_upto(15);

  // ---- step 16: S7 fresh manager + fresh root -> FULL load -----------------
  if (stop_before(16)) return partial_skip(16);
  void *manager2_raw = std::calloc(1, static_cast<std::size_t>(manager_size));
  if (manager2_raw == nullptr) return fail(json, "step-failed", "16", "calloc2-null", done);
  const std::uint64_t manager2 = reinterpret_cast<std::uint64_t>(manager2_raw);
  if (!call_with_marker("16", "kGameStateManagerCtor", manager2, 1, ctx_a, ctx_b, 0, &call_result, &call_reason) ||
      !call_with_marker("16", "kGameStateManagerSetup", manager2, 1, 0, 0, 0, &call_result, &call_reason)) {
    return fail(json, "step-failed", "16", "mgr2 ctor/setup failed", done);
  }
  std::uint64_t world_m2 = 0;
  (void)read_u64(manager2 + 0xa8, &world_m2);
  std::uint64_t root2 = 0;
  {
    const bool called = call_with_marker("16", "kJsonParse", root_arg, 0, 100, 0, 0, &root2, &call_reason);
    if (!called || root2 == 0) {
      return fail(json, "step-failed", "16",
                  !called ? (call_reason[0] != '\0' ? call_reason : "call-refused") : "json-parse-null (root2)", done);
    }
  }
  std::uint64_t world_m2_b8 = 0;
  (void)read_u64(world_m2 + slot_off, &world_m2_b8);
  {
    FieldSnapshot before;
    FieldSnapshot before_world;
    snapshot_fields(manager2, kManagerSpan, &before);
    snapshot_fields(world_m2, kWorldSpan, &before_world);
    if (!call_with_marker("16", "kLoadReplay", manager2, root2, 0, 0, 0, &call_result, &call_reason)) {
      return fail(json, "step-failed", "16", call_reason[0] != '\0' ? call_reason : "loadReplay-attempt2-failed", done);
    }
    FieldSnapshot after;
    FieldSnapshot after_world;
    snapshot_fields(manager2, kManagerSpan, &after);
    std::uint64_t world_after = 0;
    if (!read_u64(manager2 + 0xa8, &world_after) || world_after == 0) world_after = world_m2;
    snapshot_fields(world_after, kWorldSpan, &after_world);
    attempt2_manager = diff_snapshots(before, after);
    attempt2_world = diff_snapshots(before_world, after_world);
    stage_note("16", "completeness-attempt2", "manager/world field changes recorded");
  }
  ++done;
  if (stop_after(16)) return partial_upto(16);

  // ---- step 17: S8 acceptance (towers AND completion, reported apart) ------
  if (stop_before(17)) return partial_skip(17);
  EntityRecord records[kMaxEntitySlots] = {};
  EntitySummary summary = {};
  const std::uint32_t written = enumerate_entities(manager2, records, kMaxEntitySlots, &summary);
  const std::int32_t kings = count_king_slots(records, written);
  const std::int32_t princesses = static_cast<std::int32_t>(summary.validated) - kings;
  const bool towers_ok = written > 0 && summary.validated >= 6 && kings == 2;
  if (!towers_ok) {
    char reason[128] = {};
    std::snprintf(reason, sizeof(reason), "S8 acceptance failed: validated=%u kings=%d (want 6 towers, 2 kings)",
                  summary.validated, kings);
    return fail(json, "step-failed", "17", summary.enumeration_reason[0] != 0 && summary.validated == 0
                                          ? summary.enumeration_reason
                                          : reason,
                done);
  }
  ++done;
  if (stop_after(17)) return partial_upto(17);

  // ---- step 18: S9 repeat the second phase with a third manager -----------
  if (stop_before(18)) return partial_skip(18);
  std::uint32_t second_validated = 0;
  std::int32_t second_kings = 0;
  std::int32_t second_princesses = 0;
  const std::uint64_t first_manager = manager2;
  {
    void *manager3_raw = std::calloc(1, static_cast<std::size_t>(manager_size));
    if (manager3_raw == nullptr) return fail(json, "step-failed", "18", "calloc3-null", done);
    const std::uint64_t manager3 = reinterpret_cast<std::uint64_t>(manager3_raw);
    std::uint64_t root3 = 0;
    const bool ctor_ok =
        call_with_marker("18", "kGameStateManagerCtor", manager3, 1, ctx_a, ctx_b, 0, &call_result, &call_reason);
    const bool setup_ok =
        ctor_ok && call_with_marker("18", "kGameStateManagerSetup", manager3, 1, 0, 0, 0, &call_result, &call_reason);
    const bool parse_ok =
        setup_ok && call_with_marker("18", "kJsonParse", root_arg, 0, 100, 0, 0, &root3, &call_reason);
    if (!parse_ok || root3 == 0) {
      return fail(json, "step-failed", "18",
                  !parse_ok ? (call_reason[0] != '\0' ? call_reason : "call-refused") : "json-parse-null (root3)",
                  done);
    }
    if (!call_with_marker("18", "kLoadReplay", manager3, root3, 0, 0, 0, &call_result, &call_reason)) {
      return fail(json, "step-failed", "18",
                  call_reason[0] != '\0' ? call_reason : "second-verification-load-failed", done);
    }
    EntityRecord records2[kMaxEntitySlots] = {};
    EntitySummary summary2 = {};
    const std::uint32_t written2 = enumerate_entities(manager3, records2, kMaxEntitySlots, &summary2);
    second_validated = summary2.validated;
    second_kings = count_king_slots(records2, written2);
    second_princesses = static_cast<std::int32_t>(second_validated) - second_kings;
    if (written2 == 0 || second_validated < 6 || second_kings != 2) {
      return fail(json, "step-failed", "18", "S9 second verification failed", done);
    }
  }
  ++done;
  if (done > kStepCount) done = kStepCount;

  g_last_manager = first_manager;
  json.field("ok", true);
  json.field("partial", false);
  json.field("manager", static_cast<long long>(first_manager));
  json.field("stepsDone", static_cast<long long>(done));
  json.field("enumerationEntryUsed", summary.entry_used);
  json.field("entitiesValidated", static_cast<long long>(summary.validated));
  json.field("towersChecked", "6 slots / 2 kings / 4 princess (S8)");
  // Tower instances and completion are SEPARATE verdicts (ERRATA 40.1): they are
  // reported in separate objects and never merged into one "full" flag.
  json.begin_object("towers");
  json.field("slotCount", static_cast<long long>(written));
  json.field("validated", static_cast<long long>(summary.validated));
  json.field("kings", static_cast<long long>(kings));
  json.field("princesses", static_cast<long long>(princesses));
  json.field("emptySlots", static_cast<long long>(summary.slots_empty));
  json.field("unreadableSlots", static_cast<long long>(summary.slots_unreadable));
  json.field("enumerationEntryUsed", summary.entry_used);
  json.field("secondValidation", "see secondVerification* fields");
  json.end_object();
  json.field("locationIdExpected", static_cast<long long>(options.location_id));
  json.field("locationIdEngine", static_cast<long long>(engine_location_id_value));
  json.field("secondVerificationValidated", static_cast<long long>(second_validated));
  json.field("secondVerificationKings", static_cast<long long>(second_kings));
  json.field("secondVerificationPrincesses", static_cast<long long>(second_princesses));
  json.begin_object("completionCounters");
  json.field("metric", "count of non-zero 8-byte words whose value changed across one loadReplay "
                       "(same span/semantics as the verified lldb recipe loc55.py snap())");
  json.field("refManager", static_cast<long long>(kManagerChangedRef));
  json.field("refWorld", static_cast<long long>(kWorldChangedRef));
  write_delta_json(json, "attempt1", attempt1_manager, kManagerChangedRef);
  json.begin_object("attempt1World");
  json.field("changed", static_cast<long long>(attempt1_world.changed));
  json.field("reference", static_cast<long long>(kWorldChangedRef));
  json.field("full", attempt1_world.changed >= kWorldChangedRef);
  json.field("nonZeroWordsBefore", static_cast<long long>(attempt1_world.readable_before));
  json.field("nonZeroWordsAfter", static_cast<long long>(attempt1_world.readable_after));
  json.begin_array("changedOffsets");
  for (std::uint32_t index = 0; index < attempt1_world.reported; ++index) {
    json.element(static_cast<unsigned long long>(attempt1_world.offsets[index]));
  }
  json.end_array();
  json.end_object();
  write_delta_json(json, "attempt2", attempt2_manager, kManagerChangedRef);
  json.begin_object("attempt2World");
  json.field("changed", static_cast<long long>(attempt2_world.changed));
  json.field("reference", static_cast<long long>(kWorldChangedRef));
  json.field("full", attempt2_world.changed >= kWorldChangedRef);
  json.field("nonZeroWordsBefore", static_cast<long long>(attempt2_world.readable_before));
  json.field("nonZeroWordsAfter", static_cast<long long>(attempt2_world.readable_after));
  json.begin_array("changedOffsets");
  for (std::uint32_t index = 0; index < attempt2_world.reported; ++index) {
    json.element(static_cast<unsigned long long>(attempt2_world.offsets[index]));
  }
  json.end_array();
  json.end_object();
  json.field("attempt1Full", attempt1_manager.changed >= kManagerChangedRef && attempt1_world.changed >= kWorldChangedRef);
  json.field("attempt2Full", attempt2_manager.changed >= kManagerChangedRef && attempt2_world.changed >= kWorldChangedRef);
  json.field("note", "completion counters are NOT the tower instance count (ERRATA 40.1); both are reported above");
  json.end_object();
  json.field("fenceOk", fence.ok);
  json.field("worldB8BeforeLoad", static_cast<unsigned long long>(world_b8_before));
  json.field("worldB8AfterLoad", static_cast<unsigned long long>(world_b8_after));
  json.field("worldB8BeforeSecondLoad", static_cast<unsigned long long>(world_m2_b8));
  json.field("loc0", static_cast<unsigned long long>(location));
  json.field("next", "observe (the entity face reads this manager)");
  json.end_object();
  if (!json.good()) {
    std::snprintf(out, capacity, "{\"ok\":false,\"error\":\"response-buffer-overflow\"}");
    return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// Main-thread hand-off (--thread=main).
//
// Rationale: the verified lldb recipe ran every engine call on
// thread #1/com.apple.main-thread with the rest of the process stopped
// (ipa-location/raw/{L2,L3,R2}/lldb.log). The probe's socket handler runs on a
// pthread instead, concurrently with the live main thread. dispatch_async_f to
// the main queue reproduces the main-thread half of that difference (it cannot
// stop the other threads, and that limit is stated in the report).
// ---------------------------------------------------------------------------

struct MainThreadJob {
  const char *args;
  char *response;
  std::size_t capacity;
  bool ok;
  // 0 = queued, 1 = running, 2 = done, 3 = abandoned. Plain int + __atomic
  // builtins: this dylib is linked with clang (no libc++abi), so std::atomic's
  // exception personality symbol must not be pulled in.
  int state;
  dispatch_semaphore_t done;
};

void main_thread_trampoline(void *raw) {
  MainThreadJob *job = static_cast<MainThreadJob *>(raw);
  if (job == nullptr) return;
  int expected = 0;
  if (!__atomic_compare_exchange_n(&job->state, &expected, 1, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
    return;  // abandoned before it ran
  }
  job->ok = selfmatch_run_body(job->args, job->response, job->capacity);
  __atomic_store_n(&job->state, 2, __ATOMIC_SEQ_CST);
  dispatch_semaphore_signal(job->done);
}

bool selfmatch_run_on_main(const char *args, char *out, std::size_t capacity,
                           const RunOptions &options) {
  MainThreadJob *job = static_cast<MainThreadJob *>(std::calloc(1, sizeof(MainThreadJob)));
  if (job == nullptr) {
    std::snprintf(out, capacity, "{\"ok\":false,\"error\":\"main-thread-job-alloc\"}");
    return true;
  }
  job->args = args;
  job->capacity = capacity;
  job->response = static_cast<char *>(std::calloc(1, capacity));
  job->done = dispatch_semaphore_create(0);
  if (job->response == nullptr || job->done == nullptr) {
    std::free(job->response);
    std::free(job);
    std::snprintf(out, capacity, "{\"ok\":false,\"error\":\"main-thread-job-alloc\"}");
    return true;
  }
  stage_note("0", "thread-main", "queueing the sequence on the main queue");
  dispatch_async_f(dispatch_get_main_queue(), job, &main_thread_trampoline);
  const dispatch_time_t deadline =
      dispatch_time(DISPATCH_TIME_NOW, static_cast<std::int64_t>(options.main_timeout_ms) * 1000000ll);
  const long waited = dispatch_semaphore_wait(job->done, deadline);
  if (waited == 0) {
    std::snprintf(out, capacity, "%s", job->response);
    stage_note("0", "thread-main", "main-thread run returned");
    std::free(job->response);
    std::free(job);
    return true;
  }
  int expected = 0;
  const bool abandoned = __atomic_compare_exchange_n(&job->state, &expected, 3, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
  char note[160];
  std::snprintf(note, sizeof(note),
                "main thread did not complete the sequence within %u ms (abandoned=%d); the job buffer is kept "
                "alive and is never freed",
                static_cast<unsigned>(options.main_timeout_ms), abandoned ? 1 : 0);
  stage_note("0", "thread-main", note);
  std::snprintf(out, capacity,
                "{\"ok\":false,\"error\":\"main-thread-timeout\",\"timeoutMs\":%u,\"abandoned\":%s,"
                "\"note\":\"the engine call may still be running on the main thread; this reply is NOT evidence "
                "that the call failed\"}",
                static_cast<unsigned>(options.main_timeout_ms), abandoned ? "true" : "false");
  return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// Read-only location-source survey (task-59). No risky call: getters + ctor of a
// cold manager are all calls the sequence itself already makes.
// ---------------------------------------------------------------------------
namespace {

void write_source_json(JsonWriter &json, const char *name, std::uint64_t value, const char *note) {
  json.element_object();
  json.field("name", name);
  json.field("value", static_cast<unsigned long long>(value));
  bool mapped = false;
  bool readable = false;
  bool writable = false;
  bool executable = false;
  address_region_facts(value, &mapped, &readable, &writable, &executable);
  json.field("mapped", mapped);
  json.field("readable", readable);
  json.field("writable", writable);
  json.field("executable", executable);
  std::uint64_t first_word = 0;
  json.field("firstWordReadable", value != 0 && read_u64(value, &first_word));
  if (value != 0 && first_word != 0) json.field("firstWord", static_cast<unsigned long long>(first_word));
  json.field("note", note);
  json.end_object();
}

bool survey(const char *args, char *out, std::size_t capacity) {
  if (out == nullptr || capacity < 256) return false;
  (void)observe_fixture_ensure();  // TEST-ONLY: arm the fixture stubs when requested
  const RunOptions options = parse_run_options(args);
  const bool build_manager = std::strstr(args != nullptr ? args : "", "--manager=on") != nullptr;
  std::size_t used = 0;
  JsonWriter json(out, capacity, used);
  json.begin_object();
  json.field("ok", true);
  json.field("survey", "location sources the world-load orchestrator could use (read-only)");
  json.field("engineAttached", engine_attached());
  json.field("testOnly", fixture_armed());
  json.field("stageFile", stage_path());
  if (!engine_attached() && !fixture_armed()) {
    json.field("note", "engine not attached: only the probe-local facts below are meaningful");
  }
  const char *call_reason = "";
  std::uint64_t call_result = 0;
  std::uint64_t ctx_a = 0;
  std::uint64_t ctx_b = 0;
  (void)call_with_marker("1", "kGameStateContextAFactory", 0, 0, 0, 0, 0, &ctx_a, &call_reason);
  (void)call_with_marker("2", "kGameStateContextBFactory", 0, 0, 0, 0, 0, &ctx_b, &call_reason);
  json.field("ctxA", static_cast<unsigned long long>(ctx_a));
  json.field("ctxB", static_cast<unsigned long long>(ctx_b));

  std::uint64_t slot_off = 0;
  const char *gap = "";
  (void)offset_lookup("kWorldLocationSlotOffset", &slot_off, &gap);
  json.field("worldLocationSlotOffset", static_cast<unsigned long long>(slot_off));

  std::uint64_t ctx_holder = 0;
  std::uint64_t ctx_world = 0;
  std::uint64_t ctx_world_b8 = 0;
  std::uint64_t ctx_1b0 = 0;
  std::uint64_t ctx_190 = 0;
  std::uint64_t ctx_2d8 = 0;
  std::uint64_t ctx_d0 = 0;
  if (ctx_a != 0) {
    (void)read_u64(ctx_a + 0x90, &ctx_holder);
    if (ctx_holder != 0) (void)read_u64(ctx_holder + 0xa8, &ctx_world);
    if (ctx_world != 0 && slot_off != 0) (void)read_u64(ctx_world + slot_off, &ctx_world_b8);
    (void)read_u64(ctx_a + 0x1b0, &ctx_1b0);
    (void)read_u64(ctx_a + 0x190, &ctx_190);
    (void)read_u64(ctx_a + 0x2d8, &ctx_2d8);
    (void)read_u64(ctx_a + 0xd0, &ctx_d0);
  }
  json.begin_array("ctxChain");
  write_source_json(json, "ctx", ctx_a, "0x89390()");
  write_source_json(json, "*(ctx+0x90)", ctx_holder, "ERRATA 39.1 native sequence hop 1");
  write_source_json(json, "ctxWorld=*(holder+0xa8)", ctx_world, "ERRATA 39.1 native sequence hop 2");
  write_source_json(json, "ctxWorld+slot(kWorldLocationSlotOffset)", ctx_world_b8,
                    "the location the engine's own world-load stores");
  write_source_json(json, "*(ctx+0x1b0)", ctx_1b0, "orchestrator F stores the location here (0x465990)");
  write_source_json(json, "*(ctx+0x190)", ctx_190, "F reads *(+0x190) after storing +0x1b0");
  write_source_json(json, "*(ctx+0x2d8)", ctx_2d8, "0x4658a0(ctx) primary");
  write_source_json(json, "*(ctx+0xd0)", ctx_d0, "0x4658a0(ctx) fallback");
  json.end_array();

  std::uint64_t live_manager = 0;
  std::uint64_t live_world = 0;
  std::uint64_t live_world_b8 = 0;
  (void)call_with_marker("0", "kLiveManagerGetter", 0, 0, 0, 0, 0, &live_manager, &call_reason);
  if (live_manager != 0) {
    (void)read_u64(live_manager + 0xa8, &live_world);
    if (live_world != 0 && slot_off != 0) (void)read_u64(live_world + slot_off, &live_world_b8);
  }
  json.begin_array("liveManager");
  write_source_json(json, "kLiveManagerGetter()", live_manager, "anchor 0x40a534 (status 未证实)");
  write_source_json(json, "live+0xa8", live_world, "live manager -> world");
  write_source_json(json, "liveWorld+slot", live_world_b8, "live world's stored location");
  json.end_array();

  json.begin_array("coldManager");
  if (build_manager) {
    std::uint64_t manager_size = 0;
    if (offset_lookup("kGameStateManagerSize", &manager_size, &gap) && manager_size != 0) {
      void *raw = std::calloc(1, static_cast<std::size_t>(manager_size));
      if (raw != nullptr) {
        const std::uint64_t manager = reinterpret_cast<std::uint64_t>(raw);
        std::uint64_t cold_world = 0;
        std::uint64_t cold_world_b8 = 0;
        (void)call_with_marker("4", "kGameStateManagerCtor", manager, 1, ctx_a, ctx_b, 0, &call_result, &call_reason);
        (void)call_with_marker("5", "kGameStateManagerSetup", manager, 1, 0, 0, 0, &call_result, &call_reason);
        (void)read_u64(manager + 0xa8, &cold_world);
        if (cold_world != 0 && slot_off != 0) (void)read_u64(cold_world + slot_off, &cold_world_b8);
        write_source_json(json, "coldManager", manager, "calloc + ctor + setup (the sequence's own build)");
        write_source_json(json, "coldWorld=cold+0xa8", cold_world, "the world the sequence passes to loadReplay");
        write_source_json(json, "coldWorld+slot", cold_world_b8, "0 => the orchestrator has no location");
      }
    }
  }
  json.end_array();
  json.field("argument", "selfmatch-dryrun style; add --manager=on to build a cold manager as well");
  json.end_object();
  if (!json.good()) {
    std::snprintf(out, capacity, "{\"ok\":false,\"error\":\"response-buffer-overflow\"}");
    return false;
  }
  (void)options;
  return true;
}

}  // namespace

bool selfmatch_locations_json(const char *args, char *out, std::size_t capacity) {
  return survey(args, out, capacity);
}

bool selfmatch_run_json(const char *args, char *out, std::size_t capacity) {
  if (out == nullptr || capacity < 128) return false;
  const RunOptions options = parse_run_options(args);
  if (!options.thread_main) return selfmatch_run_body(args, out, capacity);
  return selfmatch_run_on_main(args, out, capacity, options);
}

std::uint64_t selfmatch_last_manager() { return g_last_manager; }

}  // namespace crprobe
