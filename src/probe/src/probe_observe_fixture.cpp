#include "probe_observe.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>

#include "probe_engine_bridge.h"
#include "probe_json.h"
#include "probe_log.h"
#include "probe_match_root_generated.h"
#include "probe_observe_live_fixture.h"


// ============================================================================
// TEST-ONLY synthetic observe fixture.
//
// Discipline (unchanged since task-26, extended in task-45):
//   * OFF by default; only CRPROBE_OBSERVE_FIXTURE=1 (or selfhost
//     --observe-fixture, which sets that env var before dlopen) turns it on;
//   * installing it arms the TEST-ONLY override table, which forces
//     evidence_available() == false, so no method can ever report ready because
//     of the fixture;
//   * it only validates the PIPELINE. It is not engine data and must never be
//     quoted as a measurement.
//
// task-45: the fixture now builds the task-42 SHAPE (world chain + inline 6-slot
// array + vtable getters + hitpoint component) so the real offsets in the
// generated address table are exercised. Two profiles:
//   CRPROBE_FIXTURE_PROFILE=synthetic (default): king 2400/2400, princess 1600/1600
//     (round numbers, king > princess: the criteria are value-agnostic, so the
//      fixture must satisfy the same relations the real towers do)
//   CRPROBE_FIXTURE_PROFILE=task42:             king 4824/4824, princess 1512/1512
//     (the task-42 regression baseline values; still fixture data, not a measurement)
// Break knobs for the negative cases (task-45 item 5, extended by task-48):
//   CRPROBE_FIXTURE_BREAK=backlink|engine_type|emptyslot|badptr|family
//                        |hpneqmax|kingltprincess|samekind
//                        |entryfallback (first world candidate Y=0, second valid)
//                        |entrynone (all five world candidates Y=0)
//                        |selfmatch_ctor (ctor postcondition fails)
//                        |selfmatch_load (loadReplay reports failure)
//                        |fence_null / fence_badptr / fence_same (step-7 fence negatives)
//                        |fence_noanchor (the fence source anchor is missing)
//                        |create_match_ensure (Lookup(loc)==0 after Ensure)
//                        |create_match_gate (mgr+0x24 already 4 before loadReplay)
//                        |create_match_slot_null (*(ctxA+0xad8) == 0: the factory
//                         derefs it with no null check, so the probe must refuse)
//                        |create_match_slot_nonzero (a non-zero needle in that
//                         slot: the probe must NOT refuse, only read/report it)
//                        |create_match_no_step (the step gate returns early)
//                        |create_match_count (om count 5, not 6)
//                        |parser_null / factory_null (the location fallback)
// The hp values below are FIXTURE VALUES, NOT criteria: no criterion in the probe
// compares against a fixed hp/maxHp number any more (task-48).
// ============================================================================

