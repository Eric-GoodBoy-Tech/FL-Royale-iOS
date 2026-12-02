#include "probe_observe_live_fixture.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>

#include "probe_engine_bridge.h"
#include "probe_log.h"
#include "probe_observe_live.h"

// ============================================================================
// TEST-ONLY live fixture. See the header for the discipline and the case list.
//
// HOW THE MOCK STAYS ON THE REAL OFFSETS WITHOUT A 22 MB MAPPING
// --------------------------------------------------------------
// The live chain is rooted at `base + kLiveSingletonGlobalOffset` (0x15c08c0).
// Instead of mapping 22.8 MB, this fixture derives a FAKE base from a small
// writable arena:
//
//     base = arena + kSingletonSlot - 0x15c08c0     (kSingletonSlot = 0x8000)
//     => base + 0x15c08c0 == arena + 0x8000         (the ONLY base-relative read)
//
// Every other engine offset in this file is applied to a POINTER STORED IN THE
// MOCK, and those pointers are chosen freely inside the arena. The expected
// vptrs (`base + 0x13f4608` / `base + 0x13f5200`) are integers compared against
// stored values and never dereferenced. So the mock uses the REAL evidence
// offsets for every field read while touching only ~36 KB.
//
// The arena is a static array because in THIS dylib __DATA is writable (the
// task-26/45 fixture relies on it); a first-ever mmap/calloc from this dylib
// crashed the selfhost during this task, so no allocator is used here.
// ============================================================================

