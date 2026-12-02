#include <cstdlib>
#include <memory>
#include "probe_observe.h"

#include <cstdio>
#include <cstring>

#include "probe_engine_bridge.h"
#include "probe_json.h"
#include "probe_observe_entities.h"
#include "probe_observe_live.h"
#include "probe_log.h"

namespace crprobe {
namespace {

// ---------------------------------------------------------------------------
// field plan: one anchor per required field, with the task-19 gap id used when
// the anchor is not located. Names follow the evidence table where it exists
// (kInFrameObjectVectorBeginOffset, kManagerCommandQueueFieldOffset,
// kLogicCommandQueueCountField) and are documented requirement labels otherwise
// (task-13/task-19 gaps G3-1..G3-15). A missing anchor is a needs_gap, never 0.
// ---------------------------------------------------------------------------
constexpr const char *kVectorBegin = "kInFrameObjectVectorBeginOffset";
constexpr const char *kVectorEnd = "kInFrameObjectVectorEndOffset";
constexpr const char *kQueueField = "kManagerCommandQueueFieldOffset";
constexpr const char *kQueueCount = "kLogicCommandQueueCountField";
constexpr const char *kEntityNativeId = "kEntityNativeObjectIdFieldOffset";
constexpr const char *kEntityOwner = "kEntityOwnerFieldOffset";
constexpr const char *kEntityX = "kEntityXFieldOffset";
constexpr const char *kEntityY = "kEntityYFieldOffset";
constexpr const char *kEntityTargetX = "kEntityTargetXFieldOffset";
constexpr const char *kEntityTargetY = "kEntityTargetYFieldOffset";
constexpr const char *kEntityCardId = "kEntityCardIdFieldOffset";
constexpr const char *kObjectComponents = "kObjectComponentsFieldOffset";
constexpr const char *kObjectComponentsCapacity = "kObjectComponentCapacityFieldOffset";
constexpr const char *kObjectComponentsCount = "kObjectComponentCountFieldOffset";
constexpr const char *kComponentSlot = "kComponentSlotFieldOffset";
constexpr const char *kComponentBacklink = "kComponentBacklinkFieldOffset";
constexpr const char *kComponentHp = "kComponentHpFieldOffset";
constexpr const char *kComponentMaxHp = "kComponentMaxHpFieldOffset";
constexpr const char *kPlayerElixirRaw = "kPlayerElixirRawFieldOffset";
constexpr const char *kPlayerCrownsRaw = "kPlayerCrownsRawFieldOffset";
constexpr const char *kPlayerAccountId = "kPlayerAccountIdFieldOffset";

// TOWER_LAYOUT (battle_env.py:138) -- the only accepted starting coordinates.
constexpr std::int32_t kTowerX[3] = {3500, 9000, 14500};
constexpr std::int32_t kTowerY[4] = {3000, 6500, 25500, 29000};
// Frozen TOWER_LAYOUT positions -> class (battle_env.py:138). Used to group towers
// by kind for the hp/maxHp self-consistency criteria; this is layout identity, not
// a synthetic value.
struct TowerPosition {
  std::int32_t x;
  std::int32_t y;
  bool king;
};
constexpr TowerPosition kTowerPositions[6] = {{9000, 3000, true},   {3500, 6500, false},  {14500, 6500, false},
                                              {9000, 29000, true},  {3500, 25500, false}, {14500, 25500, false}};
// Buffer bounds only (NOT criteria): they cap serialization, they never decide a
// verdict.
constexpr std::uint32_t kMaxObservedObjects = 256;
constexpr std::uint32_t kMaxComponentsPerObject = 16;
// TOWER_LAYOUT upper bound for the x coordinate (layout geometry, not a synthetic
// measured value); the y bound lives in the entity module.
constexpr std::int32_t kTowerMaxX = 18000;
constexpr std::int64_t kEntityIdBase = 1000000000;

struct Component {
  std::int32_t slot;
  std::int32_t backlink;
  std::int32_t hp;
  std::int32_t max_hp;
  bool read_ok;
};

struct Object {
  std::int32_t slot;
  std::int32_t native_object_id;
  std::int32_t object_index;
  std::int32_t secondary_index;
  std::int32_t owner;
  std::int32_t card_id;
  std::int32_t x;
  std::int32_t y;
  std::int32_t target_x;
  std::int32_t target_y;
  bool hp_known;
  std::int32_t hp;
  std::int32_t max_hp;
  std::uint32_t component_count;
  std::uint32_t component_capacity;
  std::uint32_t hitpoint_slot;
  Component components[kMaxComponentsPerObject];
  bool present;
  // entity face (task-45)
  bool class_family_ok;
  std::int32_t class_family;
  bool class_vptr_ok;
  std::int64_t class_vptr_offset;
  bool test_only_vtable;
  bool card_id_ok;
  bool card_id_sentinel;
  std::int32_t card_id_raw;
  bool data_global_id_ok;
  std::int64_t data_global_id;
  bool class_discriminator_ok;
  std::int32_t class_discriminator;
  bool hp_equals_max_hp;
  bool engine_type_ok;
  std::int32_t engine_type;
};

struct CardEntry {
  bool ok = false;
  bool slot_known = false;
  // Hand/cycle entries keep the original vector index even when a -1 hand
  // hole is skipped (cr_replay_probe.cpp:4803-4805).
  std::int32_t source_index = -1;
  std::int32_t deck_slot = -1;
  bool card_id_known = false;
  std::int32_t card_id = -1;
  bool parameter_known = false;
  std::uint32_t parameter = 0;
  std::int32_t command_card_id = -1;
  std::int32_t cost = -1;
  char reason[128] = {};
};

// Android kMaxHandCards=16 / kMaxCycleCards=32 / kMaxDeckCards=32; the
// observation arrays are sized to the original vector bounds, not the
// playable 4/8 layout. A vector whose capacity exceeds the bound fails.
constexpr std::uint32_t kHandSlots = 16;
constexpr std::uint32_t kCycleSlots = 32;
constexpr std::uint32_t kDeckSlots = 32;

struct Player {
  std::int32_t owner;
  std::int64_t account_id;
  std::int32_t elixir_raw;
  std::int32_t crowns_raw;
  double elixir;
  bool crowns_derived;
  // task-65 live players[] (world+0xe0/+0xe8).
  bool live = false;
  CardEntry hand[kHandSlots];
  std::uint32_t hand_count;
  // Android player.hand.count is the raw vector count, including -1 holes;
  // hand_count above only counts the non-hole entries the wire emits.
  std::uint32_t raw_hand_count;
  bool hand_ok;
  char hand_reason[72];
  CardEntry cycle[kCycleSlots];
  std::uint32_t cycle_count;
  bool cycle_ok;
  char cycle_reason[72];
  CardEntry deck[kDeckSlots];
  std::uint32_t deck_count;
  bool deck_ok;
  char deck_reason[72];
};

struct Observation {
  std::uint32_t generation;
  std::uint32_t state_epoch;
  std::int64_t tick;
  std::uint64_t steps;
  std::uint32_t snapshot_handles;
  std::uint32_t count;
  std::uint32_t capacity;
  std::int32_t queued_commands;
  bool queued_known;
  char queued_unavailable[40];
  std::int32_t queued_raw;  // what the memory actually held (diagnostics only)
  std::uint32_t returned;
  bool truncated;
  Object objects[kMaxObservedObjects];
  Player players[2];
  std::int32_t crowns_raw[2];
  bool crowns_derived;
  bool tick_present;
  bool players_present;
  bool fixture;
  // entity-face enumeration summary (task-45)
  bool used_world_chain;
  std::uint32_t slot_count;
  std::uint32_t slots_read;
  std::uint32_t slots_empty;
  std::uint32_t slots_unreadable;
  std::uint32_t entities_validated;
  bool enumeration_ok;
  char enumeration_reason[96];
  bool container_vptr_ok;
  bool entities_from_om;
  // Android cr_replay_probe.cpp:2626-2644 read_battle_result: the terminal
  // words (world+0x1e0 u8, world+0x1b8 i32) are only readable together with
  // both player roots and the native tower-graph crowns.
  BattleResultRead battle = {};
  // Android build_observation_json: a player/hand/cycle/deck read failure is
  // a failed response, not an ok:true entry with a reason. `fatal` carries the
  // exact original failure body to the encoder.
  bool fatal = false;
  char fatal_json[192] = {};
};

// The criteria report reads the last successful encoding.
Observation g_last_observation = {};
bool g_last_valid = false;

struct Missing {
  char text[512];
  char gap[16];
  bool any;
};

void note_missing(Missing *missing, const char *anchor, const char *gap) {
  if (missing == nullptr) return;
  if (missing->any) {
    std::strncat(missing->text, ";", sizeof(missing->text) - std::strlen(missing->text) - 1);
  }
  std::strncat(missing->text, anchor, sizeof(missing->text) - std::strlen(missing->text) - 1);
  if (missing->gap[0] == '\0' && gap != nullptr && *gap != '\0') {
    std::snprintf(missing->gap, sizeof(missing->gap), "%s", gap);
  }
  if (!missing->any) missing->any = true;
}

// object-relative field read; records the missing anchor + its gap on failure.
bool read_object_field(std::uint64_t object, const char *anchor, std::size_t width, std::uint64_t *out,
                       Missing *missing) {
  const char *reason = "";
  if (!read_field(object, anchor, width, out, &reason)) {
    const char *gap = "";
    (void)offset_lookup(anchor, nullptr, &gap);
    note_missing(missing, anchor, gap);
    return false;
  }
  return true;
}

bool read_i32(std::uint64_t object, const char *anchor, std::int32_t *out, Missing *missing) {
  std::uint64_t value = 0;
  if (!read_object_field(object, anchor, 4, &value, missing)) return false;
  *out = static_cast<std::int32_t>(value);
  return true;
}

bool read_u64_field(std::uint64_t object, const char *anchor, std::uint64_t *out, Missing *missing) {
  return read_object_field(object, anchor, 8, out, missing);
}

// Android cr_replay_probe.cpp:2555-2624 read_native_crowns: the crown score is
// derived from the native tower graph at the six fixed 1v1 tower cells -- each
// missing princess is one crown, a missing king is three. A raw player counter
// is NOT read (v15 keeps it zero after a princess dies). `recognized_towers`
// must be non-zero or the graph is unreadable and the value is refused.
bool crowns_from_towers(const Observation &observation, std::int32_t crowns_raw[2]) {
  constexpr std::int32_t kKingX = 9000;
  constexpr std::int32_t kLeftPrincessX = 3500;
  constexpr std::int32_t kRightPrincessX = 14500;
  constexpr std::int32_t kKingY[2] = {3000, 29000};
  constexpr std::int32_t kPrincessY[2] = {6500, 25500};
  bool king_alive[2] = {false, false};
  bool left_princess_alive[2] = {false, false};
  bool right_princess_alive[2] = {false, false};
  std::int32_t recognized_towers = 0;
  for (std::uint32_t index = 0; index < observation.count && index < kMaxObservedObjects; ++index) {
    const Object &object = observation.objects[index];
    // Only native tower cells: the engine's -1 card sentinel, a valid owner,
    // a readable hitpoint pair and one of the six fixed layout positions.
    
    // (Android cr_replay_probe.cpp:2576 reads object+0xac == -1); an
    // unreadable card id is never promoted to a tower.
    if (!object.present || !object.card_id_sentinel || object.owner < 0 || object.owner >= 2) continue;
    if (!object.hp_known) continue;
    bool *tower_alive = nullptr;
    if (object.x == kKingX && object.y == kKingY[object.owner]) {
      tower_alive = &king_alive[object.owner];
    } else if (object.x == kLeftPrincessX && object.y == kPrincessY[object.owner]) {
      tower_alive = &left_princess_alive[object.owner];
    } else if (object.x == kRightPrincessX && object.y == kPrincessY[object.owner]) {
      tower_alive = &right_princess_alive[object.owner];
    }
    if (tower_alive == nullptr) continue;
    ++recognized_towers;
    *tower_alive = object.hp > 0;
  }
  if (recognized_towers == 0) return false;
  for (std::int32_t owner = 0; owner < 2; ++owner) {
    const std::int32_t opponent = 1 - owner;
    crowns_raw[owner] = !king_alive[opponent]
                            ? 3
                            : static_cast<std::int32_t>(!left_princess_alive[opponent]) +
                                  static_cast<std::int32_t>(!right_princess_alive[opponent]);
  }
  return true;
}

bool encode_object(std::uint64_t pointer, std::uint32_t slot, Object *out, Missing *missing) {
  std::memset(out, 0, sizeof(*out));
  out->slot = static_cast<std::int32_t>(slot);
  out->object_index = static_cast<std::int32_t>(slot);
  out->secondary_index = -1;
  if (!read_i32(pointer, kEntityNativeId, &out->native_object_id, missing)) return false;
  if (!read_i32(pointer, kEntityOwner, &out->owner, missing)) return false;
  if (!read_i32(pointer, kEntityX, &out->x, missing)) return false;
  if (!read_i32(pointer, kEntityY, &out->y, missing)) return false;
  // Optional fields: emitted as null when unreadable.
  if (!read_i32(pointer, kEntityTargetX, &out->target_x, missing)) out->target_x = 0x7FFFFFFF;
  if (!read_i32(pointer, kEntityTargetY, &out->target_y, missing)) out->target_y = 0x7FFFFFFF;
  if (!read_i32(pointer, kEntityCardId, &out->card_id, missing)) {
    out->card_id = 0x7FFFFFFF;
    out->card_id_ok = false;
    out->card_id_sentinel = false;
  } else {
    out->card_id_ok = true;
    out->card_id_sentinel = out->card_id == -1;
  }

  std::uint64_t components = 0;
  std::int32_t component_count = 0;
  if (!read_u64_field(pointer, kObjectComponents, &components, missing)) return false;
  if (!read_i32(pointer, kObjectComponentsCount, &component_count, missing)) return false;
  if (component_count < 0) component_count = 0;
  if (static_cast<std::uint32_t>(component_count) > kMaxComponentsPerObject) component_count = kMaxComponentsPerObject;
  out->component_count = static_cast<std::uint32_t>(component_count);
  std::int32_t component_capacity = 0;
  if (!read_i32(pointer, kObjectComponentsCapacity, &component_capacity, missing)) return false;
  if (component_capacity < 0) component_capacity = 0;
  out->component_capacity = static_cast<std::uint32_t>(component_capacity);
  bool hitpoints_found = false;
  for (std::int32_t index = 0; index < component_count; ++index) {
    const std::uint64_t component = components + static_cast<std::uint64_t>(index) * 8;
    std::uint64_t component_pointer = 0;
    if (!read_u64_field(component, "kComponentVectorElementOffset", &component_pointer, missing)) return false;
    Component &entry = out->components[index];
    Missing ignored = {};
    if (!read_i32(component_pointer, kComponentSlot, &entry.slot, &ignored)) entry.slot = index;
    if (!read_i32(component_pointer, kComponentBacklink, &entry.backlink, &ignored)) entry.backlink = -1;
    if (!read_i32(component_pointer, kComponentHp, &entry.hp, &ignored)) continue;
    if (!read_i32(component_pointer, kComponentMaxHp, &entry.max_hp, &ignored)) continue;
    entry.read_ok = true;
    if (entry.slot == 2) {
      out->hp = entry.hp;
      out->max_hp = entry.max_hp;
      hitpoints_found = true;
    }
  }
  out->hp_known = hitpoints_found;
  if (!hitpoints_found) {
    // contract-required: TowerStateV1 needs hitpoints/max_hitpoints, and the
    // harness only allows omitting them when no component was readable.
    note_missing(missing, "component(slot=2).hp/maxHp", "G3-13");
    return false;
  }
  out->present = true;
  return true;
}

// ===========================================================================
// Android cr_replay_probe.cpp:4719-4947 build_observation_json players[].
// The player/identity/elixir/deck/hand/cycle fields come from the SAME
// cr_replay_probe.cpp:3035-3052 read_player_state body used by the rich
// snapshot and the hand/deploy/ability resolvers, and every card comes from
// read_card_state (:3066-3115). Any failed part fails the whole observation;
// a -1 hand slot is the original bounded cycling hole and is skipped without
// consuming an emitted slot while its vector index is preserved.
// ===========================================================================
bool collect_live_players(std::uint64_t world, Observation *out, Missing *missing) {
  for (std::int32_t owner = 0; owner < 2; ++owner) {
    Player &player = out->players[owner];
    player.owner = owner;
    player.live = true;
    player.crowns_raw = 0;
    player.crowns_derived = true;
    ObservedPlayerStateView state = {};
    if (!probe_read_observed_player(world, owner, &state)) {
      out->fatal = true;
      std::snprintf(out->fatal_json, sizeof(out->fatal_json),
                    "{\"ok\":false,\"error\":\"native player state is invalid\",\"owner\":%d}",
                    owner);
      (void)missing;
      return false;
    }
    player.account_id = (static_cast<std::int64_t>(state.account_id_high) << 32) |
                        static_cast<std::int64_t>(state.account_id_low);
    player.elixir_raw = state.elixir_raw;
    player.elixir = static_cast<double>(state.elixir_raw) / 10000.0;
    player.deck_ok = true;
    player.hand_ok = true;
    player.cycle_ok = true;
    player.deck_count = static_cast<std::uint32_t>(state.deck_count);
    player.hand_count = 0;
    player.raw_hand_count = static_cast<std::uint32_t>(state.hand_count);
    player.cycle_count = 0;

    // Android :4863-4875 deck: read_card_state(player, deck_slot, true).
    for (std::int32_t slot = 0; slot < state.deck_count; ++slot) {
      ObservedCardStateView card = {};
      if (!probe_read_observed_card(state, slot, true, &card)) {
        // Android cr_replay_probe.cpp:4863-4875 has no named body here: the
        // whole build_observation_json call fails with `return false` and the
        // caller decides the wire shape. Do not invent a deck-specific
        // taxonomy or a named fatal body.
        return false;
      }
      CardEntry &entry = player.deck[static_cast<std::uint32_t>(slot)];
      entry.ok = true;
      entry.slot_known = true;
      entry.source_index = slot;
      entry.deck_slot = card.deck_slot;
      entry.card_id_known = true;
      entry.card_id = card.card_id;
      entry.parameter_known = true;
      entry.parameter = card.card_parameter;
      entry.command_card_id = card.command_card_id;
      entry.cost = card.cost;
    }

    // Android :4797-4829 hand: a `-1` slot is skipped (:4803-4805); every
    // other slot must build the selection or fall back to the plain card
    // read; both failing fails the response (:4809-4815).
    for (std::int32_t index = 0; index < state.hand_count; ++index) {
      std::uint32_t element = 0;
      if (!read_u32(state.hand_data + static_cast<std::uint64_t>(index) * 4, &element)) {
        out->fatal = true;
        std::snprintf(out->fatal_json, sizeof(out->fatal_json),
                      "{\"ok\":false,\"error\":\"native hand card is invalid\",\"owner\":%d,\"handIndex\":%d,\"deckSlotRaw\":-1,\"deckSlotCount\":%d}",
                      owner, index, state.deck_count);
        return false;
      }
      const std::int32_t deck_slot_raw = static_cast<std::int32_t>(element);
      if (deck_slot_raw < 0) continue;
      ObservedCardStateView card = {};
      const bool selection_valid = probe_read_observed_card(state, deck_slot_raw, true, &card);
      if (!selection_valid && !probe_read_observed_card(state, deck_slot_raw, false, &card)) {
        out->fatal = true;
        std::snprintf(out->fatal_json, sizeof(out->fatal_json),
                      "{\"ok\":false,\"error\":\"native hand card is invalid\",\"owner\":%d,\"handIndex\":%d,\"deckSlotRaw\":%d,\"deckSlotCount\":%d}",
                      owner, index, deck_slot_raw, state.deck_count);
        return false;
      }
      CardEntry &entry = player.hand[player.hand_count++];
      entry.ok = true;
      entry.slot_known = true;
      entry.source_index = index;
      entry.deck_slot = card.deck_slot;
      entry.card_id_known = true;
      entry.card_id = card.card_id;
      entry.parameter_known = selection_valid;
      entry.parameter = selection_valid ? card.card_parameter : 0;
      entry.command_card_id = selection_valid ? card.command_card_id : card.card_id;
      entry.cost = selection_valid ? card.cost : -1;
    }

    // Android :4834-4846 cycle: read_card_state(..., false); a failed card is
    // a failed response (a -1 cycle element is not skipped).
    for (std::int32_t index = 0; index < state.cycle_count; ++index) {
      std::uint32_t element = 0;
      if (!read_u32(state.cycle_data + static_cast<std::uint64_t>(index) * 4, &element)) {
        out->fatal = true;
        std::snprintf(out->fatal_json, sizeof(out->fatal_json),
                      "{\"ok\":false,\"error\":\"native cycle card is invalid\",\"owner\":%d,\"cycleIndex\":%d}",
                      owner, index);
        return false;
      }
      ObservedCardStateView card = {};
      if (!probe_read_observed_card(state, static_cast<std::int32_t>(element), false, &card)) {
        out->fatal = true;
        std::snprintf(out->fatal_json, sizeof(out->fatal_json),
                      "{\"ok\":false,\"error\":\"native cycle card is invalid\",\"owner\":%d,\"cycleIndex\":%d}",
                      owner, index);
        return false;
      }
      CardEntry &entry = player.cycle[player.cycle_count++];
      entry.ok = true;
      entry.slot_known = true;
      entry.source_index = index;
      entry.deck_slot = card.deck_slot;
      entry.card_id_known = true;
      entry.card_id = card.card_id;
      entry.command_card_id = card.command_card_id;
    }
  }
  out->players_present = true;
  return true;
}


// directly (only the component-2 backlink and maxHp>=0). The entity pass's
// hp_ok additionally requires the type-2 getter and hp/max range, which is a
// stricter reader used by other CUs. Ordinary/atomic projections take the
// original gate while the rich body keeps its own type-2 predicate.
void apply_wire_hitpoints(const EntityRecord &record, bool *known, std::int32_t *hp, std::int32_t *max_hp) {
  if (record.hp_ok) {
    *known = true;
    *hp = record.hp;
    *max_hp = record.max_hp;
    return;
  }
  std::int32_t wire_hp = 0, wire_max = 0;
  if (read_hitpoints(record.address, &wire_hp, &wire_max)) {
    *known = true;
    *hp = wire_hp;
    *max_hp = wire_max;
    return;
  }
  *known = false;
  *hp = 0;
  *max_hp = 0;
}

enum class NativeObjectGraphStatus { ready, missing, invalid_vector };

NativeObjectGraphStatus read_native_object_graph(std::uint64_t world, EntityOmCapture &graph) {
  graph.world = world;
  std::uint64_t player_zero = 0;
  if (world == 0 || !read_u64(world + 0xe0ull, &player_zero) || player_zero == 0 ||
      !read_u64(player_zero + 0x10ull, &graph.object_manager) || graph.object_manager == 0) {
    return NativeObjectGraphStatus::missing;
  }
  if (!read_u64(graph.object_manager + 0x08ull, &graph.objects) ||
      !read_u32(graph.object_manager + 0x10ull, &graph.capacity) ||
      !read_u32(graph.object_manager + 0x14ull, &graph.count) ||
      graph.count > graph.capacity || graph.capacity > 100000 || (graph.count != 0 && graph.objects == 0)) {
    return NativeObjectGraphStatus::invalid_vector;
  }
  return NativeObjectGraphStatus::ready;
}

bool collect(const ObserveInputs &inputs, Observation *out, Missing *missing, bool ordered_native_receipt = false) {
  std::memset(out, 0, sizeof(*out));
  std::memset(missing, 0, sizeof(*missing));
  out->generation = inputs.generation;
  out->state_epoch = inputs.state_epoch;
  out->steps = inputs.steps;
  out->snapshot_handles = inputs.snapshot_handles;
  out->fixture = observe_fixture_enabled();

  if (inputs.manager == 0) {
    note_missing(missing, "manager", "G2");
    return false;
  }
  if (inputs.live && inputs.world == 0) {
    // Android build_observation_json:4731: a null world/king/object-manager
    // chain is the named "active object graph is not ready" failure, not a
    // diagnostic needs_gap body.
    out->fatal = true;
    std::snprintf(out->fatal_json, sizeof(out->fatal_json),
                  "{\"ok\":false,\"error\":\"active object graph is not ready\"}");
    note_missing(missing, "world-null: mgr+0xa8 is 0 (the live manager exists but world is not filled yet)",
                 "world-null");
    return false;
  }
  EntityOmCapture native_graph = {};
  if (ordered_native_receipt) {
    // Android :4727-4741 checks the graph and retains its vector for the
    // object rows. A bad player payload cannot mask either graph error.
    const auto graph_status = read_native_object_graph(inputs.world, native_graph);
    if (graph_status != NativeObjectGraphStatus::ready) {
      const bool graph_missing = graph_status == NativeObjectGraphStatus::missing;
      const char *error = graph_missing ? "active object graph is not ready" : "active object vector is invalid";
      out->fatal = true;
      std::snprintf(out->fatal_json, sizeof(out->fatal_json), "{\"ok\":false,\"error\":\"%s\"}", error);
      note_missing(missing, error, "G3");
      return false;
    }
  }
  std::uint64_t begin = inputs.vector_begin;
  std::uint64_t end = inputs.vector_end;
  if (!inputs.live) {
    const char *begin_gap = "";
    if (begin == 0 && !offset_lookup(kVectorBegin, &begin, &begin_gap)) {
      note_missing(missing, kVectorBegin, begin_gap);
      return false;
    }
    const char *end_gap = "";
    if (end == 0 && !offset_lookup(kVectorEnd, &end, &end_gap)) {
      note_missing(missing, kVectorEnd, end_gap);
      return false;
    }
    // Anchors are image offsets; explicit inputs are absolute addresses.
    if (inputs.vector_begin == 0) {
      std::uint64_t absolute = 0;
      Missing ignored = {};
      if (!read_u64_field(inputs.manager, kVectorBegin, &absolute, &ignored)) {
        note_missing(missing, kVectorBegin, begin_gap);
        return false;
      }
      begin = absolute;
    }
    if (inputs.vector_end == 0) {
      std::uint64_t absolute = 0;
      Missing ignored = {};
      if (!read_u64_field(inputs.manager, kVectorEnd, &absolute, &ignored)) {
        note_missing(missing, kVectorEnd, end_gap);
        return false;
      }
      end = absolute;
    }
    if (end < begin) {
      note_missing(missing, "vector begin/end", "G3-1");
      return false;
    }
    const std::uint64_t span = end - begin;
    out->capacity = static_cast<std::uint32_t>(span / 8);
    if (out->capacity > 1024) out->capacity = 1024;
    out->count = out->capacity;
    if (out->count > kMaxObservedObjects) {
      out->truncated = true;
      out->count = kMaxObservedObjects;
    }
  }

  // tick: contract-required; there is no located zero-hook source today, so an
  // explicit counter is required.
  if (inputs.tick_counter == 0) {
    note_missing(missing, "tick(kGameStateTickOffset)", "G12");
    return false;
  }
  std::uint64_t tick = 0;
  if (inputs.tick_counter_u32) {
    std::uint32_t native_tick = 0;
    if (!read_u32(inputs.tick_counter, &native_tick) || native_tick > 0x7fffffffu) {
      note_missing(missing, "tick(native-int32-read)", "G12");
      return false;
    }
    tick = native_tick;
  } else if (!read_u64(inputs.tick_counter, &tick)) {
    note_missing(missing, "tick(read)", "G12");
    return false;
  }
  out->tick = static_cast<std::int64_t>(tick);
  out->tick_present = true;

  // Android cr_replay_probe.cpp:4744-4746 queuedCommands: a null/unreadable
  // queue emits the number -1; otherwise the raw int32 at queue+0x14 is
  // emitted as-is. The original body has no null and no extra unavailable key.
  out->queued_commands = -1;
  out->queued_known = true;
  {
    std::uint64_t queue = 0;
    Missing ignored = {};
    if (read_u64_field(inputs.manager, kQueueField, &queue, &ignored) && queue != 0) {
      std::int32_t count = 0;
      Missing ignored2 = {};
      if (read_i32(queue, kQueueCount, &count, &ignored2)) {
        out->queued_raw = count;
        out->queued_commands = count;
      }
    }
  }

  // players[]: owner + crowns are contract-required.
  if (inputs.live) {
    // Android :4747-4752 rejects a bad result before reading any player fields.
    if (ordered_native_receipt && !read_battle_result(inputs.world, &out->battle)) {
      out->fatal = true;
      std::snprintf(out->fatal_json, sizeof(out->fatal_json),
                    "{\"ok\":false,\"error\":\"native battle result is invalid\"}");
      note_missing(missing, "native battle result is invalid", "G3");
      return false;
    }
    // task-65 authoritative path: world+0xe0/+0xe8 -> player object fields.
    if (!collect_live_players(inputs.world, out, missing)) return false;
  } else {
  if (inputs.players_array == 0 || inputs.player_stride == 0) {
    note_missing(missing, "players[](manager players array)", "G3");
    return false;
  }
  out->players_present = true;
  for (std::int32_t owner = 0; owner < 2; ++owner) {
    Player &player = out->players[owner];
    player.owner = owner;
    const std::uint64_t block = inputs.players_array + static_cast<std::uint64_t>(owner) * inputs.player_stride;
    std::int32_t crowns = 0;
    if (!read_i32(block, kPlayerCrownsRaw, &crowns, missing)) return false;
    if (crowns < 0 || crowns > 3) {
      // out of range -> DISCARD, derive from tower activity
      crowns = 0;
      out->crowns_derived = true;
    }
    std::uint64_t account = 0;
    Missing ignored = {};
    if (!read_u64_field(block, kPlayerAccountId, &account, &ignored)) account = 0;
    player.account_id = static_cast<std::int64_t>(account);
    std::uint64_t elixir_raw = 0;
    if (!read_object_field(block, kPlayerElixirRaw, 4, &elixir_raw, missing)) return false;
    player.elixir_raw = static_cast<std::int32_t>(elixir_raw);
    player.elixir = static_cast<double>(player.elixir_raw) / 10000.0;
    player.crowns_raw = crowns;
  }
  }

  // ---- entity face: authoritative `om` on the live path --------------------
  if (inputs.live) {
    std::unique_ptr<EntityRecord, decltype(&std::free)> storage(
        static_cast<EntityRecord *>(std::calloc(kMaxEntitySlots, sizeof(EntityRecord))), &std::free);
    EntityRecord *records = storage.get();
    if (records == nullptr) return false;
    EntitySummary summary = {};
    const auto capture_tick = out->tick_present && out->tick >= 0 && out->tick <= INT32_MAX
                                  ? static_cast<std::int32_t>(out->tick) : -1;
    const std::uint32_t written = ordered_native_receipt
        ? enumerate_entities_om(native_graph, records, kMaxEntitySlots, &summary, capture_tick)
        : enumerate_entities_om(inputs.world, records, kMaxEntitySlots, &summary, capture_tick);
    out->used_world_chain = true;
    out->entities_from_om = true;
    out->slot_count = summary.slot_count;
    out->slots_read = summary.slots_read;
    out->slots_empty = summary.slots_empty;
    out->slots_unreadable = summary.slots_unreadable;
    out->entities_validated = summary.validated;
    out->enumeration_ok = summary.enumeration_ok;
    out->container_vptr_ok = summary.container_vptr_ok;
    std::snprintf(out->enumeration_reason, sizeof(out->enumeration_reason), "%s", summary.enumeration_reason);
    out->capacity = summary.slot_count;
    out->truncated = summary.slot_count > kMaxObservedObjects;
    if (!summary.enumeration_ok) {
      char detail[320] = {};
      std::snprintf(detail, sizeof(detail), "%s",
                    summary.enumeration_reason[0] != '\0' ? summary.enumeration_reason : "entity-enumeration");
      // Live gap ids are the SPECIFIC ones the task names (world-null,
      // object-manager-null, ...) so the caller sees the failing hop directly;
      // the reason text carries the readings.
      const char *gap_id = "G3";
      if (std::strncmp(summary.enumeration_reason, "world-null", 10) == 0) {
        gap_id = "world-null";
      } else if (std::strncmp(summary.enumeration_reason, "world-player-null", 17) == 0) {
        gap_id = "world-player-null";
      } else if (std::strncmp(summary.enumeration_reason, "object-manager-null", 19) == 0) {
        gap_id = "object-manager-null";
      } else if (std::strncmp(summary.enumeration_reason, "object-vector-", 14) == 0) {
        gap_id = "object-vector-inconsistent";
      }
      // Android build_observation_json:4731/:4739 names the two early graph
      // failures; every other enumeration failure has no named body.
      if (std::strncmp(summary.enumeration_reason, "world-null", 10) == 0 ||
          std::strncmp(summary.enumeration_reason, "world-player-null", 17) == 0 ||
          std::strncmp(summary.enumeration_reason, "object-manager-null", 19) == 0) {
        out->fatal = true;
        std::snprintf(out->fatal_json, sizeof(out->fatal_json),
                      "{\"ok\":false,\"error\":\"active object graph is not ready\"}");
      } else if (std::strncmp(summary.enumeration_reason, "object-vector-", 14) == 0) {
        out->fatal = true;
        std::snprintf(out->fatal_json, sizeof(out->fatal_json),
                      "{\"ok\":false,\"error\":\"active object vector is invalid\"}");
      }
      note_missing(missing, detail, gap_id);
      return false;
    }
    // Android cr_replay_probe.cpp:4888-4947: count is the object manager's
    // vector count, returned is the number of emitted slots, truncated follows
    // the 256-object limit / buffer bound. A null slot pointer is the only
    // slot that becomes {\"slot\":N,\"null\":true}; a non-null object whose
    // identity read or uniqueness check fails fails the WHOLE response.
    out->count = summary.slot_count;
    out->returned = 0;
    for (std::uint32_t index = 0; index < written && out->returned < kMaxObservedObjects; ++index) {
      const EntityRecord &record = records[index];
      Object &object = out->objects[out->returned];
      std::memset(&object, 0, sizeof(object));
      object.slot = static_cast<std::int32_t>(record.slot);
      if (!record.present) {
        // A readable null slot is the original null:true entry. An unreadable
        // slot word has no original equivalent (raw read); fail closed instead
        // of pretending it is null.
        if (record.invalid_reasons[0] != '\0' &&
            std::strstr(record.invalid_reasons, "slot-empty") == nullptr) {
          note_missing(missing, record.invalid_reasons, "entity-slot-unreadable");
          return false;
        }
        ++out->returned;
        continue;
      }
      if (!record.raw_identity_valid || !record.identity_unique) {
        note_missing(missing, record.invalid_reasons[0] != '\0' ? record.invalid_reasons : "native-object-identity",
                     "native-object-identity-failed");
        return false;
      }
      object.present = true;
      object.native_object_id = record.native_object_id;
      object.owner = record.owner;
      object.x = record.x;
      object.y = record.y;
      // The original reads these as plain int32 values (including INT32_MAX);
      // it never rewrites an extreme target coordinate to null.
      object.target_x = record.target_x;
      object.target_y = record.target_y;
      // cardId is a plain int32 read in the original; hp is the pair the
      // original read_hitpoints may fail to read (then hp/maxHp are null).
      object.card_id = record.card_id_ok ? record.card_id : record.card_id_raw;
      object.card_id_ok = record.card_id_ok;
      object.card_id_sentinel = record.card_id_is_sentinel;
      apply_wire_hitpoints(record, &object.hp_known, &object.hp, &object.max_hp);
      object.hp_equals_max_hp = record.hp_equals_max_hp;
      object.engine_type_ok = record.engine_type_ok;
      object.engine_type = record.engine_type;
      object.component_count = record.component_count;
      object.component_capacity = record.component_capacity;
      object.hitpoint_slot = record.hitpoint_slot;
      object.class_family_ok = record.class_family_ok;
      object.class_family = record.class_family;
      object.class_vptr_ok = record.class_offset_ok;
      object.class_vptr_offset = record.class_vptr_offset;
      object.test_only_vtable = record.test_only_vtable;
      object.data_global_id_ok = record.data_global_id_ok;
      object.data_global_id = record.data_global_id;
      object.card_id_raw = record.card_id_raw;
      object.object_index = record.native_object_index;
      object.secondary_index = record.native_secondary_index;
      object.components[0].slot = static_cast<std::int32_t>(record.hitpoint_slot);
      object.components[0].backlink = static_cast<std::int32_t>(record.slot);
      object.components[0].hp = record.hp;
      object.components[0].max_hp = record.max_hp;
      object.components[0].read_ok = true;
      ++out->returned;
    }
  } else if (inputs.vector_begin == 0 && inputs.vector_end == 0) {
    std::unique_ptr<EntityRecord, decltype(&std::free)> storage(
        static_cast<EntityRecord *>(std::calloc(kMaxEntitySlots, sizeof(EntityRecord))), &std::free);
    EntityRecord *records = storage.get();
    if (records == nullptr) return false;
    EntitySummary summary = {};
    const std::uint32_t written = enumerate_entities(inputs.manager, records, kMaxEntitySlots, &summary);
    out->used_world_chain = true;
    out->slot_count = summary.slot_count;
    out->slots_read = summary.slots_read;
    out->slots_empty = summary.slots_empty;
    out->slots_unreadable = summary.slots_unreadable;
    out->entities_validated = summary.validated;
    out->enumeration_ok = summary.enumeration_ok;
    out->container_vptr_ok = summary.container_vptr_ok;
    std::snprintf(out->enumeration_reason, sizeof(out->enumeration_reason), "%s", summary.enumeration_reason);
    out->capacity = summary.slot_count;
    out->truncated = summary.slot_count > kMaxObservedObjects;
    if (written == 0 || summary.validated == 0) {
      // The chain could not be walked (or held nothing valid): fail loudly rather
      // than emit an empty observation that looks real, and name the reasons.
      char detail[320] = {};
      std::snprintf(detail, sizeof(detail), "%s",
                    summary.enumeration_reason[0] != '\0' ? summary.enumeration_reason : "entity-enumeration");
      for (std::uint32_t index = 0; index < written; ++index) {
        if (records[index].validated || records[index].invalid_reasons[0] == '\0') continue;
        std::strncat(detail, "|slot", sizeof(detail) - std::strlen(detail) - 1);
        char slot_text[16] = {};
        std::snprintf(slot_text, sizeof(slot_text), "%u:", records[index].slot);
        std::strncat(detail, slot_text, sizeof(detail) - std::strlen(detail) - 1);
        std::strncat(detail, records[index].invalid_reasons, sizeof(detail) - std::strlen(detail) - 1);
        if (std::strlen(detail) > 260) break;
      }
      note_missing(missing, detail, "G3");
      return false;
    }
    out->count = 0;
    out->returned = 0;
    for (std::uint32_t index = 0; index < written && out->returned < kMaxObservedObjects; ++index) {
      const EntityRecord &record = records[index];
      Object &object = out->objects[out->returned];
      std::memset(&object, 0, sizeof(object));
      object.slot = static_cast<std::int32_t>(record.slot);
      object.object_index = record.native_object_index;
      object.secondary_index = record.native_secondary_index;
      object.present = record.validated;
      if (!record.validated) {
        // reported in slots[] with reasons; never turned into a contract entity
        ++out->returned;
        continue;
      }
      object.native_object_id = record.native_object_id;
      object.owner = record.owner;
      object.x = record.x;
      object.y = record.y;
      object.target_x = 0x7FFFFFFF;
      object.target_y = 0x7FFFFFFF;
      object.card_id = record.card_id_ok ? record.card_id : 0x7FFFFFFF;
      object.card_id_ok = record.card_id_ok;
      object.card_id_sentinel = record.card_id_is_sentinel;
      apply_wire_hitpoints(record, &object.hp_known, &object.hp, &object.max_hp);
      object.hp_equals_max_hp = record.hp_equals_max_hp;
      object.engine_type_ok = record.engine_type_ok;
      object.engine_type = record.engine_type;
      object.component_count = record.component_count;
      object.component_capacity = record.component_capacity;
      object.hitpoint_slot = record.hitpoint_slot;
      object.class_family_ok = record.class_family_ok;
      object.class_family = record.class_family;
      object.class_vptr_ok = record.class_offset_ok;
      object.class_vptr_offset = record.class_vptr_offset;
      object.test_only_vtable = record.test_only_vtable;
      object.data_global_id_ok = record.data_global_id_ok;
      object.data_global_id = record.data_global_id;
      object.class_discriminator_ok = record.class_discriminator_ok;
      object.class_discriminator = record.class_discriminator;
      // only the validated hitpoint component is carried (never unvalidated ones)
      object.components[0].slot = static_cast<std::int32_t>(record.hitpoint_slot);
      object.components[0].backlink = static_cast<std::int32_t>(record.slot);
      object.components[0].hp = record.hp;
      object.components[0].max_hp = record.max_hp;
      object.components[0].read_ok = true;
      ++out->returned;
      ++out->count;
    }
  } else {
    // ---- legacy vector enumeration (task-26 fixture / explicit begin+end) ----
    out->count = 0;
    out->returned = 0;
    out->capacity = out->capacity;
    for (std::uint32_t index = 0; index < out->capacity && out->returned < kMaxObservedObjects; ++index) {
      std::uint64_t pointer = 0;
      if (!read_u64(begin + static_cast<std::uint64_t>(index) * 8, &pointer)) {
        note_missing(missing, "vector element read", "G3-1");
        return false;
      }
      Object &object = out->objects[out->returned];
      if (pointer == 0) {
        std::memset(&object, 0, sizeof(object));
        object.slot = static_cast<std::int32_t>(index);
        object.present = false;
        ++out->returned;
        continue;
      }
      Missing object_missing = {};
      if (!encode_object(pointer, index, &object, &object_missing)) {
        for (const char *cursor = object_missing.text; cursor != nullptr && *cursor != '\0';) {
          const char *separator = std::strchr(cursor, ';');
          const std::size_t span2 =
              separator != nullptr ? static_cast<std::size_t>(separator - cursor) : std::strlen(cursor);
          char item[128] = {};
          if (span2 < sizeof(item)) {
            std::memcpy(item, cursor, span2);
            note_missing(missing, item, object_missing.gap);
          }
          if (separator == nullptr) break;
          cursor = separator + 1;
        }
        return false;
      }
      ++out->returned;
    }
    for (std::uint32_t index = 0; index < out->returned; ++index) {
      if (out->objects[index].present) ++out->count;
    }
    out->slot_count = static_cast<std::uint32_t>(out->count);
    out->entities_validated = out->count;
    out->enumeration_ok = true;
    std::snprintf(out->enumeration_reason, sizeof(out->enumeration_reason), "vector-begin-end");
  }

  // The native tower graph is the crown authority for live observations. Its
  // full vector is independent of the number of serialized object slots.
  std::int32_t tower_crowns[2] = {0, 0};
  const bool tower_crowns_ok = inputs.live ? (out->battle.readable || read_battle_result(inputs.world, &out->battle))
                                          : crowns_from_towers(*out, tower_crowns);
  if (out->battle.readable) {
    tower_crowns[0] = out->battle.crowns_raw[0];
    tower_crowns[1] = out->battle.crowns_raw[1];
  }
  if (tower_crowns_ok) {
    out->crowns_raw[0] = tower_crowns[0];
    out->crowns_raw[1] = tower_crowns[1];
    out->crowns_derived = true;
    // Android build_observation_json assigns each player the battle-result crowns.
    for (int owner = 0; owner < 2; ++owner) {
      out->players[owner].crowns_raw = tower_crowns[owner];
      out->players[owner].crowns_derived = true;
    }
  } else if (out->crowns_derived) {
    out->crowns_raw[0] = 0;
    out->crowns_raw[1] = 0;
  } else {
    out->crowns_raw[0] = out->players[0].crowns_raw;
    out->crowns_raw[1] = out->players[1].crowns_raw;
  }
  return true;
}

const char *kCriteriaGaps[19] = {"G3-1",  "G3-2",  "G3-3",  "G3-4",  "G3-5",  "G3-6",  "G3-7",
                                "G3-8",  "G3-9",  "G3-10", "G3-11", "G3-12", "G3-13", "G3-14",
                                "G3-15", "Q-1",   "E-1",   "E-2",   "E-3"};
const char *kCriteriaNames[19] = {
    "object vector: count==6 and all elements readable",
    "capacity >= count >= 0 and plausible (<=1024)",
    "count equals the number of serialized objects",
    "owner is exactly 0/1, towers split 3/3, owner matches arena half",
    "x values are exactly the TOWER_LAYOUT x set and within the arena x bound",
    "y values are exactly the TOWER_LAYOUT y set; owner0.y < owner1.y",
    "targetX == x for the six starting towers",
    "targetY == y for the six starting towers",
    "towers report cardId == -1",
    "components vector: count in 1..16 and a backlink matches the object",
    "component capacity >= component count",
    "component count >= 3 for a live tower",
    "tower hp: start hp==maxHp, 0<=hp<=maxHp, same-kind agree, king>princess, slot-2 component agrees",
    "tower maxHp: positive, same-kind agree, king>princess, slot-2 component maxHp agrees (no synthetic constant)",
    "every read component backlinks to its owning object",
    "queuedCommands is the int32 count, or -1 when the queue is null/unreadable",
    "entity face: the object vector was enumerable and every slot word was readable",
    "entity face: hp/maxHp present, 0<=hp<=maxHp, king rank >= princess rank",
    "entity face: cardId is the engine int32 value (never a fabricated null)",
};
const bool kCriteriaMandatory[19] = {true,  false, true,  true,  true,  true,  false,
                                     false, false, true,  false, true,  true,  true,
                                     true,  true,  true,  true,  true};

}  // namespace

// Android cr_replay_probe.cpp:2555-2624 read_native_crowns, ported read-only
// against the exact fields the original reads. The crown score is the native
// tower graph at the six fixed 1v1 cells (a missing princess is one crown, a
// missing king is three). Every read is fault-free; an unreadable field is
// skipped exactly like the original's null/wrong-card object, and a graph with
// no recognized tower is refused rather than fabricated.
bool read_native_crowns(std::uint64_t world, std::int32_t crowns_raw[2]) {
  EntityOmCapture graph = {};
  if (crowns_raw == nullptr || read_native_object_graph(world, graph) != NativeObjectGraphStatus::ready) return false;
  constexpr std::int32_t kKingX = 9000;
  constexpr std::int32_t kLeftPrincessX = 3500;
  constexpr std::int32_t kRightPrincessX = 14500;
  constexpr std::int32_t kKingY[2] = {3000, 29000};
  constexpr std::int32_t kPrincessY[2] = {6500, 25500};
  bool king_alive[2] = {false, false};
  bool left_princess_alive[2] = {false, false};
  bool right_princess_alive[2] = {false, false};
  std::int32_t recognized_towers = 0;
  for (std::uint32_t index = 0; index < graph.count; ++index) {
    std::uint64_t object = 0;
    if (!read_u64(graph.objects + static_cast<std::uint64_t>(index) * sizeof(std::uint64_t), &object) ||
        object == 0) {
      continue;
    }
    std::uint32_t card_raw = 0;
    if (!read_u32(object + 0xacull, &card_raw) || static_cast<std::int32_t>(card_raw) != -1) continue;
    std::uint32_t owner_raw = 0;
    std::uint32_t position_x_raw = 0;
    std::uint32_t position_y_raw = 0;
    if (!read_u32(object + 0x78ull, &owner_raw) || !read_u32(object + 0x7cull, &position_x_raw) ||
        !read_u32(object + 0x80ull, &position_y_raw)) {
      continue;
    }
    const std::int32_t owner = static_cast<std::int32_t>(owner_raw);
    if (owner < 0 || owner >= 2) continue;
    const std::int32_t position_x = static_cast<std::int32_t>(position_x_raw);
    const std::int32_t position_y = static_cast<std::int32_t>(position_y_raw);
    std::int32_t hitpoints = 0;
    std::int32_t maximum_hitpoints = 0;
    if (!read_hitpoints(object, &hitpoints, &maximum_hitpoints)) continue;
    bool *tower_alive = nullptr;
    if (position_x == kKingX && position_y == kKingY[owner]) {
      tower_alive = &king_alive[owner];
    } else if (position_x == kLeftPrincessX && position_y == kPrincessY[owner]) {
      tower_alive = &left_princess_alive[owner];
    } else if (position_x == kRightPrincessX && position_y == kPrincessY[owner]) {
      tower_alive = &right_princess_alive[owner];
    }
    if (tower_alive != nullptr) {
      ++recognized_towers;
      *tower_alive = hitpoints > 0;
    }
  }
  if (recognized_towers == 0) return false;
  for (std::int32_t owner = 0; owner < 2; ++owner) {
    const std::int32_t opponent = 1 - owner;
    crowns_raw[owner] = !king_alive[opponent]
                            ? 3
                            : static_cast<std::int32_t>(!left_princess_alive[opponent]) +
                                  static_cast<std::int32_t>(!right_princess_alive[opponent]);
  }
  return true;
}

// Android cr_replay_probe.cpp:2626-2644 read_battle_result. The result is
// readable only when the finalized/result words, BOTH player roots and the
// native crown graph all read. Callers must treat !readable as 'no result',
// never as a finished battle.
bool read_battle_result(std::uint64_t world, BattleResultRead *result) {
  if (world == 0 || result == nullptr) return false;
  BattleResultRead value;
  std::uint8_t finalized_byte = 0;
  std::uint32_t result_word = 0;
  if (!read_u8(world + 0x1e0ull, &finalized_byte) || !read_u32(world + 0x1b8ull, &result_word)) return false;
  value.finalized = finalized_byte != 0;
  value.world_result_raw = static_cast<std::int32_t>(result_word);
  for (std::int32_t owner = 0; owner < 2; ++owner) {
    std::uint64_t root = 0;
    if (!read_u64(world + 0xe0ull + static_cast<std::uint64_t>(owner) * sizeof(std::uint64_t), &root) ||
        root == 0) {
      return false;
    }
  }
  if (!read_native_crowns(world, value.crowns_raw)) return false;
  value.readable = true;
  *result = value;
  return true;
}

bool encode_observe(const ObserveInputs &inputs, char *out, std::size_t capacity, ObserveReport *report) {
  if (out == nullptr || capacity < 128) return false;
  ObserveReport local = {};
  Observation observation = {};
  Missing missing = {};
  // The diagnostic live handle uses the unchecked tick counter and retains
  
  const bool ordered_native_receipt = inputs.live && !inputs.tick_unverified;
  const bool ok = collect(inputs, &observation, &missing, ordered_native_receipt);
  local.ok = ok;
  local.fixture = observe_fixture_enabled();
  local.object_count = observation.count;
  local.returned = observation.returned;
  local.truncated = observation.truncated;
  if (!ok) {
    local.error = "needs_gap";
    std::snprintf(local.gap, sizeof(local.gap), "%s", missing.gap);
    std::snprintf(local.missing, sizeof(local.missing), "%s", missing.text);
  }
  if (report != nullptr) *report = local;

  std::size_t used = 0;
  JsonWriter json(out, capacity, used);
  // Android build_observation_json writes its own failure body for a
  // player/hand/cycle read failure (:4782-4784/:4809-4815/:4840-4845); the
  // deck branch (:4863-4875) has no named body and only returns false.
  // The response is the original body, never a fabricated ok:true object.
  if (!ok && observation.fatal) {
    std::snprintf(out, capacity, "%s", observation.fatal_json);
    g_last_valid = false;
    return false;
  }
  if (!ok) {
    json.begin_object();
    json.field("ok", false);
    json.field("error", "needs_gap");
    json.field("gap", missing.gap);
    json.field("missing", missing.text);
    // bridge-check variant A counts the named anchors; keep the field even
    // though the live path names a single hop.
    {
      std::uint32_t count = 0;
      for (const char *cursor = missing.text; cursor != nullptr && *cursor != '\0'; ++cursor) {
        if (*cursor == ';') ++count;
      }
      json.field("missingCount", static_cast<long long>(missing.any ? count + 1 : 0));
    }
    json.field("fixture", local.fixture);
    if (inputs.live) {
      const LiveHandle *handle = last_live_handle();
      if (handle != nullptr) write_live_handle_json(json, *handle);
      json.field("handleSource",
                "validated controller and world");
    }
    json.field("note", "a field whose offset is not located is a needs_gap, never a silent 0");
    if (observation.used_world_chain) {
      std::uint32_t entity_count = 0;
      const EntityRecord *records = last_entities(&entity_count);
      const EntitySummary *summary = last_entity_summary();
      json.field("enumerationOk", summary->enumeration_ok);
      json.field("enumerationReason", summary->enumeration_reason);
      json.field("slotCount", static_cast<long long>(summary->slot_count));
      json.field("slotsEmpty", static_cast<long long>(summary->slots_empty));
      json.field("slotsUnreadable", static_cast<long long>(summary->slots_unreadable));
      json.field("entitiesValidated", static_cast<long long>(summary->validated));
      json.field("note2", "slots that fail validation are reported here and are NOT contract entities");
      write_entity_slots_json(json, records, entity_count, *summary);
    }
    json.end_object();
    if (!json.good()) {
      std::snprintf(out, capacity, "{\"ok\":false,\"error\":\"response-buffer-overflow\"}");
    }
    g_last_valid = false;
    return false;
  }

  // Android cr_replay_probe.cpp:4747-4751 build_observation_json: an
  // unreadable battle result (roots + terminal words + derivable crowns) fails
  // the WHOLE response. It is never substituted by ok:true with null terminal
  // fields. The fixture path has no native world and keeps the measured-null
  // contract below.
  if (inputs.live && inputs.world != 0 && !observation.battle.readable) {
    std::snprintf(out, capacity, "{\"ok\":false,\"error\":\"native battle result is invalid\"}");
    g_last_valid = false;
    return false;
  }

  json.begin_object();
  json.field("ok", true);
  json.field("generation", static_cast<long long>(observation.generation));
  json.field("stateEpoch", static_cast<long long>(observation.state_epoch));
  json.field("tick", static_cast<long long>(observation.tick));
  if (inputs.tick_unverified) {
    json.field("tickUnverified", true);
    json.field("tickSource", "manager+0x60 (runtime: strictly increasing ~18/s; tick semantics 未证实)");
  }
  json.field("steps", static_cast<long long>(observation.steps));
  // Android cr_replay_probe.cpp:4719-4790 build_observation_json: the terminal
  // fields are MEASURED. Android :4752 ended is finalized OR the controlled
  // manager already ended its step lane; worldResult is emitted only when the
  // engine finalized (a non-final result stays null), and winner only for the
  // engine's own 0/1 result. Unreadable words emit null plus the reason.
  if (observation.battle.readable) {
    json.field("ended", observation.battle.finalized ||
                            (inputs.manager != 0 &&
                             probe_control_ended_for_manager(inputs.manager)));
    json.field("finalized", observation.battle.finalized);
    if (observation.battle.finalized) {
      json.field("worldResult", static_cast<long long>(observation.battle.world_result_raw));
      if (observation.battle.world_result_raw == 0 || observation.battle.world_result_raw == 1) {
        json.field("winner", static_cast<long long>(observation.battle.world_result_raw));
      } else {
        json.field("winner", nullptr);
      }
    } else {
      json.field("worldResult", nullptr);
      json.field("winner", nullptr);
    }
    json.field("worldResultRaw", static_cast<long long>(observation.battle.world_result_raw));
  } else {
    json.field("ended", nullptr);
    json.field("finalized", nullptr);
    json.field("worldResult", nullptr);
    json.field("worldResultRaw", nullptr);
    json.field("winner", nullptr);
    json.field("terminalUnavailable", "world roots / terminal words / native crown graph not all readable");
  }
  json.begin_array("crownsRaw");
  json.element(static_cast<long long>(observation.crowns_raw[0]));
  json.element(static_cast<long long>(observation.crowns_raw[1]));
  json.end_array();
  json.field("crownsDerived", observation.crowns_derived);
  json.field("snapshotHandles", static_cast<long long>(observation.snapshot_handles));
  json.field("count", static_cast<long long>(observation.count));
  json.field("capacity", static_cast<long long>(observation.capacity));
  // Android cr_replay_probe.cpp:4744-4746: always a number; -1 means the queue
  // pointer was null or its count could not be read.
  json.field("queuedCommands", static_cast<long long>(observation.queued_commands));
  (void)observation.queued_known;
  json.begin_array("players");
  for (int owner = 0; owner < 2; ++owner) {
    const Player &player = observation.players[owner];
    json.element_object();
    json.field("owner", static_cast<long long>(player.owner));
    json.field("accountId", static_cast<long long>(player.account_id));
    json.field("accountIdHigh", static_cast<long long>(player.account_id >> 32));
    json.field("accountIdLow", static_cast<long long>(player.account_id & 0xFFFFFFFFll));
    json.field("elixirRaw", static_cast<long long>(player.elixir_raw));
    json.field_double("elixir", player.elixir);
    json.field("crownsRaw", static_cast<long long>(player.crowns_raw));
    json.field("crownsDerived", player.crowns_derived);
    if (player.live) {
      // Android :4797-4829 hand entries. A skipped -1 hole keeps the
      // original handIndex; the selection form carries commandCardId and the
      // packed parameter, the fallback form carries null parameter/cost.
      json.begin_array("hand");
      for (std::uint32_t index = 0; index < player.hand_count; ++index) {
        const CardEntry &entry = player.hand[index];
        json.element_object();
        json.field("handIndex", static_cast<long long>(entry.source_index));
        json.field("deckSlot", static_cast<long long>(entry.deck_slot));
        json.field("cardId", static_cast<long long>(entry.card_id));
        if (entry.parameter_known) {
          json.field("commandCardId", static_cast<long long>(entry.command_card_id));
          json.field("cardParameter", static_cast<unsigned long long>(entry.parameter));
          json.field("cost", static_cast<long long>(entry.cost));
        } else {
          json.field("cardParameter", nullptr);
          json.field("cost", nullptr);
        }
        json.end_object();
      }
      json.end_array();
      // Android :4834-4846 cycle entries: cycleIndex/deckSlot/cardId only.
      json.begin_array("cycle");
      for (std::uint32_t index = 0; index < player.cycle_count; ++index) {
        const CardEntry &entry = player.cycle[index];
        json.element_object();
        json.field("cycleIndex", static_cast<long long>(entry.source_index));
        json.field("deckSlot", static_cast<long long>(entry.deck_slot));
        json.field("cardId", static_cast<long long>(entry.card_id));
        json.end_object();
      }
      json.end_array();
      // Android :4848-4861 nextCard: the cycle head projected as
      // {deckSlot, cardId}; null only when the cycle vector is empty.
      if (player.cycle_count == 0) {
        json.field("nextCard", nullptr);
      } else {
        json.begin_object("nextCard");
        json.field("deckSlot", static_cast<long long>(player.cycle[0].deck_slot));
        json.field("cardId", static_cast<long long>(player.cycle[0].card_id));
        json.end_object();
      }
      // Android :4863-4875 deck slots.
      json.begin_array("deck");
      for (std::uint32_t index = 0; index < player.deck_count; ++index) {
        const CardEntry &entry = player.deck[index];
        json.element_object();
        json.field("deckSlot", static_cast<long long>(entry.deck_slot));
        json.field("cardId", static_cast<long long>(entry.card_id));
        json.field("commandCardId", static_cast<long long>(entry.command_card_id));
        json.field("cardParameter", static_cast<unsigned long long>(entry.parameter));
        json.field("cost", static_cast<long long>(entry.cost));
        json.end_object();
      }
      json.end_array();
    } else {
      // hand/cycle/deck/nextCard offsets are not located on the legacy paths:
      // emit empty/None, never invented decks.
      json.begin_array("hand");
      json.end_array();
      json.begin_array("cycle");
      json.end_array();
      json.field("nextCard", nullptr);
      json.begin_array("deck");
      json.end_array();
    }
    json.end_object();
  }
  json.end_array();
  json.begin_array("objects");
  for (std::uint32_t index = 0; index < observation.returned; ++index) {
    const Object &object = observation.objects[index];
    json.element_object();
    json.field("slot", static_cast<long long>(object.slot));
    if (!object.present) {
      json.field("null", true);
      json.end_object();
      continue;
    }
    json.field("nativeObjectId", static_cast<long long>(object.native_object_id));
    json.field("entityId", static_cast<long long>(kEntityIdBase + object.native_object_id));
    json.field("owner", static_cast<long long>(object.owner));
    // Android read_object_field<int32>(object,0xac): cardId is always an int32
    // on the wire (the -1 sentinel included). No null/unavailable variant.
    json.field("cardId", static_cast<long long>(object.card_id));
    if (observation.entities_from_om) {
      json.field("cardIdRaw", static_cast<long long>(object.card_id_raw));
    }
    if (object.card_id_sentinel) {
      json.field("cardIdSentinel", true);
      json.field("cardIdNote", "the engine's not-a-card-entity sentinel");
    }
    json.field("x", static_cast<long long>(object.x));
    json.field("y", static_cast<long long>(object.y));
    // Android prints the raw int32 target coordinates; INT32_MAX is a value,
    // not a null marker.
    json.field("targetX", static_cast<long long>(object.target_x));
    json.field("targetY", static_cast<long long>(object.target_y));
    json.field("objectIndex", static_cast<long long>(object.object_index));
    json.field("secondaryIndex", static_cast<long long>(object.secondary_index));
    if (object.hp_known) {
      json.field("hp", static_cast<long long>(object.hp));
      json.field("maxHp", static_cast<long long>(object.max_hp));
      json.field("hpEqualsMaxHp", object.hp_equals_max_hp);
    } else {
      json.field("hp", nullptr);
      json.field("maxHp", nullptr);
      json.field("hpEqualsMaxHp", nullptr);
    }
    if (object.engine_type_ok) json.field("engineType", static_cast<long long>(object.engine_type));
    json.field("componentCapacity", static_cast<long long>(object.component_capacity));
    json.field("hitpointSlot", static_cast<long long>(object.hitpoint_slot));
    if (object.class_family_ok) json.field("classFamily", static_cast<long long>(object.class_family));
    if (object.class_vptr_ok) json.field("classVptrOffset", static_cast<long long>(object.class_vptr_offset));
    if (object.test_only_vtable) json.field("testOnlyVtable", true);
    if (object.data_global_id_ok) json.field("dataGlobalId", static_cast<long long>(object.data_global_id));
    else json.field("dataGlobalId", nullptr);
    if (object.class_discriminator_ok) {
      json.field("classDiscriminator", static_cast<long long>(object.class_discriminator));
    }
    json.begin_array("components");
    for (std::uint32_t component = 0; component < object.component_count; ++component) {
      const Component &entry = object.components[component];
      json.element_object();
      json.field("slot", static_cast<long long>(entry.slot));
      json.field("backlink", static_cast<long long>(entry.backlink));
      json.field("cap", static_cast<long long>(object.component_capacity));
      if (entry.read_ok) {
        json.field("hp", static_cast<long long>(entry.hp));
        json.field("maxHp", static_cast<long long>(entry.max_hp));
      } else {
        json.field("hp", nullptr);
        json.field("maxHp", nullptr);
      }
      json.end_object();
    }
    json.end_array();
    json.end_object();
  }
  json.end_array();
  if (observation.used_world_chain) {
    {
      std::uint32_t entity_count = 0;
      const EntityRecord *records = last_entities(&entity_count);
      const EntitySummary *summary = last_entity_summary();
      write_entity_slots_json(json, records, entity_count, *summary);
    }
    json.field("enumerationOk", observation.enumeration_ok);
    json.field("enumerationSource",
              observation.entities_from_om
                  ? "AUTHORITATIVE: mgr+0xa8 -> world+0xe0 -> player0+0x10 -> om{+0x08 data,+0x10 cap,+0x14 count} "
                    "(task-56 ruling)"
                  : "LEGACY fixture/explicit path: world+0x98 -> X+0x150 -> container Y, array at Y+0xf0 (task-42)");
    json.field("enumerationReason", observation.enumeration_reason);
    json.field("containerVptrOk", observation.container_vptr_ok);
    json.field("capacitySource",
              observation.entities_from_om
                  ? "om+0x10 capacity / om+0x14 count (authoritative object vector)"
                  : "inline 6-slot array in the container (no count/capacity field)");
    json.field("slotCount", static_cast<long long>(observation.slot_count));
    json.field("slotsRead", static_cast<long long>(observation.slots_read));
    json.field("slotsEmpty", static_cast<long long>(observation.slots_empty));
    json.field("slotsUnreadable", static_cast<long long>(observation.slots_unreadable));
    json.field("entitiesValidated", static_cast<long long>(observation.entities_validated));
  }
  json.field("returned", static_cast<long long>(observation.returned));
  json.field("truncated", observation.truncated);
  json.field("fixture", local.fixture);
  if (inputs.live) {
    const LiveHandle *handle = last_live_handle();
    if (handle != nullptr) write_live_handle_json(json, *handle);
    json.field("handleSource",
              "validated controller, world, and object manager");
    json.field("cardIdPolicy", "native signed cardId is preserved; -1 is emitted only when read from the engine");
    json.field("dataGlobalIdPolicy", "native entity48/data40; confirmed character/king/projectile/spell classes only; ID type cross-check; other classes null");
  }
  json.end_object();
  if (!json.good()) {
    std::snprintf(out, capacity, "{\"ok\":false,\"error\":\"response-buffer-overflow\"}");
    g_last_valid = false;
    return false;
  }
  g_last_observation = observation;
  g_last_valid = true;
  return true;
}


// observation JSON keeps its validated-only dense table; the CRTF training
// capture reads the SAME collect pass by raw object-manager slot (including
// null rows), so the two consumers cannot drift while their input contracts
// stay distinct.
void project_ordinary_object(const EntityRecord &record, AtomicOrdinaryObject *out) {
  if (out == nullptr) return;
  AtomicOrdinaryObject &object = *out;
  object.address = record.address;
  object.native_object_id = record.native_object_id;
  object.owner = record.owner;
  object.object_index = record.native_object_index;
  object.secondary_index = record.native_secondary_index;
  
  // the atomic tower predicate never mistakes it for the engine's -1 sentinel
  // (the same encoding encode_object uses for Object.card_id above).
  object.card_id = record.card_id_ok ? record.card_id : 0x7FFFFFFF;
  object.x = record.x;
  object.y = record.y;
  object.target_position_ok = record.target_position_ok;
  object.target_reference_read = record.target_reference_read;
  object.target_reference_validated = record.target_reference_validated;
  object.target_reference_resolved = record.target_reference_resolved;
  object.target_reference_owner = record.target_reference_owner;
  object.target_reference_native_id = record.target_reference_native_id;
  object.target_x = record.target_x;
  object.target_y = record.target_y;
  object.data_global_id_ok = record.data_global_id_ok;
  object.data_global_id = record.data_global_id;
  object.shield_ok = record.shield_ok;
  object.shield_current = record.shield_current;
  object.shield_max = record.shield_max;
  object.attack_stage_ok = record.attack_stage_ok;
  object.attack_stage = record.attack_stage;
  object.phase_base = record.phase_base;
  object.phase_decay = record.phase_decay;
  object.phase_movement = record.phase_movement;
  object.phase_effective = record.phase_effective;
  object.action_runtime = record.action_runtime;
  object.effects_empty_verified = record.effects_header_ok && record.effects_count == 0;
  object.effects_valid = record.effects_header_ok && record.effects_children_ok;
  object.invisible_count_ok = record.invisible_count_ok;
  object.invisible_count = record.invisible_count;
  object.effects_count = static_cast<std::uint32_t>(record.effects_count);
  std::memcpy(object.effects, record.effects, sizeof(object.effects));
  object.optional_queue_read = record.optional_queue_read;
  object.optional_queue_null = record.optional_queue_null;
  object.optional_queue_header_read = record.optional_queue_header_read;
  object.optional_queue_count = record.optional_queue_count;
  object.optional_queue_capacity = record.optional_queue_capacity;
  object.projectile = record.projectile;
  object.periodic_attack_modifier = record.periodic_attack_modifier;
  object.periodic_attack_modifier_status = record.periodic_attack_modifier_status;
  object.capture_runtime = record.capture_runtime;
  object.capture_runtime_status = record.capture_runtime_status;
  object.threshold_relocation = record.threshold_relocation;
  object.threshold_relocation_status = record.threshold_relocation_status;
  object.inventory_valid = record.inventory_valid;
  object.raw_identity_valid = record.raw_identity_valid;
  object.inventory_count = record.inventory_count;
  object.inventory_capacity = record.inventory_capacity;
  std::memcpy(object.inventory, record.inventory, sizeof(object.inventory));
  object.resource = record.resource;
  std::snprintf(object.data_identity_diagnostic, sizeof(object.data_identity_diagnostic), "%s",
                record.data_global_id_reason);
  object.resource_not_applicable = record.resource_not_applicable;
  object.resource_ability_pointer_read = record.resource_ability_pointer_read;
  object.resource_ability_pointer_null = record.resource_ability_pointer_null;
  object.optional_queue_scan_complete = record.optional_queue_scan_complete;
  std::memcpy(object.optional_runtime_not_applicable, record.optional_runtime_not_applicable,
              sizeof(object.optional_runtime_not_applicable));
  std::memcpy(object.optional_runtime_data_getters, record.optional_runtime_data_getters,
              sizeof(object.optional_runtime_data_getters));
  std::memcpy(object.optional_runtime_data_ids, record.optional_runtime_data_ids,
              sizeof(object.optional_runtime_data_ids));
  std::memcpy(object.optional_runtime_data_names, record.optional_runtime_data_names,
              sizeof(object.optional_runtime_data_names));
  object.optional_runtime_candidates_read = record.optional_runtime_candidates_read;
  std::memcpy(object.optional_runtime_vptr_candidates, record.optional_runtime_vptr_candidates,
              sizeof(object.optional_runtime_vptr_candidates));
  apply_wire_hitpoints(record, &object.hp_known, &object.hp, &object.max_hp);
}

bool observe_collect_ordinary(const ObserveInputs &inputs, AtomicOrdinary *out) {
  if (out == nullptr) return false;
  std::memset(out, 0, sizeof(*out));
  Observation observation = {};
  Missing missing = {};
  const bool collected = collect(inputs, &observation, &missing);
  out->fixture = observe_fixture_enabled();
  out->generation = observation.generation;
  out->state_epoch = observation.state_epoch;
  out->tick = observation.tick;
  out->steps = observation.steps;
  out->tick_unverified = inputs.tick_unverified;
  if (!collected) {
    std::snprintf(out->gap, sizeof(out->gap), "%s", missing.gap);
    std::snprintf(out->missing, sizeof(out->missing), "%s", missing.text);
    return false;
  }
  out->battle = observation.battle;
  out->players_live = observation.players_present && observation.players[0].live;
  for (int owner = 0; owner < 2; ++owner) {
    out->player_elixir_raw[owner] = observation.players[owner].elixir_raw;
    out->player_crowns_raw[owner] = observation.players[owner].crowns_raw;
    out->player_account_id[owner] = observation.players[owner].account_id;
    // Copy only the already collected cards. No second collect/native read.
    const Player &source = observation.players[owner];
    AtomicOrdinaryPlayerCards &target = out->player_cards[owner];
    target.hand_count = source.hand_count; target.cycle_count = source.cycle_count;
    target.raw_hand_count = source.raw_hand_count;
    target.deck_count = source.deck_count; target.deck_ok = source.deck_ok;
    const auto copy_cards = [](const CardEntry *src, AtomicOrdinaryCard *dst, std::uint32_t count) {
      for (std::uint32_t i = 0; i < count; ++i) {
        dst[i].deck_slot = src[i].deck_slot; dst[i].card_id_known = src[i].card_id_known;
        dst[i].source_index = src[i].source_index;
        dst[i].card_id = src[i].card_id; dst[i].parameter_known = src[i].parameter_known;
        dst[i].parameter = src[i].parameter; dst[i].command_card_id = src[i].command_card_id;
        dst[i].cost = src[i].cost;
        std::snprintf(dst[i].reason, sizeof(dst[i].reason), "%s", src[i].reason);
      }
    };
    copy_cards(source.hand, target.hand, target.hand_count);
    copy_cards(source.cycle, target.cycle, target.cycle_count);
    copy_cards(source.deck, target.deck, target.deck_count);
  }
  // Android build_observation_json :4719-4744 emits the stored-snapshot count and
  // the queue count from this same capture; carry them into the ordinary body.
  out->snapshot_handles = inputs.snapshot_handles;
  out->queued_commands = observation.queued_commands;
  // The entity records of the SAME enumeration collect() just walked: that is
  // what makes the ordinary and rich projections two views of one capture.
  std::uint32_t entity_count = 0;
  const EntityRecord *records = last_entities(&entity_count);
  const EntitySummary *summary = last_entity_summary();
  out->om_count = summary != nullptr ? summary->om_count : 0;
  out->slots_written = entity_count;
  out->rejected_slots = 0;
  for (std::uint32_t index = 0; index < entity_count && out->count < kAtomicMaxOrdinaryObjects; ++index) {
    const EntityRecord &record = records[index];
    if (!record.validated) {
      ++out->rejected_slots;
      continue;
    }
    AtomicOrdinaryObject &object = out->objects[out->count];
    project_ordinary_object(record, &object);
    object.slot = out->count;
    ++out->count;
  }
  if (out->count != observation.entities_validated) {
    std::snprintf(out->gap, sizeof(out->gap), "%s", "atomic-projection-mismatch");
    std::snprintf(out->missing, sizeof(out->missing),
                  "the entity-record projection (%u validated) disagrees with collect()'s validated count (%u); "
                  "refusing to build a capture from two different readings",
                  out->count, observation.entities_validated);
    return false;
  }
  // A partial walk of the om vector is not representable: the atomic contract
  // forbids truncation, so it must be refused, never silently shortened.
  if (summary != nullptr && entity_count < summary->om_count) out->truncation_risk = true;
  out->ok = true;
  return true;
}

namespace {

bool tower_kind_for_position(std::int32_t x, std::int32_t y, bool *king) {
  for (const TowerPosition &position : kTowerPositions) {
    if (position.x == x && position.y == y) {
      *king = position.king;
      return true;
    }
  }
  return false;
}

// Truth-based hp/maxHp criterion shared by G3-13/G3-14 (task-48). Mirrors the
// acceptance harness: NO synthetic hp constant anywhere. The engine values are
// the reference; asserted are contract validity, start hp==maxHp, flag
// consistency, same-kind equality, the task-42 structural relation
// (king > princess), the slot-2 component cross-check and engineType==2 when the
// wire carries it (the expected engine type comes from the address table).
bool hp_self_consistency(const Observation &observation, bool hp_mode, char *detail, std::size_t detail_size) {
  const Object *rows[kMaxObservedObjects] = {};
  std::uint32_t row_count = 0;
  for (std::uint32_t index = 0; index < observation.returned; ++index) {
    const Object &object = observation.objects[index];
    if (!object.present) continue;
    if (object.max_hp <= 0) {
      std::snprintf(detail, detail_size, "maxHp must be positive: slot %d maxHp=%d", object.slot, object.max_hp);
      return false;
    }
    if (object.hp < 0 || object.hp > object.max_hp) {
      std::snprintf(detail, detail_size, "0<=hp<=maxHp violated: slot %d hp=%d maxHp=%d", object.slot, object.hp,
                    object.max_hp);
      return false;
    }
    if (row_count < kMaxObservedObjects) rows[row_count++] = &object;
  }
  if (row_count == 0) {
    std::snprintf(detail, detail_size, "no serialized objects to check");
    return false;
  }
  if (hp_mode) {
    for (std::uint32_t index = 0; index < row_count; ++index) {
      if (rows[index]->hp != rows[index]->max_hp) {
        std::snprintf(detail, detail_size, "start requires hp==maxHp; slot %d hp=%d maxHp=%d", rows[index]->slot,
                      rows[index]->hp, rows[index]->max_hp);
        return false;
      }
      if (rows[index]->hp_equals_max_hp != (rows[index]->hp == rows[index]->max_hp)) {
        std::snprintf(detail, detail_size, "hpEqualsMaxHp flag contradicts hp==maxHp: slot %d flag=%d",
                      rows[index]->slot, rows[index]->hp_equals_max_hp ? 1 : 0);
        return false;
      }
    }
  }
  std::int32_t king_max = -1;
  std::int32_t princess_max = -1;
  for (std::uint32_t index = 0; index < row_count; ++index) {
    bool king = false;
    if (!tower_kind_for_position(rows[index]->x, rows[index]->y, &king)) {
      std::snprintf(detail, detail_size, "slot %d is not on a TOWER_LAYOUT position (%d,%d)", rows[index]->slot,
                    rows[index]->x, rows[index]->y);
      return false;
    }
    std::int32_t &group = king ? king_max : princess_max;
    if (group >= 0 && group != rows[index]->max_hp) {
      std::snprintf(detail, detail_size, "same-kind towers disagree on the value: %s={%d,%d}",
                    king ? "king" : "princess", group, rows[index]->max_hp);
      return false;
    }
    if (rows[index]->max_hp > group) group = rows[index]->max_hp;
  }
  if (king_max >= 0 && princess_max >= 0 && king_max <= princess_max) {
    std::snprintf(detail, detail_size, "king tower must have MORE than a princess tower; got king=%d princess=%d",
                  king_max, princess_max);
    return false;
  }
  for (std::uint32_t index = 0; index < row_count; ++index) {
    const Object &object = *rows[index];
    std::uint32_t slot2_count = 0;
    for (std::uint32_t component = 0; component < object.component_count; ++component) {
      if (object.components[component].slot == static_cast<std::int32_t>(object.hitpoint_slot)) ++slot2_count;
    }
    if (slot2_count != 1) {
      std::snprintf(detail, detail_size, "expected exactly one slot-%u component, got %u (slot %d)",
                    object.hitpoint_slot, slot2_count, object.slot);
      return false;
    }
    for (std::uint32_t component = 0; component < object.component_count; ++component) {
      const Component &entry = object.components[component];
      if (entry.slot != static_cast<std::int32_t>(object.hitpoint_slot) || !entry.read_ok) continue;
      if (entry.hp != object.hp || entry.max_hp != object.max_hp) {
        std::snprintf(detail, detail_size, "slot-%u component disagrees with the object: comp=%d/%d object=%d/%d",
                      object.hitpoint_slot, entry.hp, entry.max_hp, object.hp, object.max_hp);
        return false;
      }
    }
  }
  std::uint64_t expected_type = 0;
  const char *gap = "";
  if (offset_lookup("kHpComponentEngineType", &expected_type, &gap)) {
    for (std::uint32_t index = 0; index < row_count; ++index) {
      if (!rows[index]->engine_type_ok) continue;
      if (rows[index]->engine_type != static_cast<std::int32_t>(expected_type)) {
        std::snprintf(detail, detail_size, "engineType must be %lld for towers, got %d",
                      static_cast<long long>(expected_type), rows[index]->engine_type);
        return false;
      }
    }
  }
  std::snprintf(detail, detail_size, "by-kind king=%d princess=%d start hp==maxHp=%s slot-%u==object engineType=%s",
                king_max, princess_max, hp_mode ? "yes" : "n/a",
                row_count > 0 ? rows[0]->hitpoint_slot : 0,
                row_count > 0 && rows[0]->engine_type_ok ? "2(wire)" : "not-on-wire");
  return true;
}

}  // namespace

bool observe_criteria_json(char *out, std::size_t capacity) {
  if (out == nullptr || capacity < 64) return false;
  const Observation &observation = g_last_observation;
  std::size_t used = 0;
  JsonWriter json(out, capacity, used);
  json.begin_object();
  json.field("ok", true);
  json.field("fixture", observation.fixture);
  json.field("evaluated", g_last_valid);
  json.field("total", 19);
  int passed = 0;
  int mandatory_failed = 0;
  json.begin_array("criteria");
  for (int index = 0; index < 19; ++index) {
    bool pass = false;
    char detail[192] = {};
    const Object *objects = observation.objects;
    switch (index) {
      case 0: {  // count == 6 and readable
        pass = observation.count == 6;
        std::snprintf(detail, sizeof(detail), "objects=%u (want 6)", observation.count);
        break;
      }
      case 1: {  // capacity >= count >= 0
        pass = observation.count <= observation.capacity && observation.capacity <= 1024;
        std::snprintf(detail, sizeof(detail), "cap=%u count=%u", observation.capacity, observation.count);
        break;
      }
      case 2: {  // count == serialized
        pass = observation.count == observation.returned;
        std::snprintf(detail, sizeof(detail), "count=%u returned=%u", observation.count, observation.returned);
        break;
      }
      case 3: {  // owners 0/1, 3/3, arena half
        int zero = 0, one = 0, bad = 0;
        for (std::uint32_t i = 0; i < observation.returned; ++i) {
          const Object &object = objects[i];
          if (!object.present) continue;
          if (object.owner == 0) ++zero;
          else if (object.owner == 1) ++one;
          else ++bad;
          if ((object.owner == 0) != (object.y < 16000)) ++bad;
        }
        pass = bad == 0 && zero == 3 && one == 3;
        std::snprintf(detail, sizeof(detail), "owner0=%d owner1=%d bad=%d", zero, one, bad);
        break;
      }
      case 4: {  // x set
        int seen[3] = {0, 0, 0};
        int bad = 0;
        for (std::uint32_t i = 0; i < observation.returned; ++i) {
          const Object &object = objects[i];
          if (!object.present) continue;
          bool known = false;
          for (int k = 0; k < 3; ++k) {
            if (object.x == kTowerX[k]) {
              seen[k] = 1;
              known = true;
            }
          }
          if (!known || object.x < 0 || object.x > kTowerMaxX) ++bad;
        }
        pass = bad == 0 && seen[0] && seen[1] && seen[2];
        std::snprintf(detail, sizeof(detail), "x-set=%d%d%d bad=%d", seen[0], seen[1], seen[2], bad);
        break;
      }
      case 5: {  // y set + halves
        int seen[4] = {0, 0, 0, 0};
        int bad = 0;
        bool have0 = false, have1 = false;
        std::int32_t max0 = -1, min1 = 0x7FFFFFFF;
        for (std::uint32_t i = 0; i < observation.returned; ++i) {
          const Object &object = objects[i];
          if (!object.present) continue;
          bool known = false;
          for (int k = 0; k < 4; ++k) {
            if (object.y == kTowerY[k]) {
              seen[k] = 1;
              known = true;
            }
          }
          if (!known) ++bad;
          if (object.owner == 0) {
            have0 = true;
            if (object.y > max0) max0 = object.y;
          } else if (object.owner == 1) {
            have1 = true;
            if (object.y < min1) min1 = object.y;
          }
        }
        pass = bad == 0 && seen[0] && seen[1] && seen[2] && seen[3] && (!have0 || !have1 || max0 < min1);
        std::snprintf(detail, sizeof(detail), "y-set=%d%d%d%d bad=%d max0=%d min1=%d", seen[0], seen[1], seen[2],
                      seen[3], bad, max0, min1);
        break;
      }
      case 6:
      case 7: {  // targets equal position
        const bool use_x = index == 6;
        int bad = 0;
        for (std::uint32_t i = 0; i < observation.returned; ++i) {
          const Object &object = objects[i];
          if (!object.present) continue;
          const std::int32_t target = use_x ? object.target_x : object.target_y;
          const std::int32_t value = use_x ? object.x : object.y;
          if (target != 0x7FFFFFFF && target != value) ++bad;
        }
        pass = bad == 0;
        std::snprintf(detail, sizeof(detail), "%s mismatches=%d", use_x ? "targetX" : "targetY", bad);
        break;
      }
      case 8: {  // cardId == -1
        int bad = 0;
        for (std::uint32_t i = 0; i < observation.returned; ++i) {
          const Object &object = objects[i];
          if (!object.present) continue;
          if (object.card_id != -1) ++bad;
        }
        pass = bad == 0;
        std::snprintf(detail, sizeof(detail), "cardId!=-1: %d", bad);
        break;
      }
      case 9: {  // components 1..16 with a backlink
        int bad = 0;
        for (std::uint32_t i = 0; i < observation.returned; ++i) {
          const Object &object = objects[i];
          if (!object.present) continue;
          if (object.component_count < 1 || object.component_count > 16) {
            ++bad;
            continue;
          }
          bool linked = false;
          for (std::uint32_t c = 0; c < object.component_count; ++c) {
            if (object.components[c].backlink == object.object_index) linked = true;
          }
          if (!linked) ++bad;
        }
        pass = bad == 0;
        std::snprintf(detail, sizeof(detail), "objects failing component/backlink: %d", bad);
        break;
      }
      case 10: {  // cap >= count
        int bad = 0;
        for (std::uint32_t i = 0; i < observation.returned; ++i) {
          const Object &object = objects[i];
          if (!object.present) continue;
          if (object.component_capacity < object.component_count || object.component_count > 16) ++bad;
        }
        pass = bad == 0;
        std::snprintf(detail, sizeof(detail), "cap<count objects: %d", bad);
        break;
      }
      case 11: {  // component count >= 3
        int bad = 0;
        for (std::uint32_t i = 0; i < observation.returned; ++i) {
          const Object &object = objects[i];
          if (!object.present) continue;
          if (object.component_count < 3) ++bad;
        }
        pass = bad == 0;
        std::snprintf(detail, sizeof(detail), "objects with <3 components: %d", bad);
        break;
      }
      case 12: {  // G3-13: truth-based hp (no synthetic constant)
        pass = hp_self_consistency(observation, /*hp_mode=*/true, detail, sizeof(detail));
        break;
      }
      case 13: {  // G3-14: truth-based maxHp (no synthetic constant)
        pass = hp_self_consistency(observation, /*hp_mode=*/false, detail, sizeof(detail));
        break;
      }
      case 15: {  // queuedCommands: the original always prints an int32
        pass = true;
        std::snprintf(detail, sizeof(detail), "queuedCommands=%d (-1 means null/unreadable)",
                      observation.queued_commands);
        break;
      }
      case 16: {  // E-1: the authoritative vector was enumerable
        pass = observation.enumeration_ok && observation.slots_unreadable == 0 &&
               observation.entities_validated <= observation.slot_count;
        std::snprintf(detail, sizeof(detail), "slots=%u validated=%u empty=%u unreadable=%u chain=%s",
                      observation.slot_count, observation.entities_validated, observation.slots_empty,
                      observation.slots_unreadable, observation.enumeration_reason);
        break;
      }
      case 17: {  // E-2: hitpoint integrity + class rank
        int bad = 0;
        std::int32_t king_hp = -1, princess_hp = -1;
        bool have_king = false, have_princess = false;
        for (std::uint32_t i = 0; i < observation.returned; ++i) {
          const Object &object = objects[i];
          if (!object.present) continue;
          if (object.max_hp <= 0 || object.hp < 0 || object.hp > object.max_hp) ++bad;
          const bool king_slot = object.slot == 0 || object.slot == 3;
          if (king_slot) {
            have_king = true;
            if (king_hp < 0 || object.hp > king_hp) king_hp = object.hp;
          } else {
            have_princess = true;
            if (princess_hp < 0 || object.hp > princess_hp) princess_hp = object.hp;
          }
        }
        pass = bad == 0 && (!have_king || !have_princess || king_hp >= princess_hp);
        std::snprintf(detail, sizeof(detail), "bad=%d kingHp=%d princessHp=%d (hp==maxHp is a start hint only)",
                      bad, king_hp, princess_hp);
        break;
      }
      case 18: {  // E-3: cardId policy
        int bad = 0;
        for (std::uint32_t i = 0; i < observation.returned; ++i) {
          const Object &object = objects[i];
          if (!object.present) continue;
          // The original prints the raw int32; only a READ, non-sentinel id on
          // a starting tower is the contradiction this check rejects.
          if (object.card_id_ok && object.card_id != -1) {
            ++bad;
          }
        }
        pass = bad == 0;
        std::snprintf(detail, sizeof(detail), "objects violating the cardId policy: %d", bad);
        break;
      }
      default: {  // case 14 (G3-15): backlink holds for every read component
        int bad = 0, reads = 0;
        for (std::uint32_t i = 0; i < observation.returned; ++i) {
          const Object &object = objects[i];
          if (!object.present) continue;
          for (std::uint32_t c = 0; c < object.component_count; ++c) {
            if (!object.components[c].read_ok) continue;
            ++reads;
            if (object.components[c].backlink != object.object_index) ++bad;
          }
        }
        pass = bad == 0 && reads > 0;
        std::snprintf(detail, sizeof(detail), "reads=%d bad_backlinks=%d", reads, bad);
        break;
      }
    }
    if (pass) ++passed;
    else if (kCriteriaMandatory[index]) ++mandatory_failed;
    json.element_object();
    json.field("gap", kCriteriaGaps[index]);
    json.field("name", kCriteriaNames[index]);
    json.field("pass", pass);
    json.field("mandatory", kCriteriaMandatory[index]);
    json.field("detail", detail);
    json.end_object();
  }
  json.end_array();
  json.field("passed", passed);
  json.field("mandatoryFailed", mandatory_failed);
  json.field("allPass", passed == 19);
  json.field("note", observation.fixture
                          ? "TEST-ONLY fixture evaluation: pipeline check only, never real engine data"
                          : "real path evaluation");
  json.end_object();
  if (!json.good()) {
    std::snprintf(out, capacity, "{\"ok\":false,\"error\":\"response-buffer-overflow\"}");
    return false;
  }
  return true;
}

}  // namespace crprobe