namespace crprobe {
namespace {

constexpr std::uint32_t kTowerCount = 6;
constexpr std::uint32_t kComponentsPerObject = 4;
constexpr std::uint32_t kHitpointComponentSlot = 2;
// NOT criteria: fixture hp values only (see the note above).
constexpr std::int32_t kSyntheticKingHp = 2400;
constexpr std::int32_t kSyntheticPrincessHp = 1600;
constexpr std::int32_t kTask42KingHp = 4824;
constexpr std::int32_t kTask42PrincessHp = 1512;
constexpr std::int32_t kClassFamily = 5;
constexpr std::int32_t kEngineType = 2;
constexpr std::uint64_t kWorldEntryOffsets[5] = {0x98, 0xa0, 0xa8, 0xb0, 0x238};
constexpr std::uint64_t kMidToContainerOffsets[5] = {0x150, 0x100, 0xb0, 0x60, 0x10};

// TOWER_LAYOUT (battle_env.py:138): (entity_id, owner, kind, x, y)
constexpr std::int32_t kOwner[6] = {0, 0, 0, 1, 1, 1};
constexpr std::int32_t kLayoutX[6] = {9000, 3500, 14500, 9000, 3500, 14500};
constexpr std::int32_t kLayoutY[6] = {3000, 6500, 6500, 29000, 25500, 25500};
constexpr bool kIsKingSlot[6] = {true, false, false, true, false, false};

// fixture-local field offsets (NOT engine offsets; the engine offsets come from
// the generated table)
constexpr std::uint64_t kOffPlayerElixirRaw = 0x40;
constexpr std::uint64_t kOffPlayerCrownsRaw = 0x44;
constexpr std::uint64_t kOffPlayerAccountId = 0x48;
constexpr std::uint64_t kOffManagerWorld = 0xa8;
// TEST-ONLY fixture value for the still-unlocated location source (task-55 will
// pin the real one in the evidence table).
constexpr std::uint64_t kOffWorldLocationSource = 0xb8;
constexpr std::uint64_t kOffManagerQueue = 0x38;
// TEST-ONLY fixture offset for the player block pointer (the real manager offset
// is NOT located; the fixture override supplies it for pipeline tests only).
constexpr std::uint64_t kOffPlayerBlockPointer = 0x1f0;
constexpr std::uint64_t kOffTowerArray = 0xf0;
constexpr std::uint64_t kOffObjectNativeId = 0x08;
constexpr std::uint64_t kOffObjectComponents = 0x18;
constexpr std::uint64_t kOffObjectComponentsCap = 0x20;
constexpr std::uint64_t kOffObjectComponentsCount = 0x24;
constexpr std::uint64_t kOffObjectClassDiscriminator = 0x2c;
constexpr std::uint64_t kOffObjectDataGlobalId = 0x48;
constexpr std::uint64_t kOffObjectOwner = 0x78;
constexpr std::uint64_t kOffObjectX = 0x7c;
constexpr std::uint64_t kOffObjectY = 0x80;
constexpr std::uint64_t kOffObjectCardId = 0xac;
constexpr std::uint64_t kOffComponentBacklink = 0x08;
constexpr std::uint64_t kOffComponentHp = 0x10;
constexpr std::uint64_t kOffComponentMaxHp = 0x14;
constexpr std::uint64_t kOffVtableKindGetter = 0x10;
constexpr std::uint64_t kOffVtableEngineType = 0x20;

// Buffer sizes below are FIXTURE LAYOUT ONLY (NOT criteria).
alignas(16) unsigned char g_manager[0x2000];
alignas(16) unsigned char g_queue[0x40];
alignas(16) unsigned char g_world[0x400];
// five world candidates (task-42): world+{0x98,0xa0,0xa8,0xb0,0x238} -> mid[i],
// mid[i]+{0x150,0x100,0xb0,0x60,0x10} -> the same container Y. task-44 measured
// that in some rounds only one of them resolves, so the encoder tries them all.
alignas(16) unsigned char g_mid[5][0x400];
alignas(16) unsigned char g_container[0x400];
alignas(16) unsigned char g_objects[kTowerCount][0x200];
alignas(16) unsigned char g_components[kTowerCount][kComponentsPerObject][0x40];
alignas(16) unsigned char g_logic_data[kTowerCount][0x40];
alignas(16) unsigned char g_players[2][0x100];
alignas(16) std::uint64_t g_component_vector[kTowerCount][kComponentsPerObject];
alignas(16) std::uint64_t g_tower_vtable[8];
alignas(16) std::uint64_t g_container_vtable[8];
alignas(16) std::uint64_t g_component_vtable[8];
// legacy vector path (kept so the pre-task-45 vector enumeration still compiles
// and can be selected by an explicit begin/end input)
alignas(16) std::uint64_t g_object_vector[kTowerCount];
alignas(8) std::uint64_t g_tick_counter = 0;

std::int32_t g_family_override = kClassFamily;

bool g_fixture_enabled = false;
bool g_fixture_installed = false;
pthread_mutex_t g_fixture_mutex = PTHREAD_MUTEX_INITIALIZER;

template <typename T> void store(std::uint64_t base, std::uint64_t offset, T value) {
  std::memcpy(reinterpret_cast<void *>(base + offset), &value, sizeof(T));
}

template <typename T> bool load(std::uint64_t base, std::uint64_t offset, T *out) {
  if (base == 0 || out == nullptr) return false;
  std::memcpy(out, reinterpret_cast<const void *>(base + offset), sizeof(T));
  return true;
}

const char *env_or(const char *name, const char *fallback);

std::int32_t fixture_kind_getter(void *self) {
  (void)self;
  return g_family_override;
}

// ---- task-52 form-B stubs: they let the whole self-built-match sequence run
// inside the TEST-ONLY fixture (no engine involved). --------------------------
std::uint64_t g_fixture_ctx_a = 0x1000;
std::uint64_t g_fixture_ctx_b = 0x2000;
// A REAL fixture block for the location object (the fence reads its class slot,
// so a fake constant like 0x3000 would be an unmapped address).
alignas(16) unsigned char g_location_block[0x80];
alignas(16) std::uint64_t g_location_vtable[8];
std::uint64_t g_fixture_location = 0;
std::uint64_t g_fixture_root = 0x4000;
bool g_fixture_ctor_ok = true;
bool g_fixture_load_ok = true;

// ---- task-88 create_match/step fixture ------------------------------------
// The create_match chain needs REAL blocks at the offsets the engine uses:
//   holder slot *(base+0x15bf2f8) -> root, *(root+0x20) = ctxA,
//   ctxA+0xad8 (the override guard slot), a LibgString("location") key,
//   world+0xc0 (registered entry), world+0xe0 -> player0 -> +0x10 -> om
//   {+0x08 data, +0x10 capacity, +0x14 count}, mgr+0x24/0x60/0x70/0x1e8.
alignas(16) unsigned char g_ctx_a_root[0x40];
alignas(16) unsigned char g_ctx_a_block[0x1000];  // covers +0xad8
alignas(16) unsigned char g_ctx_b_block[0x40];
// ERRATA-2026-09-29 §85.2: the factory at 0x100507bfc does `ldr x0,[x0,#0xad8]`
// and then `ldr x8,[x0]` with NO null check, so a healthy client's slot is
// NON-zero. The default fixture therefore installs a REAL hook object: its
// vtable[0x48] is a stub that returns 0, which is the engine's NORMAL path
// ("slot != 0 and the hook returns 0"). TEST-ONLY, never engine data.
alignas(16) unsigned char g_ctx_a_override_hook[0x20];
alignas(16) std::uint64_t g_ctx_a_override_vtable[16];
std::uint64_t g_ctx_a_singleton = 0;  // the *(base+0x15bf2f8) slot value
char g_location_key_text[16] = "location";
alignas(8) unsigned char g_location_key[0x10];
std::uint64_t g_fixture_parsed_location = 0;   // the location parser's answer
std::uint64_t g_fixture_factory_location = 0;  // the integer-key factory's answer
alignas(16) unsigned char g_player0_block[0x40];
alignas(16) unsigned char g_om_block[0x40];
alignas(16) std::uint64_t g_om_data[16];
std::uint32_t g_fixture_object_count = kTowerCount;

// Independent witnesses for the bridge-check negatives: these counters live in
// the fixture, so they cannot be produced by create_match's own report.
std::uint64_t g_cm_parser_calls = 0;
std::uint64_t g_cm_factory_calls = 0;
std::uint64_t g_cm_ensure_calls = 0;
std::uint64_t g_cm_lookup_calls = 0;
std::uint64_t g_cm_ctor_calls = 0;
std::uint64_t g_cm_setup_calls = 0;
std::uint64_t g_cm_load_calls = 0;
std::uint64_t g_cm_step_calls = 0;
std::uint64_t g_cm_ctxb_calls = 0;  // the ctxB getter: the guard must fire BEFORE it
std::uint64_t g_cm_last_manager = 0;
std::uint64_t g_cm_load_sentinel = 0;  // written by the loadReplay stub only

std::int32_t fixture_garbage_getter(void *self) {
  (void)self;
  return -1996263184;  // the container is not a LogicGameObject (task-42)
}

std::uint64_t fixture_ctx_a_factory(void) { return g_fixture_ctx_a; }
std::uint64_t fixture_ctx_b_factory(void) {
  ++g_cm_ctxb_calls;
  return g_fixture_ctx_b;
}
// §85.2: the override hook's stub. Returning 0 is the engine's NORMAL path: the
// factory then computes kind = key/1e6 instead of taking the override branch.
std::uint64_t fixture_override_hook_call(void *self) {
  (void)self;
  return 0;
}
std::uint64_t fixture_manager_ctor(std::uint64_t mgr, std::uint64_t a1, std::uint64_t a2, std::uint64_t a3,
                                   std::uint64_t a4) {
  (void)a1; (void)a2; (void)a3; (void)a4;
  ++g_cm_ctor_calls;
  g_cm_last_manager = mgr;
  if (g_fixture_ctor_ok) {
    // TEST-ONLY: build the fixture shape at the manager address the sequence
    // allocated, so a completed self-built match is observable end to end.
    store<std::uint64_t>(mgr, kOffManagerWorld, reinterpret_cast<std::uint64_t>(g_world));
    store<std::uint64_t>(mgr, kOffManagerQueue, reinterpret_cast<std::uint64_t>(g_queue));
    store<std::uint64_t>(mgr, 0x60, static_cast<std::uint64_t>(g_tick_counter));
    store<std::uint64_t>(mgr, 0xc58, reinterpret_cast<std::uint64_t>(&g_object_vector[0]));
    store<std::uint64_t>(mgr, 0xc60, reinterpret_cast<std::uint64_t>(&g_object_vector[kTowerCount]));
    store<std::uint64_t>(mgr, kOffPlayerBlockPointer, reinterpret_cast<std::uint64_t>(&g_players[0][0]));
  }
  if (std::strcmp(env_or("CRPROBE_FIXTURE_BREAK", "none"), "create_match_gate") == 0) {
    // negative ②: this manager has already spent its one loadReplay shot
    store<std::uint32_t>(mgr, 0x24, 4);
  }
  return mgr;
}
std::uint64_t fixture_manager_setup(std::uint64_t mgr, std::uint64_t a1) {
  (void)a1;
  ++g_cm_setup_calls;
  return mgr;
}
// ERRATA 39 stubs: LibgString ctor, location get-or-create, direct world-load.
std::uint64_t g_fixture_location_result = 0;  // 0 or kUnmappedAddress for the fence negatives
bool g_fixture_relation_bad = false;

std::uint64_t fixture_libg_string(std::uint64_t buf, std::uint64_t text, std::uint64_t a2) {
  (void)text; (void)a2;
  store<std::uint64_t>(buf, 0, 0x16ull);
  return buf;
}

std::uint64_t fixture_get_or_create(std::uint64_t ctx, std::uint64_t key, std::uint64_t a2) {
  (void)ctx; (void)key; (void)a2;
  return g_fixture_location_result;
}

// task-59 fence negative: an object placed in read-only data.  It is
// 8-aligned, mapped, readable, non-executable, has a non-zero first word,
// and is not writable; no runtime permission change is needed.
struct alignas(8) ReadOnlyFixtureLocation {
  const void* vptr;
};
const ReadOnlyFixtureLocation g_fixture_read_only_location = {
    &g_location_vtable[0],
};

alignas(16) unsigned char g_engine_location_block[0x80];
std::uint64_t g_fixture_engine_location = 0;
std::int32_t g_fixture_location_id = 15000199;
bool g_fixture_lookup_ok = true;

std::uint64_t fixture_location_lookup(std::uint64_t loc) {
  ++g_cm_lookup_calls;
  const char *break_knob = env_or("CRPROBE_FIXTURE_BREAK", "none");
  if (std::strcmp(break_knob, "create_match_ensure") == 0) return 0;
  return g_fixture_lookup_ok ? loc + 0x10 : 0;
}

std::uint64_t fixture_direct_world_load(std::uint64_t world, std::uint64_t loc, std::uint64_t a2, std::uint64_t a3,
                                       std::uint64_t a4) {
  (void)loc; (void)a2; (void)a3; (void)a4;
  // the engine writes ITS OWN location into world+0xb8 (ERRATA 41 S3/S4)
  store<std::uint64_t>(world, kOffWorldLocationSource, g_fixture_engine_location);
  return 1;
}
std::uint64_t fixture_tilemap_ensure(std::uint64_t location) {
  (void)location;
  ++g_cm_ensure_calls;
  return 1;
}

// task-88: the engine's own location parser 0x7d2f88 and the integer-key
// factory 0x100507bfc. The parser records the key pointer it was handed (so the
// probe's key plumbing can be checked) and returns g_fixture_parsed_location;
// when that is 0 create_match must fall back to the factory.
std::uint64_t g_cm_last_key_pointer = 0;
std::uint64_t g_cm_last_root = 0;
std::uint64_t g_cm_last_ctx_a = 0;

std::uint64_t fixture_location_parser(std::uint64_t root, std::uint64_t key, std::uint64_t ctx, std::uint64_t mode,
                                      std::uint64_t a4) {
  (void)mode;
  (void)a4;
  ++g_cm_parser_calls;
  g_cm_last_root = root;
  g_cm_last_key_pointer = key;
  g_cm_last_ctx_a = ctx;
  return g_fixture_parsed_location;
}

std::uint64_t fixture_integer_key_factory(std::uint64_t ctx, std::uint64_t key, std::uint64_t mode, std::uint64_t a3,
                                          std::uint64_t a4) {
  (void)a3;
  (void)a4;
  ++g_cm_factory_calls;
  g_cm_last_ctx_a = ctx;
  g_cm_last_key_pointer = key;
  (void)mode;
  return g_fixture_factory_location;
}

// task-88: the step entry 0x100711bac. The real one calls the leaf incrementer
// 0x1007c297c which adds 1 to mgr+0x60 AND mgr+0x70; the break knob
// create_match_no_step models the gate early-return instead.
std::uint64_t fixture_game_state_step(std::uint64_t mgr, std::uint64_t a1, std::uint64_t a2, std::uint64_t a3,
                                      std::uint64_t a4) {
  (void)a1;
  (void)a2;
  (void)a3;
  (void)a4;
  ++g_cm_step_calls;
  const char *break_knob = env_or("CRPROBE_FIXTURE_BREAK", "none");
  if (std::strcmp(break_knob, "create_match_no_step") == 0) return mgr;
  std::uint32_t tick = 0;
  std::memcpy(&tick, reinterpret_cast<const void *>(mgr + 0x60), sizeof(tick));
  ++tick;
  std::memcpy(reinterpret_cast<void *>(mgr + 0x60), &tick, sizeof(tick));
  std::uint32_t mirror = 0;
  std::memcpy(&mirror, reinterpret_cast<const void *>(mgr + 0x70), sizeof(mirror));
  ++mirror;
  std::memcpy(reinterpret_cast<void *>(mgr + 0x70), &mirror, sizeof(mirror));
  return mgr;
}

// task-59: json_parse's first argument is a LibgString-shaped struct
// {i32 magic, i32 byteLength, u64 data} (the verified lldb recipe builds exactly
// this: loc55.py raw_root() -> struct.pack("<iiQ", -1, len, data)). The fixture
// VALIDATES the shape, so the host self-check fails if the probe ever passes a
// raw char* again (that was task-57's blocker B: the engine read the JSON text
// AS the struct).
bool g_fixture_json_shape_ok = false;
char g_fixture_json_shape_reason[96] = {};

std::uint64_t fixture_json_parse(std::uint64_t text, std::uint64_t a1, std::uint64_t a2) {
  (void)a1;
  (void)a2;
  g_fixture_json_shape_ok = false;
  g_fixture_json_shape_reason[0] = '\0';
  if (text == 0) {
    std::snprintf(g_fixture_json_shape_reason, sizeof(g_fixture_json_shape_reason), "text-null");
    return 0;
  }
  const unsigned char *bytes = reinterpret_cast<const unsigned char *>(text);
  std::int32_t magic = 0;
  std::int32_t length = 0;
  std::uint64_t data = 0;
  std::memcpy(&magic, bytes, 4);
  std::memcpy(&length, bytes + 4, 4);
  std::memcpy(&data, bytes + 8, 8);
  if (magic != -1) {
    std::snprintf(g_fixture_json_shape_reason, sizeof(g_fixture_json_shape_reason),
                  "magic-not-minus-one (raw-char-pointer argument?)");
    CRPROBE_LOGI("TEST-ONLY fixture json_parse: LibgString shape invalid (%s)", g_fixture_json_shape_reason);
    return 0;
  }
  if (length != static_cast<std::int32_t>(kMatchRootJsonLength)) {
    std::snprintf(g_fixture_json_shape_reason, sizeof(g_fixture_json_shape_reason), "length-mismatch");
    return 0;
  }
  if (data == 0 || reinterpret_cast<const char *>(data)[0] != '{') {
    std::snprintf(g_fixture_json_shape_reason, sizeof(g_fixture_json_shape_reason), "data-not-json-object");
    return 0;
  }
  g_fixture_json_shape_ok = true;
  std::snprintf(g_fixture_json_shape_reason, sizeof(g_fixture_json_shape_reason), "ok");
  return g_fixture_root;}

std::uint64_t fixture_load_replay(std::uint64_t mgr, std::uint64_t root, std::uint64_t a2, std::uint64_t a3) {
  (void)root; (void)a2; (void)a3;
  // A sentinel written on ENTRY: bridge-check reads it back through the fixture
  // status, so "loadReplay was never called" is witnessed outside create_match.
  ++g_cm_load_calls;
  g_cm_load_sentinel = 1;
  store<std::uint32_t>(mgr, 0x2c, 0x5A5A5A5A);
  if (!g_fixture_load_ok) {
    // negative knob: the load silently leaves the world chain broken
    store<std::uint64_t>(mgr, kOffManagerWorld, 0);
    return 0;
  }
  // ERRATA 41 S3/S4: the load is what writes the ENGINE's own location into
  // world+0xb8 (the probe must not have to call 0x460db8 directly first).
  std::uint64_t world = 0;
  if (load<std::uint64_t>(mgr, kOffManagerWorld, &world) && world != 0) {
    store<std::uint64_t>(world, kOffWorldLocationSource, g_fixture_engine_location);
    // task-88 chain: world+0xc0 (registered entry), world+0xe0 -> player0 ->
    // +0x10 -> om {+0x08 data, +0x10 capacity, +0x14 count}.
    store<std::uint64_t>(world, 0xc0, g_fixture_engine_location);
    store<std::uint64_t>(world, 0xe0, reinterpret_cast<std::uint64_t>(&g_player0_block[0]));
    const std::uint64_t player0 = reinterpret_cast<std::uint64_t>(&g_player0_block[0]);
    store<std::uint64_t>(player0, 0x10, reinterpret_cast<std::uint64_t>(&g_om_block[0]));
    const std::uint64_t om = reinterpret_cast<std::uint64_t>(&g_om_block[0]);
    store<std::uint64_t>(om, 0x08, reinterpret_cast<std::uint64_t>(&g_om_data[0]));
    store<std::uint32_t>(om, 0x10, 10);
    store<std::uint32_t>(om, 0x14, g_fixture_object_count);
  }
  return 1;
}

const char *env_or(const char *name, const char *fallback) {
  const char *value = std::getenv(name);
  return value != nullptr && *value != '\0' ? value : fallback;
}

enum class QueueKnob { kValue, kUnmapped, kNullPointer };

struct QueueSpec {
  QueueKnob mode;
  std::int32_t value;
  const char *label;
};

QueueSpec queue_spec_from_env() {
  const char *text = std::getenv("CRPROBE_FIXTURE_QUEUE_COUNT");
  if (text == nullptr || *text == '\0') return {QueueKnob::kValue, 0, "0"};
  if (std::strcmp(text, "unmapped") == 0) return {QueueKnob::kUnmapped, 0, "unmapped"};
  if (std::strcmp(text, "null") == 0 || std::strcmp(text, "missing") == 0) {
    return {QueueKnob::kNullPointer, 0, "null-pointer"};
  }
  char *end = nullptr;
  const long parsed = std::strtol(text, &end, 10);
  if (end == text) return {QueueKnob::kValue, 0, "0"};
  if (parsed > 2147483647L) return {QueueKnob::kValue, 2147483647, "2147483647"};
  if (parsed < -2147483648L) return {QueueKnob::kValue, -2147483648L, "-2147483648"};
  return {QueueKnob::kValue, static_cast<std::int32_t>(parsed), text};
}

constexpr std::uint64_t kUnmappedAddress = 0x0000600000000000ull;

std::int32_t max_hp_for_slot(bool task42_profile, std::uint32_t slot, const char *break_knob) {
  std::int32_t base = task42_profile ? (kIsKingSlot[slot] ? kTask42KingHp : kTask42PrincessHp)
                                     : (kIsKingSlot[slot] ? kSyntheticKingHp : kSyntheticPrincessHp);
  // king <= princess while hp==maxHp still holds: only the rank rule can reject it
  if (std::strcmp(break_knob, "kingltprincess") == 0 && kIsKingSlot[slot]) base = 1000;
  // one princess disagrees with its own kind; still hp==maxHp and in range
  if (std::strcmp(break_knob, "samekind") == 0 && slot == 2) base = base + 7;
  return base;
}

// task-48 negative knobs that must be caught by the hp criteria (they keep the
// structure valid, so only the criteria can reject them).
std::int32_t hp_for_slot(std::uint32_t slot, std::int32_t max_hp, const char *break_knob) {
  if (std::strcmp(break_knob, "hpneqmax") == 0 && !kIsKingSlot[slot]) return max_hp - 1;
  return max_hp;
}

bool install() {
  const bool task42_profile = std::strcmp(env_or("CRPROBE_FIXTURE_PROFILE", "synthetic"), "task42") == 0;
  const char *break_knob = env_or("CRPROBE_FIXTURE_BREAK", "none");

  // vtables: the kind getter lives in the object vtable slot +0x10; the
  // component vtable carries engine_type 2 at +0x20; the container is NOT a
  // LogicGameObject (its getter returns garbage, and the encoder never calls it).
  g_tower_vtable[kOffVtableKindGetter / 8] = reinterpret_cast<std::uint64_t>(&fixture_kind_getter);
  g_container_vtable[kOffVtableKindGetter / 8] = reinterpret_cast<std::uint64_t>(&fixture_garbage_getter);
  store<std::uint32_t>(reinterpret_cast<std::uint64_t>(g_component_vtable), kOffVtableEngineType,
                       static_cast<std::uint32_t>(kEngineType));

  // step-7 fence source: the fixture exposes a plausible location pointer, so the
  // TEST-ONLY path can exercise the fenced call.
  g_fixture_location = reinterpret_cast<std::uint64_t>(g_location_block);
  g_fixture_engine_location = reinterpret_cast<std::uint64_t>(g_engine_location_block);
  // task-88: the create_match two-hop chain and the LibgString("location") key.
  g_ctx_a_singleton = reinterpret_cast<std::uint64_t>(&g_ctx_a_root[0]);
  store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_ctx_a_root), 0x20,
                       reinterpret_cast<std::uint64_t>(g_ctx_a_block));
  // §85.2: the default slot is NON-zero (a healthy client has a hook object
  // there, otherwise the client's own parser -> factory call path would fault).
  // The knob create_match_slot_null flips it to 0 below.
  store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_ctx_a_override_hook), 0,
                       reinterpret_cast<std::uint64_t>(&g_ctx_a_override_vtable[0]));
  g_ctx_a_override_vtable[0x48 / 8] = reinterpret_cast<std::uint64_t>(&fixture_override_hook_call);
  store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_ctx_a_block), 0xad8,
                       reinterpret_cast<std::uint64_t>(&g_ctx_a_override_hook[0]));
  store<std::uint32_t>(reinterpret_cast<std::uint64_t>(g_location_key), 0, 0x16);
  store<std::uint32_t>(reinterpret_cast<std::uint64_t>(g_location_key), 4,
                       static_cast<std::uint32_t>(std::strlen(g_location_key_text)));
  store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_location_key), 8,
                       reinterpret_cast<std::uint64_t>(&g_location_key_text[0]));
  (void)g_ctx_b_block;
  g_fixture_object_count = kTowerCount;
  store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_engine_location_block), 0,
                       reinterpret_cast<std::uint64_t>(&g_location_vtable[0]));
  store<std::int32_t>(reinterpret_cast<std::uint64_t>(g_engine_location_block), 0x40, g_fixture_location_id);
  store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_location_block), 0x40,
                       static_cast<std::uint64_t>(15000199));
  g_location_vtable[2] = reinterpret_cast<std::uint64_t>(&fixture_garbage_getter);
  store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_location_block), 0,
                       reinterpret_cast<std::uint64_t>(&g_location_vtable[0]));
  store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_world), kOffWorldLocationSource, g_fixture_location);
  // world chain: manager +0xa8 -> world -> +0x98 -> X -> +0x150 -> container Y,
  // tower array inline at Y+0xf0.
  const std::uint64_t manager = reinterpret_cast<std::uint64_t>(g_manager);
  store<std::uint64_t>(manager, kOffManagerWorld, reinterpret_cast<std::uint64_t>(g_world));
  // the fence reads the world class slot before letting step 7 run
  store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_world), 0,
                       reinterpret_cast<std::uint64_t>(&g_tower_vtable[0]));
  for (std::uint32_t candidate = 0; candidate < 5; ++candidate) {
    store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_world), kWorldEntryOffsets[candidate],
                         reinterpret_cast<std::uint64_t>(g_mid[candidate]));
    store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_mid[candidate]), kMidToContainerOffsets[candidate],
                         reinterpret_cast<std::uint64_t>(g_container));
  }
  store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_container), 0,
                       reinterpret_cast<std::uint64_t>(&g_container_vtable[0]));

  // the six tower pointers are INLINE at Y+0xf0 (task-42: no count/capacity and
  // no {begin,end,cap} triple -- the inline span is 0x28)
  for (std::uint32_t index = 0; index < kTowerCount; ++index) {
    store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_container), kOffTowerArray + index * 8,
                         reinterpret_cast<std::uint64_t>(g_objects[index]));
    g_object_vector[index] = reinterpret_cast<std::uint64_t>(g_objects[index]);
    for (std::uint32_t component = 0; component < kComponentsPerObject; ++component) {
      g_component_vector[index][component] = reinterpret_cast<std::uint64_t>(g_components[index][component]);
    }
  }
  store<std::uint64_t>(manager, 0xc58, reinterpret_cast<std::uint64_t>(&g_object_vector[0]));
  store<std::uint64_t>(manager, 0xc60, reinterpret_cast<std::uint64_t>(&g_object_vector[kTowerCount]));

  // queue
  const QueueSpec queue = queue_spec_from_env();
  if (queue.mode == QueueKnob::kNullPointer) {
    store<std::uint64_t>(manager, kOffManagerQueue, 0);
  } else if (queue.mode == QueueKnob::kUnmapped) {
    store<std::uint64_t>(manager, kOffManagerQueue, kUnmappedAddress);
  } else {
    store<std::uint64_t>(manager, kOffManagerQueue, reinterpret_cast<std::uint64_t>(g_queue));
    store<std::int32_t>(reinterpret_cast<std::uint64_t>(g_queue), 0x14, queue.value);
  }

  for (std::uint32_t index = 0; index < kTowerCount; ++index) {
    const std::uint64_t object = reinterpret_cast<std::uint64_t>(g_objects[index]);
    store<std::uint64_t>(object, 0, reinterpret_cast<std::uint64_t>(&g_tower_vtable[0]));
    store<std::int32_t>(object, kOffObjectNativeId, static_cast<std::int32_t>(5000000 + index));
    store<std::uint64_t>(object, kOffObjectComponents,
                         reinterpret_cast<std::uint64_t>(&g_component_vector[index][0]));
    store<std::uint32_t>(object, kOffObjectComponentsCap, kComponentsPerObject);
    store<std::uint32_t>(object, kOffObjectComponentsCount, kComponentsPerObject);
    store<std::int32_t>(object, kOffObjectClassDiscriminator, kIsKingSlot[index] ? 122 : 0);
    store<std::uint64_t>(object, kOffObjectDataGlobalId, reinterpret_cast<std::uint64_t>(g_logic_data[index]));
    store<std::int32_t>(object, kOffObjectOwner, kOwner[index]);
    store<std::int32_t>(object, kOffObjectX, kLayoutX[index]);
    store<std::int32_t>(object, kOffObjectY, kLayoutY[index]);
    store<std::int32_t>(object, kOffObjectCardId, -1);
    store<std::uint32_t>(reinterpret_cast<std::uint64_t>(g_logic_data[index]), 0x10,
                         static_cast<std::uint32_t>(1033194944 + index));
    for (std::uint32_t component = 0; component < kComponentsPerObject; ++component) {
      const std::uint64_t block = reinterpret_cast<std::uint64_t>(g_components[index][component]);
      store<std::uint64_t>(block, 0, reinterpret_cast<std::uint64_t>(&g_component_vtable[0]));
      // the engine compares the backlink against the owning object
      store<std::uint64_t>(block, kOffComponentBacklink, object);
      const bool hitpoints = component == kHitpointComponentSlot;
      const std::int32_t max_hp = max_hp_for_slot(task42_profile, index, break_knob);
      const std::int32_t hp = hp_for_slot(index, max_hp, break_knob);
      store<std::int32_t>(block, kOffComponentHp, hitpoints ? hp : 1);
      store<std::int32_t>(block, kOffComponentMaxHp, hitpoints ? max_hp : 1);
    }
  }

  // negative knobs (each must be caught by the entity validation)
  if (std::strcmp(break_knob, "backlink") == 0) {
    // slot 1's hitpoint component claims a different owner
    store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_components[1][kHitpointComponentSlot]),
                         kOffComponentBacklink, 0xDEADBEEFull);
  } else if (std::strcmp(break_knob, "engine_type") == 0) {
    // the hitpoint component reports the wrong engine type
    store<std::uint32_t>(reinterpret_cast<std::uint64_t>(g_component_vtable), kOffVtableEngineType, 7);
  } else if (std::strcmp(break_knob, "emptyslot") == 0) {
    store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_container), kOffTowerArray + 4 * 8, 0);
  } else if (std::strcmp(break_knob, "badptr") == 0) {
    store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_container), kOffTowerArray + 5 * 8,
                         kUnmappedAddress);
  } else if (std::strcmp(break_knob, "family") == 0) {
    // every object reports a non-LogicGameObject class family
    g_family_override = 9;
  } else if (std::strcmp(break_knob, "entryfallback") == 0) {
    // first candidate resolves to Y = 0; the second must be adopted
    store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_world), kWorldEntryOffsets[0], 0);
  } else if (std::strcmp(break_knob, "fence_null") == 0) {
    store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_world), kOffWorldLocationSource, 0);
  } else if (std::strcmp(break_knob, "fence_badptr") == 0) {
    store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_world), kOffWorldLocationSource, kUnmappedAddress);
  } else if (std::strcmp(break_knob, "fence_same") == 0) {
    store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_world), kOffWorldLocationSource,
                         reinterpret_cast<std::uint64_t>(g_world));
  } else if (std::strcmp(break_knob, "selfmatch_ctor") == 0) {
    g_fixture_ctor_ok = false;
  } else if (std::strcmp(break_knob, "selfmatch_load") == 0) {
    g_fixture_load_ok = false;
  } else if (std::strcmp(break_knob, "entrynone") == 0) {
    for (std::uint32_t candidate = 0; candidate < 5; ++candidate) {
      store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_world), kWorldEntryOffsets[candidate], 0);
    }
  }

  for (std::int32_t owner = 0; owner < 2; ++owner) {
    const std::uint64_t block = reinterpret_cast<std::uint64_t>(g_players[owner]);
    store<std::int32_t>(block, kOffPlayerElixirRaw, 60000);
    store<std::int32_t>(block, kOffPlayerCrownsRaw, 0);
    store<std::uint64_t>(block, kOffPlayerAccountId, static_cast<std::uint64_t>(owner) + 1);
  }
  g_tick_counter = 0;

  test_override_clear();
  test_overrides_arm(true);
  const char *field_kind = "field_offset";
  bool ok = true;
  // Only fixture-local names need overrides: every engine offset now comes from
  // the generated table (task-45). These keep the legacy task-26 names working.
  ok = test_override_set("kEntityTargetXFieldOffset", 0x84, field_kind, "G3-7") && ok;
  ok = test_override_set("kEntityTargetYFieldOffset", 0x88, field_kind, "G3-8") && ok;
  ok = test_override_set("kObjectComponentsFieldOffset", kOffObjectComponents, field_kind, "G3-10") && ok;
  ok = test_override_set("kObjectComponentCapacityFieldOffset", kOffObjectComponentsCap, field_kind, "G3-11") && ok;
  ok = test_override_set("kObjectComponentCountFieldOffset", kOffObjectComponentsCount, field_kind, "G3-12") && ok;
  ok = test_override_set("kComponentSlotFieldOffset", 0x0c, field_kind, "G3-13") && ok;
  ok = test_override_set("kComponentVectorElementOffset", 0, field_kind, "G3-10") && ok;
  ok = test_override_set("kPlayerElixirRawFieldOffset", kOffPlayerElixirRaw, field_kind, "G3") && ok;
  ok = test_override_set("kPlayerCrownsRawFieldOffset", kOffPlayerCrownsRaw, field_kind, "G3") && ok;
  ok = test_override_set("kPlayerAccountIdFieldOffset", kOffPlayerAccountId, field_kind, "G3") && ok;
  ok = test_override_set("kManagerPlayersFieldOffset", kOffPlayerBlockPointer, field_kind, "G3") && ok;
  ok = test_override_set("kManagerPlayerStride", sizeof(g_players[0]), field_kind, "G3") && ok;
  // task-52 TEST-ONLY stubs: make the form-B function anchors callable inside the
  // fixture (kind "function", targets in the probe image).
  const char *fn_kind = "function";
  ok = test_override_set("kGameStateContextAFactory", reinterpret_cast<std::uint64_t>(&fixture_ctx_a_factory), fn_kind, "G2") && ok;
  ok = test_override_set("kGameStateContextBFactory", reinterpret_cast<std::uint64_t>(&fixture_ctx_b_factory), fn_kind, "G2") && ok;
  ok = test_override_set("kGameStateManagerCtor", reinterpret_cast<std::uint64_t>(&fixture_manager_ctor), fn_kind, "G2") && ok;
  ok = test_override_set("kGameStateManagerSetup", reinterpret_cast<std::uint64_t>(&fixture_manager_setup), fn_kind, "G2") && ok;

  ok = test_override_set("kLocationTileMapEnsure", reinterpret_cast<std::uint64_t>(&fixture_tilemap_ensure), fn_kind, "G2") && ok;
  ok = test_override_set("kJsonParse", reinterpret_cast<std::uint64_t>(&fixture_json_parse), fn_kind, "G2") && ok;
  ok = test_override_set("kLoadReplay", reinterpret_cast<std::uint64_t>(&fixture_load_replay), fn_kind, "G2") && ok;
  ok = test_override_set("kWorldLocationSlotOffset", kOffWorldLocationSource, field_kind, "G2") && ok;
  ok = test_override_set("kLibgStringCtor", reinterpret_cast<std::uint64_t>(&fixture_libg_string), fn_kind, "G2") && ok;
  ok = test_override_set("kLocationGetOrCreate", reinterpret_cast<std::uint64_t>(&fixture_get_or_create), fn_kind, "G2") && ok;
  ok = test_override_set("kLocationLookup", reinterpret_cast<std::uint64_t>(&fixture_location_lookup), fn_kind, "G2") && ok;
  ok = test_override_set("kLocationIdFieldOffset", 0x40, field_kind, "G2") && ok;
  ok = test_override_set("kDirectWorldLoad", reinterpret_cast<std::uint64_t>(&fixture_direct_world_load), fn_kind, "G2") && ok;
  ok = test_override_set("kLocationKeyStringOffset", 0x4000, "constant", "G2") && ok;
  // task-88 TEST-ONLY: the create_match/step chain anchors. Data anchors are
  // ABSOLUTE addresses here (resolve_data_target honours the fixture status).
  ok = test_override_set("kGameStateContextAHolderOffset",
                         reinterpret_cast<std::uint64_t>(&g_ctx_a_singleton), "constant", "G2") && ok;
  ok = test_override_set("kBattleLocationKeyStringOffset",
                         reinterpret_cast<std::uint64_t>(&g_location_key[0]), "constant", "G2") && ok;
  ok = test_override_set("kLocationParserOffset", reinterpret_cast<std::uint64_t>(&fixture_location_parser),
                         fn_kind, "G2") && ok;
  ok = test_override_set("kLocationIntegerKeyFactoryOffset",
                         reinterpret_cast<std::uint64_t>(&fixture_integer_key_factory), fn_kind, "G2") && ok;
  ok = test_override_set("kGameStateStepEntryOffset", reinterpret_cast<std::uint64_t>(&fixture_game_state_step),
                         fn_kind, "G1") && ok;
  g_fixture_location_result = g_fixture_location;
  // task-88: what the location parser / integer-key factory hand back. They are
  // the ENGINE's own location block (so Ensure+Lookup can be exercised).
  g_fixture_parsed_location = g_fixture_engine_location;
  g_fixture_factory_location = g_fixture_engine_location;
  if (std::strcmp(break_knob, "parser_null") == 0) g_fixture_parsed_location = 0;
  if (std::strcmp(break_knob, "factory_null") == 0) g_fixture_factory_location = 0;
  if (std::strcmp(break_knob, "create_match_slot_null") == 0) {
    // §85.2 negative: *(ctxA+0xad8) == 0. By the byte the factory would run
    // `ldr x0,[x0,#0xad8]` -> x0 = 0 -> `ldr x8,[x0]` faults, so the probe must
    // refuse with factory_slot_null BEFORE any engine call.
    store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_ctx_a_block), 0xad8, 0);
  }
  if (std::strcmp(break_knob, "create_match_slot_nonzero") == 0) {
    // §85.2 positive: a non-zero slot must NOT be refused. The needle is
    // deliberately not a mapped block: the probe may only READ and report this
    // slot (dereferencing it would fault here and the probe would die loudly).
    store<std::uint64_t>(reinterpret_cast<std::uint64_t>(g_ctx_a_block), 0xad8, 0x0BADF00Dull);
  }
  if (std::strcmp(break_knob, "create_match_count") == 0) g_fixture_object_count = 5;
  if (std::strcmp(break_knob, "fence_null") == 0) g_fixture_location_result = 0;
  if (std::strcmp(break_knob, "fence_badptr") == 0) g_fixture_location_result = kUnmappedAddress;
  // task-59 fence negatives: each one isolates exactly ONE new criterion, so a
  // pass proves the fence is testing that property and not something else.
  if (std::strcmp(break_knob, "fence_unaligned") == 0) g_fixture_location_result = g_fixture_location + 1;
  if (std::strcmp(break_knob, "fence_codeptr") == 0) {
    // task-65: the fence checks 8-alignment BEFORE executability, and the
    // function's address alignment depends on link layout. Round up so this
    // negative isolates the "executable region" criterion (its whole point)
    // instead of accidentally tripping 'location-unaligned'.
    const std::uint64_t getter = reinterpret_cast<std::uint64_t>(&fixture_garbage_getter);
    g_fixture_location_result = (getter + 7u) & ~static_cast<std::uint64_t>(7u);
  }
  if (std::strcmp(break_knob, "fence_roptr") == 0) {
    g_fixture_location_result = reinterpret_cast<std::uint64_t>(&g_fixture_read_only_location);
  }
  if (std::strcmp(break_knob, "fence_same") == 0) {
    // task-59 fence negative: loc == world must be refused (relation not
    // self-consistent); the legacy relation flag is kept for continuity.
    g_fixture_relation_bad = true;
    g_fixture_location_result = reinterpret_cast<std::uint64_t>(g_world);
  }
  if (std::strcmp(break_knob, "loc_eng_zero") == 0) g_fixture_engine_location = 0;
  if (std::strcmp(break_knob, "id_mismatch") == 0) {
    g_fixture_location_id = 12345678;
    store<std::int32_t>(reinterpret_cast<std::uint64_t>(g_engine_location_block), 0x40, g_fixture_location_id);
  }
  if (std::strcmp(break_knob, "lookup_zero") == 0) g_fixture_lookup_ok = false;

  g_fixture_installed = ok;
  CRPROBE_LOGI("TEST-ONLY observe fixture installed (profile=%s break=%s overrides=%zu queue=%s)",
               task42_profile ? "task42" : "synthetic", break_knob, test_override_count(), queue.label);
  return ok;
}

}  // namespace