namespace crprobe {
namespace {

pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
bool g_built = false;
std::uint64_t g_base = 0;
char g_knob[32] = {};

alignas(16) unsigned char g_arena[0x9000];

// Arena-relative layout (all inside g_arena).
constexpr std::uint64_t kOffSingletonSlot = 0x8000;  // holds g
constexpr std::uint64_t kOffG = 0x0200;
constexpr std::uint64_t kOffCtrl = 0x1000;
constexpr std::uint64_t kOffMgr = 0x2000;
constexpr std::uint64_t kOffWorld = 0x3000;
constexpr std::uint64_t kOffOm = 0x3800;
constexpr std::uint64_t kOffQueueStorage = 0x3900;
constexpr std::uint64_t kOffPlayer0 = 0x4000;
constexpr std::uint64_t kOffPlayerStride = 0x400;
constexpr std::uint64_t kOffIdentity = 0x4800;
constexpr std::uint64_t kOffDeck = 0x4900;
constexpr std::uint64_t kOffDeckSlotTable = 0x4a00;  // 8 pointers per owner
constexpr std::uint64_t kOffDeckSlotObj = 0x4b00;    // 0x80-byte slot objects
constexpr std::uint64_t kOffCardData = 0x5300;
constexpr std::uint64_t kOffObjects = 0x5800;
constexpr std::uint64_t kOffTower = 0x6000;
constexpr std::uint64_t kOffTowerStride = 0x100;
constexpr std::uint64_t kOffComponentVector = 0x6800;
constexpr std::uint64_t kOffComponent = 0x6a00;
constexpr std::uint64_t kOffComponentStride = 0x40;
constexpr std::uint64_t kOffComponentVtable = 0x7000;
constexpr std::uint64_t kOffHandData = 0x7100;
constexpr std::uint64_t kOffCycleData = 0x7180;
// task-66: the dataGlobalId candidate chain object+0x48 -> +0x10 (ERRATA 57.5).
// The OFFSETS are the real evidence offsets; only the arena content is synthetic.
constexpr std::uint64_t kOffLogicData = 0x7a00;
constexpr std::uint64_t kOffLogicDataStride = 0x40;

constexpr std::uint32_t kTowers = 6;
constexpr std::uint32_t kComponentsPerTower = 4;
constexpr std::uint32_t kHitpointSlot = 2;
constexpr std::int32_t kKingHp = 4824;
constexpr std::int32_t kPrincessHp = 1512;
constexpr std::int32_t kOwner[kTowers] = {0, 0, 0, 1, 1, 1};
constexpr std::int32_t kLayoutX[kTowers] = {9000, 3500, 14500, 9000, 3500, 14500};
constexpr std::int32_t kLayoutY[kTowers] = {3000, 6500, 6500, 29000, 25500, 25500};
constexpr bool kIsKing[kTowers] = {true, false, false, true, false, false};
// task-54 measured deck card ids [26000000,26000001,26000005,28000001,28000000,
// 26000003,26000014,26000018]; hand o0=[0,3,7,2] o1=[1,4,5,2].
constexpr std::int32_t kDeckCardIds[8] = {26000000, 26000001, 26000005, 28000001,
                                          28000000, 26000003, 26000014, 26000018};
constexpr std::uint64_t kHandSlots[2][4] = {{0, 3, 7, 2}, {1, 4, 5, 2}};
constexpr std::uint64_t kCycleSlots[2][4] = {{1, 4, 5, 2}, {0, 3, 7, 2}};

// The two component type getters. Read-only; the engine's real getter returns 2
// for the hitpoint component (ERRATA §57.5).
extern "C" std::uint64_t crprobe_fixture_live_type_getter(void *) { return 2; }
extern "C" std::uint64_t crprobe_fixture_live_type_getter_bad(void *) { return 1; }

std::uint64_t addr(std::uint64_t offset) { return reinterpret_cast<std::uint64_t>(g_arena + offset); }

void put_u64_at(std::uint64_t address, std::uint64_t value) {
  std::memcpy(reinterpret_cast<void *>(address), &value, 8);
}
void put_u32_at(std::uint64_t address, std::uint32_t value) {
  std::memcpy(reinterpret_cast<void *>(address), &value, 4);
}
void put_u64(std::uint64_t offset, std::uint64_t value) { put_u64_at(addr(offset), value); }
void put_u32(std::uint64_t offset, std::uint32_t value) { put_u32_at(addr(offset), value); }

bool anchor(const char *name, std::uint64_t *value) {
  const char *gap = "";
  return offset_lookup(name, value, &gap);
}

bool knob_is(const char *name) { return std::strcmp(g_knob, name) == 0; }

}  // namespace

bool observe_live_fixture_active() {
  const char *knob = std::getenv("CRPROBE_FIXTURE_BREAK");
  return knob != nullptr && std::strncmp(knob, "live", 4) == 0 && knob[4] != '\0';
}

const char *observe_live_fixture_knob() { return g_knob; }

std::uint64_t observe_live_fixture_base() { return g_base; }

bool observe_live_fixture_ensure() {
  if (!observe_live_fixture_active()) return false;
  pthread_mutex_lock(&g_lock);
  if (g_built) {
    pthread_mutex_unlock(&g_lock);
    return true;
  }
  const char *knob = std::getenv("CRPROBE_FIXTURE_BREAK");
  std::snprintf(g_knob, sizeof(g_knob), "%s", knob != nullptr ? knob : "none");

  // --- anchors: the mock uses the real table values, so it cannot drift -----
  std::uint64_t singleton_global = 0, singleton_vtable = 0, controller_vtable = 0;
  std::uint64_t controller_field = 0, manager_field = 0, state_field = 0, world_field = 0;
  std::uint64_t tick_field = 0, queue_field = 0, queue_count_field = 0;
  std::uint64_t player_array = 0, player_stride = 0, om_field = 0;
  std::uint64_t om_vec = 0, om_cap = 0, om_count = 0;
  std::uint64_t native_id = 0, owner_off = 0, x_off = 0, y_off = 0, card_id_off = 0, components_off = 0;
  std::uint64_t components_cap = 0, components_count = 0, comp_backlink = 0;
  std::uint64_t comp_hp = 0, comp_max_hp = 0, engine_type_slot = 0;
  std::uint64_t elixir_off = 0, hand_vec = 0, hand_cap = 0, hand_count = 0;
  std::uint64_t cycle_vec = 0, cycle_cap = 0, cycle_count = 0;
  std::uint64_t deck_array = 0, deck_vec = 0, deck_cap = 0, deck_count = 0;
  std::uint64_t slot_card_data = 0, card_data_card_id = 0;
  std::uint64_t identity_array = 0, account_hi = 0, account_lo = 0;
  std::uint64_t data_global_off = 0, logic_global_off = 0;
  const bool anchors_ok =
      anchor("kLiveSingletonGlobalOffset", &singleton_global) &&
      anchor("kLiveSingletonVtableOffset", &singleton_vtable) &&
      anchor("kLiveControllerVtableOffset", &controller_vtable) &&
      anchor("kLiveControllerFieldOffset", &controller_field) &&
      anchor("kLiveManagerFieldOffset", &manager_field) && anchor("kLiveStateFieldOffset", &state_field) &&
      anchor("kLiveManagerWorldFieldOffset", &world_field) && anchor("kManagerTickFieldOffset", &tick_field) &&
      anchor("kManagerCommandQueueFieldOffset", &queue_field) &&
      anchor("kLogicCommandQueueCountField", &queue_count_field) &&
      anchor("kLiveWorldPlayerArrayOffset", &player_array) &&
      anchor("kLiveWorldPlayerStride", &player_stride) &&
      anchor("kLivePlayerObjectManagerOffset", &om_field) &&
      anchor("kLiveObjectManagerVectorOffset", &om_vec) &&
      anchor("kLiveObjectManagerCapacityOffset", &om_cap) &&
      anchor("kLiveObjectManagerCountOffset", &om_count) &&
      anchor("kLiveEntityNativeObjectIdOffset", &native_id) && anchor("kLiveEntityOwnerOffset", &owner_off) &&
      anchor("kLiveEntityXOffset", &x_off) && anchor("kLiveEntityYOffset", &y_off) &&
      anchor("kLiveEntityCardIdOffset", &card_id_off) &&
      anchor("kLiveEntityComponentsOffset", &components_off) &&
      anchor("kLiveEntityComponentsCapacityOffset", &components_cap) &&
      anchor("kLiveEntityComponentsCountOffset", &components_count) &&
      anchor("kLiveComponentBacklinkOffset", &comp_backlink) && anchor("kLiveComponentHpOffset", &comp_hp) &&
      anchor("kLiveComponentMaxHpOffset", &comp_max_hp) &&
      anchor("kLiveComponentEngineTypeVtableOffset", &engine_type_slot) &&
      anchor("kLivePlayerElixirRawFieldOffset", &elixir_off) &&
      anchor("kLivePlayerHandVectorOffset", &hand_vec) &&
      anchor("kLivePlayerHandCapacityOffset", &hand_cap) &&
      anchor("kLivePlayerHandCountOffset", &hand_count) &&
      anchor("kLivePlayerCycleVectorOffset", &cycle_vec) &&
      anchor("kLivePlayerCycleCapacityOffset", &cycle_cap) &&
      anchor("kLivePlayerCycleCountOffset", &cycle_count) &&
      anchor("kLiveWorldDeckArrayOffset", &deck_array) && anchor("kLiveDeckSlotVectorOffset", &deck_vec) &&
      anchor("kLiveDeckSlotCapacityOffset", &deck_cap) && anchor("kLiveDeckSlotCountOffset", &deck_count) &&
      anchor("kLiveDeckSlotCardDataOffset", &slot_card_data) &&
      anchor("kLiveCardDataCardIdOffset", &card_data_card_id) &&
      anchor("kLiveWorldIdentityArrayOffset", &identity_array) &&
      anchor("kLiveIdentityAccountIdHighOffset", &account_hi) &&
      anchor("kLiveIdentityAccountIdLowOffset", &account_lo) &&
      anchor("kEntityDataGlobalIdFieldOffset", &data_global_off) &&
      anchor("kLogicDataGlobalIdFieldOffset", &logic_global_off);
  if (!anchors_ok) {
    CRPROBE_LOGE("TEST-ONLY live fixture: an anchor is missing from the table; mock not built");
    pthread_mutex_unlock(&g_lock);
    return false;
  }

  // Fake base so that base + kLiveSingletonGlobalOffset == arena + kSingletonSlot.
  g_base = addr(kOffSingletonSlot) - singleton_global;

  // --- handle chain ---------------------------------------------------------
  put_u64_at(g_base + singleton_global, addr(kOffG));
  put_u64(kOffG, g_base + singleton_vtable);          // vptr(g)
  put_u64(kOffG + controller_field, addr(kOffCtrl));  // ctrl = *(g+0x20)
  put_u32(kOffG + state_field, 3);                    // releasing state
  put_u64(kOffCtrl, knob_is("live-vptr") ? g_base + singleton_vtable : g_base + controller_vtable);
  put_u64(kOffCtrl + manager_field,
          knob_is("live-vptr") ? 0x2ull : (knob_is("live-mgr0") ? 0ull : addr(kOffMgr)));
  put_u32(kOffMgr + tick_field, 12345);
  put_u64(kOffMgr + queue_field, addr(kOffQueueStorage));
  put_u32(kOffQueueStorage + queue_count_field, 3);
  put_u64(kOffMgr + world_field, knob_is("live-world0") ? 0ull : addr(kOffWorld));

  // --- world -> players / om ------------------------------------------------
  put_u64(kOffWorld + player_array, addr(kOffPlayer0));
  put_u64(kOffWorld + player_array + player_stride, addr(kOffPlayer0 + kOffPlayerStride));
  put_u64(kOffWorld + deck_array, addr(kOffDeck));
  put_u64(kOffWorld + deck_array + 8, addr(kOffDeck + 0x40));
  put_u64(kOffWorld + identity_array, addr(kOffIdentity));
  put_u64(kOffWorld + identity_array + 8, addr(kOffIdentity + 0x10));

  put_u64(kOffPlayer0 + om_field, addr(kOffOm));
  put_u64(kOffOm + om_vec, addr(kOffObjects));
  put_u32(kOffOm + om_cap, 10);
  put_u32(kOffOm + om_count, kTowers);

  // --- players[] ------------------------------------------------------------
  for (std::uint32_t owner = 0; owner < 2; ++owner) {
    const std::uint64_t player = kOffPlayer0 + owner * kOffPlayerStride;
    put_u32(player + elixir_off, 60000);
    const std::uint64_t identity = kOffIdentity + owner * 0x10;
    put_u32(identity + account_hi, 0);
    put_u32(identity + account_lo, owner + 1);

    const std::uint64_t deck = kOffDeck + owner * 0x40;
    const std::uint64_t slot_table = kOffDeckSlotTable + owner * 0x80;
    put_u64(deck + deck_vec, addr(slot_table));
    put_u32(deck + deck_cap, 8);
    put_u32(deck + deck_count, 8);
    for (std::uint32_t index = 0; index < 8; ++index) {
      const std::uint64_t slot = kOffDeckSlotObj + (owner * 8 + index) * 0x80;
      const std::uint64_t card_data = kOffCardData + (owner * 8 + index) * 0x40;
      put_u64(slot + slot_card_data, addr(card_data));
      put_u32(card_data + card_data_card_id, static_cast<std::uint32_t>(kDeckCardIds[index]));
      put_u64(slot_table + index * 8, addr(slot));
    }
    for (std::uint32_t index = 0; index < 4; ++index) {
      // Real layout: int32 elements, stride 4 (a u64/stride-8 mock here
      // would hide a probe stride bug).
      put_u32(kOffHandData + owner * 0x40 + index * 4, static_cast<std::uint32_t>(kHandSlots[owner][index]));
      put_u32(kOffCycleData + owner * 0x40 + index * 4, static_cast<std::uint32_t>(kCycleSlots[owner][index]));
    }
    put_u64(player + hand_vec, addr(kOffHandData + owner * 0x40));
    put_u32(player + hand_cap, 4);
    put_u32(player + hand_count, 4);
    put_u64(player + cycle_vec, addr(kOffCycleData + owner * 0x40));
    put_u32(player + cycle_cap, 8);
    put_u32(player + cycle_count, 4);
  }

  // --- entities: 6 towers, each with a components[2] hitpoint component -----
  const std::uint64_t type_getter = reinterpret_cast<std::uint64_t>(
      knob_is("live-type") ? &crprobe_fixture_live_type_getter_bad : &crprobe_fixture_live_type_getter);
  put_u64(kOffComponentVtable + engine_type_slot, type_getter);
  for (std::uint32_t index = 0; index < kTowers; ++index) {
    const std::uint64_t tower = kOffTower + index * kOffTowerStride;
    put_u64(kOffObjects + index * 8, addr(tower));
    put_u64(tower, addr(kOffComponentVtable));  // object vptr (test-only)
    put_u32(tower + native_id, 100 + index);
    put_u32(tower + owner_off, static_cast<std::uint32_t>(kOwner[index]));
    put_u32(tower + x_off, static_cast<std::uint32_t>(kLayoutX[index]));
    put_u32(tower + y_off, static_cast<std::uint32_t>(kLayoutY[index]));
    put_u32(tower + card_id_off, 0xFFFFFFFFu);  // the engine's -1 "not a card entity" sentinel
    // dataGlobalId candidate chain: *(tower+0x48) -> +0x10 (task-66; the offsets
    // are the evidence offsets, the VALUES are fixture values).
    const std::uint64_t logic = kOffLogicData + index * kOffLogicDataStride;
    put_u64(tower + data_global_off, addr(logic));
    put_u32(logic + logic_global_off, 1000u + index);
    put_u32(tower + components_cap, kComponentsPerTower);
    put_u32(tower + components_count, kComponentsPerTower);
    put_u64(tower + components_off, addr(kOffComponentVector + index * 0x40));

    const std::int32_t hp = kIsKing[index] ? kKingHp : kPrincessHp;
    for (std::uint32_t slot = 0; slot < kComponentsPerTower; ++slot) {
      const std::uint64_t component = kOffComponent + (index * kComponentsPerTower + slot) * kOffComponentStride;
      put_u64(kOffComponentVector + index * 0x40 + slot * 8, addr(component));
      put_u64(component, addr(kOffComponentVtable));  // component vptr (test-only)
      const std::uint64_t backlink =
          knob_is("live-comp") ? addr(kOffTower + ((index + 1) % kTowers) * kOffTowerStride) : addr(tower);
      put_u64(component + comp_backlink, backlink);
      if (slot == kHitpointSlot) {
        put_u32(component + comp_hp, static_cast<std::uint32_t>(hp));
        put_u32(component + comp_max_hp, static_cast<std::uint32_t>(hp));
      }
    }
  }

  // --- arm the TEST-ONLY override table with the base redirect ---------------
  test_overrides_arm(true);
  if (!test_override_set(kTestLiveBaseAnchor, g_base, "field_offset", "TEST-ONLY")) {
    CRPROBE_LOGE("TEST-ONLY live fixture: could not arm the base override");
    pthread_mutex_unlock(&g_lock);
    return false;
  }
  g_built = true;
  CRPROBE_LOGI("TEST-ONLY live fixture installed (knob=%s fakeBase=0x%llx arena=0x%llx)",
               g_knob, static_cast<unsigned long long>(g_base), static_cast<unsigned long long>(addr(0)));
  pthread_mutex_unlock(&g_lock);
  return true;
}

}  // namespace crprobe