bool observe_fixture_enabled() {
  const char *flag = std::getenv("CRPROBE_OBSERVE_FIXTURE");
  const bool requested = flag != nullptr && flag[0] == '1';
  pthread_mutex_lock(&g_fixture_mutex);
  g_fixture_enabled = requested;
  pthread_mutex_unlock(&g_fixture_mutex);
  return requested;
}

bool observe_fixture_ensure() {
  if (!observe_fixture_enabled()) return false;
  pthread_mutex_lock(&g_fixture_mutex);
  const bool installed = g_fixture_installed ? true : install();
  pthread_mutex_unlock(&g_fixture_mutex);
  return installed;
}

bool observe_fixture_inputs(ObserveInputs *out) {
  if (out == nullptr) return false;
  // task-65: a live case builds the heap mock and hands the answer to the LIVE
  // path; the legacy fixture manager must not be used for it.
  if (observe_live_fixture_active()) {
    observe_live_fixture_ensure();
    return false;
  }
  if (!observe_fixture_ensure()) return false;
  std::memset(out, 0, sizeof(*out));
  out->manager = reinterpret_cast<std::uint64_t>(g_manager);
  // The entity face walks the world chain; the vector inputs stay 0 so the
  // legacy begin/end path is not selected.
  out->vector_begin = 0;
  out->vector_end = 0;
  out->tick_counter = reinterpret_cast<std::uint64_t>(&g_tick_counter);
  out->players_array = reinterpret_cast<std::uint64_t>(&g_players[0][0]);
  out->player_stride = sizeof(g_players[0]);
  out->generation = 1;
  out->state_epoch = 1;
  return true;
}

bool observe_fixture_status_json(char *out, std::size_t capacity) {
  if (out == nullptr || capacity < 64) return false;
  const QueueSpec queue = queue_spec_from_env();
  std::size_t used = 0;
  JsonWriter json(out, capacity, used);
  json.begin_object();
  json.field("ok", true);
  json.field("testOnly", true);
  json.field("enabled", observe_fixture_enabled());
  json.field("installed", g_fixture_installed);
  json.field("overridesArmed", test_overrides_armed());
  json.field("overrideCount", static_cast<long long>(test_override_count()));
  json.field("profile", env_or("CRPROBE_FIXTURE_PROFILE", "synthetic"));
  json.field("breakKnob", env_or("CRPROBE_FIXTURE_BREAK", "none"));
  json.field("readyImpact", "none: evidenceAvailable is forced false while overrides are armed");
  json.field("queueKnob", queue.label);
  // task-88: independent witnesses for the create_match/step negatives.
  char hex[32] = {};
  json.field("createMatchParserCalls", static_cast<unsigned long long>(g_cm_parser_calls));
  json.field("createMatchFactoryCalls", static_cast<unsigned long long>(g_cm_factory_calls));
  json.field("createMatchEnsureCalls", static_cast<unsigned long long>(g_cm_ensure_calls));
  json.field("createMatchLookupCalls", static_cast<unsigned long long>(g_cm_lookup_calls));
  json.field("createMatchCtorCalls", static_cast<unsigned long long>(g_cm_ctor_calls));
  json.field("createMatchSetupCalls", static_cast<unsigned long long>(g_cm_setup_calls));
  json.field("createMatchLoadCalls", static_cast<unsigned long long>(g_cm_load_calls));
  json.field("createMatchStepCalls", static_cast<unsigned long long>(g_cm_step_calls));
  json.field("createMatchCtxBCalls", static_cast<unsigned long long>(g_cm_ctxb_calls));
  // The aggregate witness for "the guard fired before ANY engine call": it counts
  // every engine entry point create_match/step can reach, including the ctxB
  // getter that the previous guard ran AFTER.
  json.field("createMatchEngineCalls",
             static_cast<unsigned long long>(g_cm_ctxb_calls + g_cm_parser_calls + g_cm_factory_calls +
                                             g_cm_ensure_calls + g_cm_lookup_calls + g_cm_ctor_calls +
                                             g_cm_setup_calls + g_cm_load_calls + g_cm_step_calls));
  // The fixture's OWN view of *(ctxA+0xad8): an independent witness that the
  // probe's reported slot is the value the fixture actually installed.
  std::uint64_t fixture_slot = 0;
  if (g_fixture_installed) {
    std::memcpy(&fixture_slot, reinterpret_cast<const void *>(reinterpret_cast<std::uint64_t>(g_ctx_a_block) + 0xad8),
                sizeof(fixture_slot));
  }
  std::snprintf(hex, sizeof(hex), "0x%llx", static_cast<unsigned long long>(fixture_slot));
  json.field("createMatchOverrideSlot", hex);
  json.field("createMatchOverrideSlotValue", static_cast<unsigned long long>(fixture_slot));
  json.field("createMatchLoadSentinel", g_cm_load_sentinel != 0);
  std::snprintf(hex, sizeof(hex), "0x%llx", static_cast<unsigned long long>(g_cm_last_manager));
  json.field("createMatchLastManager", hex);
  std::uint32_t manager_gate = 0;
  std::uint32_t manager_sentinel = 0;
  std::uint32_t manager_tick = 0;
  std::uint32_t manager_tick_mirror = 0;
  if (g_cm_last_manager != 0) {
    std::memcpy(&manager_gate, reinterpret_cast<const void *>(g_cm_last_manager + 0x24), sizeof(manager_gate));
    std::memcpy(&manager_sentinel, reinterpret_cast<const void *>(g_cm_last_manager + 0x2c), sizeof(manager_sentinel));
    std::memcpy(&manager_tick, reinterpret_cast<const void *>(g_cm_last_manager + 0x60), sizeof(manager_tick));
    std::memcpy(&manager_tick_mirror, reinterpret_cast<const void *>(g_cm_last_manager + 0x70),
                sizeof(manager_tick_mirror));
  }
  json.field("createMatchManagerGate24", static_cast<unsigned long long>(manager_gate));
  json.field("createMatchManagerSentinel2c", static_cast<unsigned long long>(manager_sentinel));
  json.field("createMatchManagerTick60", static_cast<unsigned long long>(manager_tick));
  json.field("createMatchManagerTick70", static_cast<unsigned long long>(manager_tick_mirror));
  json.field("queueKnobMode", queue.mode == QueueKnob::kValue ? "value"
                                           : (queue.mode == QueueKnob::kUnmapped ? "unmapped" : "null-pointer"));
  json.field("note", "TEST-ONLY fixture: validates the observe pipeline only; never engine data");
  json.end_object();
  if (!json.good()) {
    std::snprintf(out, capacity, "{\"ok\":false,\"error\":\"response-buffer-overflow\"}");
    return false;
  }
  return true;
}

}  // namespace crprobe
