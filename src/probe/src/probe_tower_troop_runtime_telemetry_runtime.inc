// Includes code adapted from FL Royale and FirstLight CR (Apache-2.0).
// Modified for the FL Royale iOS port.

// iOS port of the existing CU-000391..408 tower runtime units.
// Dagger and Chef full-entry callbacks provide a real post-original Action
// view and fresh native owner/source context (CU-000396..399/408). Collect
// only consumes validated source-ID records into owned ObjectView values.
// It must never reinterpret an Entity as an Action or impersonate init/tick.
// Included inside probe_observe_telemetry.inc's anonymous namespace.

// Action-runtime base layout: the static-data pointer lives at +0x18 (Android
// tower_troop_runtime_layout.h:15) and the source entity at +0x20 (:16); the
// iOS Action runtime registers the same pair (remaining_runtime_layout.h:183-184).
// Tower-troop runtimes are Action* classes.
#include "remaining_runtime_layout.h"

constexpr std::uint32_t kTowerTroopRuntimeCapacity = 256;
constexpr std::uint32_t kMaxStoredTowerTroopRuntimes = 256;
constexpr std::int32_t kChefNoThrowDelay = -1;
constexpr std::int32_t kChefTargetlessThrowDelay = -50;
// CU-000398/399/408: the same four-entry carrier is pinned for the personal
// Catalyst lane and the platform-2 device product. Both profiles cover the
// identical row bytes; only the pinned image family differs.
inline bool tower_runtime_profile(const char *profile) {
  return profile != nullptr &&
         (!std::strcmp(profile, "homebrew-tower-post-action-001") ||
          !std::strcmp(profile, "homebrew-tower-device-001") ||
          // B04+B06 joint product: the same four-entry carrier, verified by the
          // joint profile's exact text/ranges before this name is accepted.
          !std::strcmp(profile, "joint-b03-b04-b06-001") ||
          !std::strcmp(profile, "joint-catalyst-b03-b04-b06-001"));
}
// Android tower_troop_runtime_layout.h:44; every other Chef offset used below
// is anchored in the generated iOS table (kChef*FieldOffset anchors).
constexpr std::size_t kChefTargetHandleOffset = 0x70;
constexpr std::int32_t kChefContributionScale = 20;


// Android 458-462 pins the exact build (libg SHA-256 + build-id) and the four
// entry prologues of the hook table. iOS has no libg: the engine lives in the
// main executable, whose identity is already pinned in-tree by
// probe_eta_image_pin_v2.h:13-15 (LC_UUID 106634aaa96e4e05946af30a92b1ef84,
// stock __TEXT sha256 5e731a7d...). The four RVAs and 16-byte entries below
// were read from that stock image (Payload/NR.app/Nulls Royale); they are the
// iOS equivalents of the Android prologue table for the same virtual slots
// (+0x18 init, +0x20 tick).
constexpr std::uint64_t kTowerTroopDaggerInitOffset = 0x62FC38;
constexpr std::uint64_t kTowerTroopDaggerTickOffset = 0x62FC64;
constexpr std::uint64_t kTowerTroopChefInitOffset = 0x6333CC;
constexpr std::uint64_t kTowerTroopChefTickOffset = 0x633450;
constexpr std::uint8_t kTowerTroopDaggerInitPrologue[16] = {
    0xf4, 0x4f, 0xbe, 0xa9, 0xfd, 0x7b, 0x01, 0xa9,
    0xfd, 0x43, 0x00, 0x91, 0xf3, 0x03, 0x00, 0xaa,
};
constexpr std::uint8_t kTowerTroopDaggerTickPrologue[16] = {
    0xf8, 0x5f, 0xbc, 0xa9, 0xf6, 0x57, 0x01, 0xa9,
    0xf4, 0x4f, 0x02, 0xa9, 0xfd, 0x7b, 0x03, 0xa9,
};
constexpr std::uint8_t kTowerTroopChefInitPrologue[16] = {
    0xf4, 0x4f, 0xbe, 0xa9, 0xfd, 0x7b, 0x01, 0xa9,
    0xfd, 0x43, 0x00, 0x91, 0xf3, 0x03, 0x00, 0xaa,
};
constexpr std::uint8_t kTowerTroopChefTickPrologue[16] = {
    0xfc, 0x6f, 0xba, 0xa9, 0xfa, 0x67, 0x01, 0xa9,
    0xf8, 0x5f, 0x02, 0xa9, 0xf6, 0x57, 0x03, 0xa9,
};

// Build-time recorder sites SITES[31..34] from the frozen telemetry-3 carrier
// (tools/telemetry-3/scripts/patch_ring3.py:102-105, patch-log.tsv:41-44).
// Each entry+4 word is the pinned `b` into the frozen cave; the cave address
// is 0x101366000 + n*0x80. These are the iOS carrier for the Android
// install_native_hook_table specs (tower_troop_runtime_telemetry.inc:447-476).
// The entry offsets are the existing kTowerTroop*Offset constants above; only
// the branch word and the cave need pinning here.
constexpr std::uint32_t kTowerTroopDaggerInitRecorderStubWord = 0x1434dcd1u;
constexpr std::uint32_t kTowerTroopDaggerTickRecorderStubWord = 0x1434dce6u;
constexpr std::uint32_t kTowerTroopChefInitRecorderStubWord = 0x1434cf2cu;
constexpr std::uint32_t kTowerTroopChefTickRecorderStubWord = 0x1434cf2bu;
constexpr std::uint64_t kTowerTroopDaggerInitRecorderCaveOffset = 0x01366f80;
constexpr std::uint64_t kTowerTroopDaggerTickRecorderCaveOffset = 0x01367000;
constexpr std::uint64_t kTowerTroopChefInitRecorderCaveOffset = 0x01367080;
constexpr std::uint64_t kTowerTroopChefTickRecorderCaveOffset = 0x01367100;

struct TowerTroopRecorderSite {
  std::uint64_t entry_offset;
  std::uint32_t stub_word;
  std::uint64_t cave_offset;
};

constexpr TowerTroopRecorderSite kTowerTroopRecorderSites[] = {
    {kTowerTroopDaggerInitOffset, kTowerTroopDaggerInitRecorderStubWord,
     kTowerTroopDaggerInitRecorderCaveOffset},
    {kTowerTroopDaggerTickOffset, kTowerTroopDaggerTickRecorderStubWord,
     kTowerTroopDaggerTickRecorderCaveOffset},
    {kTowerTroopChefInitOffset, kTowerTroopChefInitRecorderStubWord,
     kTowerTroopChefInitRecorderCaveOffset},
    {kTowerTroopChefTickOffset, kTowerTroopChefTickRecorderStubWord,
     kTowerTroopChefTickRecorderCaveOffset},
};

struct TowerRuntimeCapture {
  std::int64_t generation, state_epoch, tick;
  std::uint32_t count;
  const ObjectView* objects;
  TowerRuntimeCapture(const Capture& c):generation(c.generation),state_epoch(c.state_epoch),tick(c.tick),count(c.count),objects(c.objects) {}
  TowerRuntimeCapture(std::uint64_t g,std::uint64_t e,std::int32_t t,const ObjectView& source)
      :generation(g),state_epoch(e),tick(t),count(1),objects(&source) {}
};

struct DaggerEvents {
  dagger_post_action::State dagger_state;
};
DaggerEvents &daggerEvents() {
  static ::crprobe::replay::WorldLocal<DaggerEvents> worlds;
  return worlds.get();
}
using DaggerOriginal = std::uint64_t(*)(std::uint64_t,std::uint64_t,std::uint64_t,std::uint64_t);
std::atomic<DaggerOriginal> g_dagger_original_init{nullptr}, g_dagger_original_tick{nullptr};
std::atomic<DaggerOriginal> g_chef_original_init{nullptr}, g_chef_original_tick{nullptr};
bool g_dagger_runtime_installed = false;
bool g_chef_runtime_installed = false;

enum class TowerTroopRuntimeKind : std::uint8_t {
  DaggerDuchess = 1,
  RoyalChef = 2,
};

struct TowerTroopRuntimeRecord {
  std::uint64_t sequence = 0;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int32_t tick = -1;
  TowerTroopRuntimeKind kind = TowerTroopRuntimeKind::DaggerDuchess;
  std::uint32_t source_native_object_id = 0;
  std::int32_t charge_count = 0;
  std::int32_t max_charge_count = 0;
  std::int32_t recharge_elapsed_ms = 0;
  std::int32_t recharge_duration_ms = 0;
  std::int32_t start_delay_remaining_ms = 0;
  std::int32_t start_delay_duration_ms = 0;
  std::int32_t cooking_contribution = 0;
  std::int32_t contribution_needed = 0;
  std::int32_t throw_delay_remaining_ms = kChefNoThrowDelay;
  std::uint32_t target_native_object_id = 0;
};

// Android stores this reduced payload across a re-arm; the iOS cache owns the
// same fields so copy/restore stay wire-compatible.
struct StoredTowerTroopRuntimeState {
  std::uint8_t kind = 0;
  std::uint32_t source_native_object_id = 0;
  std::int32_t charge_count = 0;
  std::int32_t max_charge_count = 0;
  std::int32_t recharge_elapsed_ms = 0;
  std::int32_t recharge_duration_ms = 0;
  std::int32_t start_delay_remaining_ms = 0;
  std::int32_t start_delay_duration_ms = 0;
  std::int32_t cooking_contribution = 0;
  std::int32_t contribution_needed = 0;
  std::int32_t throw_delay_remaining_ms = kChefNoThrowDelay;
  std::uint32_t target_native_object_id = 0;
};

struct TowerTroopRuntimeRingSlot {
  std::atomic<std::uint64_t> published_sequence{0};
  TowerTroopRuntimeRecord record;
};

struct TowerEvents {
  TowerTroopRuntimeRingSlot ring[kTowerTroopRuntimeCapacity];
  std::atomic<std::uint64_t> next_sequence{1};
  std::atomic<std::uint64_t> generation{0};
  std::atomic<std::uint64_t> state_epoch{0};
  std::atomic<std::uint64_t> rejected_count{0};
};
TowerEvents &towerEvents() {
  static ::crprobe::replay::WorldLocal<TowerEvents> worlds;
  return worlds.get();
}
std::atomic<bool> g_tower_troop_runtime_hooks_attested{false};
std::atomic<bool> g_tower_troop_runtime_hooks_installed{false};
bool g_tower_troop_runtime_native_hooks_installed = false;

// Android 62-69: identity + counters reset, every slot is unpublished. The
// sequence counter is deliberately NOT reset (same as the Android ring).
void begin_tower_troop_runtime_epoch(std::uint64_t generation, std::uint64_t state_epoch) {
  std::lock_guard<std::recursive_mutex> lock(daggerEvents().dagger_state.mutex);
  towerEvents().generation.store(generation, std::memory_order_release);
  towerEvents().state_epoch.store(state_epoch, std::memory_order_release);
  towerEvents().rejected_count.store(0, std::memory_order_release);
  for (TowerTroopRuntimeRingSlot &slot : towerEvents().ring) {
    slot.published_sequence.store(0, std::memory_order_release);
  }
}

// Android 71-78: a fixed ring, one slot per published sequence. There is no
// per-object replacement; readers de-duplicate by source object (270-340).
void publish_tower_troop_runtime(TowerTroopRuntimeRecord record) {
  std::lock_guard<std::recursive_mutex> lock(daggerEvents().dagger_state.mutex);
  const std::uint64_t sequence = towerEvents().next_sequence.fetch_add(1, std::memory_order_acq_rel);
  record.sequence = sequence;
  TowerTroopRuntimeRingSlot &slot = towerEvents().ring[(sequence - 1) % kTowerTroopRuntimeCapacity];
  slot.published_sequence.store(0, std::memory_order_release);
  slot.record = record;
  slot.published_sequence.store(sequence, std::memory_order_release);
}

// CU-000393: retained Action gate. Its ObjectView argument describes an
// Action, NOT an entity-vector member. Dagger supplies a unique native source
// from the actual owner vector after original returns, never collect cache.
bool capture_tower_troop_runtime_common(const TowerRuntimeCapture &capture, const ObjectView &object,
                                        std::uint64_t expected_runtime_vtable,
                                        std::uint64_t expected_static_vtable,
                                        std::uint64_t *static_data_out, std::int32_t *source_owner_out,
                                        TowerTroopRuntimeRecord *record) {
  if (static_data_out == nullptr || source_owner_out == nullptr || record == nullptr ||
      // Android 80-103: one global installation gate. A physically present
      // family slot is not enough; the whole four-entry set must be installed.
      !g_tower_troop_runtime_hooks_installed.load(std::memory_order_acquire)) {
    return false;
  }
  if (capture.tick < 0) return false;
  const std::uint64_t generation = static_cast<std::uint64_t>(capture.generation);
  const std::uint64_t state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  if (generation != towerEvents().generation.load(std::memory_order_acquire) ||
      state_epoch != towerEvents().state_epoch.load(std::memory_order_acquire)) {
    return false;
  }
  if (object.address == 0) return false;
  if (!object.object_vptr_ok ||
      static_cast<std::uint64_t>(object.object_vptr_offset) != expected_runtime_vtable) {
    return false;
  }
  std::uint64_t static_data = 0;
  std::uint64_t static_vptr = 0;
  std::int64_t static_vptr_offset = 0;
  if (!read_u64(object.address + cr_remaining_runtime::kActionRuntimeStaticDataOffset, &static_data) ||
      static_data == 0 || !read_u64(static_data, &static_vptr) || static_vptr == 0 ||
      !image_offset(static_vptr, &static_vptr_offset) ||
      static_cast<std::uint64_t>(static_vptr_offset) != expected_static_vtable) {
    return false;
  }
  *static_data_out = static_data;
  // Android 93-102: runtime+0x20 is the source entity pointer. Resolve it in
  // the object vector by pointer identity (capture_combat_entity) and require
  // a unique non-zero native id plus a valid owner before publication.
  std::uint64_t source_pointer = 0;
  const ObjectView *source = nullptr;
  if (read_u64(object.address + cr_remaining_runtime::kActionRuntimeOwnerOffset, &source_pointer) &&
      source_pointer != 0) {
    for (std::uint32_t index = 0; index < capture.count; ++index) {
      if (capture.objects[index].address == source_pointer) {
        source = &capture.objects[index];
        break;
      }
    }
  }
  std::uint32_t identity_matches = 0;
  if (source != nullptr) {
    for (std::uint32_t index = 0; index < capture.count; ++index) {
      if (capture.objects[index].native_object_id == source->native_object_id) ++identity_matches;
    }
  }
  if (source == nullptr || source->native_object_id <= 0 || source->owner < 0 || source->owner > 1 ||
      identity_matches != 1) {
    return false;
  }
  *source_owner_out = source->owner;
  record->generation = generation;
  record->state_epoch = state_epoch;
  record->tick = static_cast<std::int32_t>(capture.tick);
  record->source_native_object_id = static_cast<std::uint32_t>(source->native_object_id);
  return true;
}

// Android 105-160.
void capture_dagger_runtime(const TowerRuntimeCapture &capture, const ObjectView &object) {
  if (!object.dagger_ok) return;
  std::uint64_t runtime_vtable = 0, static_vtable = 0;
  std::uint64_t charge_offset = 0, elapsed_offset = 0, max_offset = 0, duration_offset = 0;
  std::uint64_t increment_offset = 0;
  if (!telemetry_anchor_value("kDaggerRuntimeVtableOffset", &runtime_vtable) ||
      !telemetry_anchor_value("kDaggerStaticVtableOffset", &static_vtable) ||
      !telemetry_anchor_value("kDaggerChargeCountFieldOffset", &charge_offset) ||
      !telemetry_anchor_value("kDaggerRechargeElapsedFieldOffset", &elapsed_offset) ||
      !telemetry_anchor_value("kDaggerMaxChargeFieldOffset", &max_offset) ||
      !telemetry_anchor_value("kDaggerRechargeDurationFieldOffset", &duration_offset) ||
      !telemetry_anchor_value("kDaggerRechargeIncrementFieldOffset", &increment_offset)) {
    return;
  }
  // Android 105-128: the static-data block owns the competitive contract
  // (8 charges, 900 ms reload, +1 increment).
  std::uint64_t preliminary_data = 0;
  std::int32_t max_charge_count = 0, recharge_duration_ms = 0, recharge_increment = 0;
  if (object.address == 0 ||
      !read_u64(object.address + cr_remaining_runtime::kActionRuntimeStaticDataOffset, &preliminary_data) ||
      preliminary_data == 0 || !telemetry_read_i32(preliminary_data + max_offset, &max_charge_count) ||
      !telemetry_read_i32(preliminary_data + duration_offset, &recharge_duration_ms) ||
      !telemetry_read_i32(preliminary_data + increment_offset, &recharge_increment)) {
    return;
  }
  if (max_charge_count != 8 || recharge_duration_ms != 900 || recharge_increment != 1) return;
  std::uint64_t static_data = 0;
  std::int32_t source_owner = -1;
  TowerTroopRuntimeRecord record;
  if (!capture_tower_troop_runtime_common(capture, object, runtime_vtable, static_vtable, &static_data,
                                          &source_owner, &record)) {
    return;
  }
  (void)source_owner;
  std::int32_t charge_count = 0, recharge_elapsed_ms = 0;
  if (!telemetry_read_i32(object.address + charge_offset, &charge_count) ||
      !telemetry_read_i32(object.address + elapsed_offset, &recharge_elapsed_ms) ||
      static_data != preliminary_data || charge_count < 0 || charge_count > max_charge_count ||
      recharge_elapsed_ms < 0 || recharge_elapsed_ms > recharge_duration_ms) {
    towerEvents().rejected_count.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  record.kind = TowerTroopRuntimeKind::DaggerDuchess;
  record.charge_count = charge_count;
  record.max_charge_count = max_charge_count;
  record.recharge_elapsed_ms = recharge_elapsed_ms;
  record.recharge_duration_ms = recharge_duration_ms;
  publish_tower_troop_runtime(record);
}

// Android 162-247.
void capture_chef_runtime(const TowerRuntimeCapture &capture, const ObjectView &object,
                           const dagger_post_action::Owner *owner = nullptr) {
  if (!object.chef_ok) return;
  std::uint64_t runtime_vtable = 0, static_vtable = 0;
  std::uint64_t start_remaining_offset = 0, contribution_offset = 0, needed_offset = 0;
  std::uint64_t start_duration_offset = 0, throw_offset = 0, target_offset = 0;
  if (!telemetry_anchor_value("kChefRuntimeVtableOffset", &runtime_vtable) ||
      !telemetry_anchor_value("kChefStaticVtableOffset", &static_vtable) ||
      !telemetry_anchor_value("kChefStartDelayRemainingFieldOffset", &start_remaining_offset) ||
      !telemetry_anchor_value("kChefCookingContributionFieldOffset", &contribution_offset) ||
      !telemetry_anchor_value("kChefContributionNeededFieldOffset", &needed_offset) ||
      !telemetry_anchor_value("kChefStartDelayDurationFieldOffset", &start_duration_offset) ||
      !telemetry_anchor_value("kChefThrowDelayRemainingFieldOffset", &throw_offset) ||
      !telemetry_anchor_value("kChefTargetObjectFieldOffset", &target_offset)) {
    return;
  }
  std::uint64_t static_data = 0;
  std::int32_t source_owner = -1;
  TowerTroopRuntimeRecord record;
  if (!capture_tower_troop_runtime_common(capture, object, runtime_vtable, static_vtable, &static_data,
                                          &source_owner, &record)) {
    return;
  }
  std::int32_t contribution_base = 0, start_delay_duration_ms = 0;
  if (!telemetry_read_i32(static_data + needed_offset, &contribution_base) ||
      !telemetry_read_i32(static_data + start_duration_offset, &start_delay_duration_ms)) {
    return;
  }
  if (contribution_base != 23000 || start_delay_duration_ms != 7000) {
    towerEvents().rejected_count.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  std::int32_t start_delay_remaining_ms = 0, cooking_contribution = 0, throw_delay_remaining_ms = 0;
  if (!telemetry_read_i32(object.address + start_remaining_offset, &start_delay_remaining_ms) ||
      !telemetry_read_i32(object.address + contribution_offset, &cooking_contribution) ||
      !telemetry_read_i32(object.address + throw_offset, &throw_delay_remaining_ms)) {
    return;
  }
  const std::int32_t contribution_needed = contribution_base * kChefContributionScale;
  const bool throw_delay_valid = throw_delay_remaining_ms == kChefNoThrowDelay ||
                                 throw_delay_remaining_ms == kChefTargetlessThrowDelay ||
                                 throw_delay_remaining_ms >= 0;
  if (start_delay_remaining_ms < 0 || start_delay_remaining_ms > start_delay_duration_ms ||
      cooking_contribution < 0 || contribution_needed <= 0 || !throw_delay_valid) {
    towerEvents().rejected_count.fetch_add(1, std::memory_order_relaxed);
    return;
  }

  std::uint32_t target_native_object_id = 0;
  if (throw_delay_remaining_ms != kChefNoThrowDelay) {
    std::uint64_t target_pointer = 0;
    std::int32_t target_handle = 0;
    if (!read_u64(object.address + target_offset, &target_pointer) ||
        !telemetry_read_i32(object.address + kChefTargetHandleOffset, &target_handle)) {
      return;
    }
    // Android 206-232: a null target is authoritative (the pancake is still
    // thrown); a live target must be in the same owner and carry a handle.
    bool target_validated = true;
    bool target_present = false;
    std::int32_t target_owner = -1;
    std::int32_t target_native_id = 0;
    if (target_pointer != 0) {
      target_validated = false;
      if (owner != nullptr) {
        // Production hook path: the original resolves the target directly in
        // the current owner's object vector (Android 206-232).
        DaggerTargetContext target{};
        if (eta_tower_target_context(*owner, target_pointer, &target) && target.validated) {
          target_validated = true;
          target_present = target.present;
          target_owner = target.owner;
          target_native_id = static_cast<std::int32_t>(target.native_id);
        }
      } else {
        // Full-capture lane (no live owner): retain the vector-identity scan.
        const ObjectView *target = nullptr;
        for (std::uint32_t index = 0; index < capture.count; ++index) {
          if (capture.objects[index].address == target_pointer) {
            target = &capture.objects[index];
            break;
          }
        }
        std::uint32_t identity_matches = 0;
        if (target != nullptr) {
          for (std::uint32_t index = 0; index < capture.count; ++index) {
            if (capture.objects[index].native_object_id == target->native_object_id) ++identity_matches;
          }
        }
        if (target != nullptr && target->native_object_id > 0 && identity_matches == 1) {
          target_validated = true;
          target_present = true;
          target_owner = target->owner;
          target_native_id = target->native_object_id;
        }
      }
    }
    if (!target_validated ||
        (target_present && (throw_delay_remaining_ms == kChefTargetlessThrowDelay ||
                            target_owner != source_owner || target_handle <= 0))) {
      towerEvents().rejected_count.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    if (target_present) target_native_object_id = static_cast<std::uint32_t>(target_native_id);
  }

  record.kind = TowerTroopRuntimeKind::RoyalChef;
  record.start_delay_remaining_ms = start_delay_remaining_ms;
  record.start_delay_duration_ms = start_delay_duration_ms;
  record.cooking_contribution = cooking_contribution;
  record.contribution_needed = contribution_needed;
  record.throw_delay_remaining_ms = throw_delay_remaining_ms;
  record.target_native_object_id = target_native_object_id;
  publish_tower_troop_runtime(record);
}

// CU-000396/397: full incoming ABI -> original continuation once -> capture.
void dagger_capture_after_original(const dagger_post_action::Token& token,std::uint64_t runtime) {
  if (!g_dagger_runtime_installed || !runtime) return;
  DaggerSourceContext context{};
  if (!eta_dagger_source_context(token.owner,runtime,&context)) {
    return;
  }
  ObjectView source{};
  source.address=context.source; source.native_object_id=context.native_id; source.owner=context.owner;
  ObjectView action{};
  action.address=runtime; action.dagger_ok=true;
  std::uint64_t vptr=0;
  action.object_vptr_ok=read_u64(runtime,&vptr) && image_offset(vptr,&action.object_vptr_offset);
  TowerRuntimeCapture capture(token.owner.generation,token.owner.epoch,context.tick,source);
  capture_dagger_runtime(capture,action);
}
extern "C" std::uint64_t crprobe_dagger_init(std::uint64_t a0,std::uint64_t a1,std::uint64_t a2,std::uint64_t a3) {
  const auto original=g_dagger_original_init.load(std::memory_order_acquire);
  if (!original) std::abort(); // nonzero slot is published only AFTER original
  return daggerEvents().dagger_state.run(original,dagger_capture_after_original,a0,a1,a2,a3);
}
extern "C" std::uint64_t crprobe_dagger_tick(std::uint64_t a0,std::uint64_t a1,std::uint64_t a2,std::uint64_t a3) {
  const auto original=g_dagger_original_tick.load(std::memory_order_acquire);
  if (!original) std::abort();
  return daggerEvents().dagger_state.run(original,dagger_capture_after_original,a0,a1,a2,a3);
}

// CU-000395/398/399: same full-entry contract for Chef. The cave/slot rows
// are rows 2/3 of the generated carrier; nothing publishes until the whole
// image, both slots and both continuations verify.
void chef_capture_after_original(const dagger_post_action::Token& token,std::uint64_t runtime) {
  if (!g_chef_runtime_installed || !runtime) return;
  DaggerSourceContext context{};
  if (!eta_dagger_source_context(token.owner,runtime,&context)) {
    return;
  }
  ObjectView source{};
  source.address=context.source; source.native_object_id=context.native_id; source.owner=context.owner;
  ObjectView action{};
  action.address=runtime; action.chef_ok=true;
  std::uint64_t vptr=0;
  action.object_vptr_ok=read_u64(runtime,&vptr) && image_offset(vptr,&action.object_vptr_offset);
  TowerRuntimeCapture capture(token.owner.generation,token.owner.epoch,context.tick,source);
  capture_chef_runtime(capture,action,&token.owner);
}
extern "C" std::uint64_t crprobe_chef_init(std::uint64_t a0,std::uint64_t a1,std::uint64_t a2,std::uint64_t a3) {
  const auto original=g_chef_original_init.load(std::memory_order_acquire);
  if (!original) std::abort(); // nonzero slot is published only AFTER original
  return daggerEvents().dagger_state.run(original,chef_capture_after_original,a0,a1,a2,a3);
}
extern "C" std::uint64_t crprobe_chef_tick(std::uint64_t a0,std::uint64_t a1,std::uint64_t a2,std::uint64_t a3) {
  const auto original=g_chef_original_tick.load(std::memory_order_acquire);
  if (!original) std::abort();
  return daggerEvents().dagger_state.run(original,chef_capture_after_original,a0,a1,a2,a3);
}

// The public installed bit is derived from four verified bindings, never from
// a stamp audit, prologue match or counter.
void refresh_tower_runtime_installed() {
  const bool installed = g_dagger_runtime_installed && g_chef_runtime_installed &&
                         g_tower_troop_runtime_hooks_attested.load(std::memory_order_acquire);
  g_tower_troop_runtime_hooks_installed.store(installed, std::memory_order_release);
  g_tower_troop_runtime_native_hooks_installed = installed;
}

enum class TowerCarrierPresence : std::uint8_t { Absent, Verified, Invalid };

// Verify the Chef carrier without publishing anything. The caller publishes
// only after both families' slots and continuations pass (D08/D09).
TowerCarrierPresence chef_preflight(const MatchState& owner) {
  EngineImage image{}; engine_image(&image);
  if (!image.located || !image.base) return TowerCarrierPresence::Invalid;
  const auto& init=dagger_carrier::kRows[2];
  std::uint32_t first=0;
  if (!read_u32(image.base+init.entry,&first)) return TowerCarrierPresence::Invalid;
  const auto branch=0x14000000u|((init.cave-init.entry)>>2 & 0x3ffffffu);
  if (first!=branch) {
    // Historical candidates have no Chef carrier. Refuse a candidate whose
    // own profile claims the all-four set but whose entry is not patched.
    EtaImageVerification verified{};
    if (eta_verify_loaded_image(&verified) && verified.ok() &&
        tower_runtime_profile(verified.pin_profile)) return TowerCarrierPresence::Invalid;
    return TowerCarrierPresence::Absent;
  }
  EtaImageVerification verified{};
  if (!eta_verify_loaded_image(&verified) || !verified.ok() ||
      !tower_runtime_profile(verified.pin_profile) ||
      owner.fixture || !owner.manager || !owner.world || !owner.generation || !owner.state_epoch)
    return TowerCarrierPresence::Invalid;
  const DaggerOriginal callbacks[]={&crprobe_chef_init,&crprobe_chef_tick};
  for (std::size_t i=0;i<2;++i) {
    const auto& row=dagger_carrier::kRows[2+i];
    bool mapped=false,readable=false,writable=false,executable=false;
    std::uint64_t existing=0; std::uint32_t entry_word=0,replay=0,continuation=0,recorder=0;
    if (!address_region_facts(image.base+row.slot,&mapped,&readable,&writable,&executable) ||
        !mapped || !readable || !writable || executable ||
        !read_u64(image.base+row.slot,&existing) ||
        (existing && existing!=reinterpret_cast<std::uint64_t>(callbacks[i])) ||
        !read_u32(image.base+row.entry,&entry_word) ||
        entry_word!=(0x14000000u|((row.cave-row.entry)>>2 & 0x3ffffffu)) ||
        !read_u32(image.base+row.cave+32,&replay) || replay!=row.original ||
        !read_u32(image.base+row.cave+36,&continuation) ||
        continuation!=(0x14000000u|((row.entry+4-row.cave-36)>>2 & 0x3ffffffu)) ||
        !read_u32(image.base+row.entry+4,&recorder) || recorder!=row.recorder) return TowerCarrierPresence::Invalid;
  }
  return TowerCarrierPresence::Verified;
}

bool chef_publish(const EngineImage& image) {
  const DaggerOriginal callbacks[]={&crprobe_chef_init,&crprobe_chef_tick};
  g_chef_original_init.store(reinterpret_cast<DaggerOriginal>(image.base+dagger_carrier::kRows[2].cave+32),std::memory_order_release);
  g_chef_original_tick.store(reinterpret_cast<DaggerOriginal>(image.base+dagger_carrier::kRows[3].cave+32),std::memory_order_release);
  for (std::size_t i=0;i<2;++i) {
    const auto slot=image.base+dagger_carrier::kRows[2+i].slot;
    const auto callback=reinterpret_cast<std::uint64_t>(callbacks[i]);
    __atomic_store_n(reinterpret_cast<std::uint64_t*>(slot),callback,__ATOMIC_RELEASE); // RW DATA ONLY
    std::uint64_t actual=0;
    if (!read_u64(slot,&actual) || actual!=callback) return false;
  }
  g_chef_runtime_installed=true;
  refresh_tower_runtime_installed();
  return true;
}

bool dagger_bind_and_begin(const MatchState& owner) {
  std::lock_guard<std::recursive_mutex> lock(daggerEvents().dagger_state.mutex);
  daggerEvents().dagger_state.reset();
  g_dagger_runtime_installed=false;
  g_chef_runtime_installed=false;
  g_tower_troop_runtime_hooks_installed.store(false, std::memory_order_release);
  g_tower_troop_runtime_native_hooks_installed=false;
  EngineImage image{}; engine_image(&image);
  if (!image.located) return false;
  std::uint32_t first=0;
  const auto& init=dagger_carrier::kRows[0];
  const auto branch=0x14000000u|((init.cave-init.entry)>>2 & 0x3ffffffu);
  if (!read_u32(image.base+init.entry,&first)) return false;
  if (first!=branch) return true; // historical candidates keep their old behavior
  EtaImageVerification verified{};
  if (!eta_verify_loaded_image(&verified) || !verified.ok() ||
      !tower_runtime_profile(verified.pin_profile) ||
      owner.fixture || !owner.manager || !owner.world || !owner.generation || !owner.state_epoch) return false;
  const DaggerOriginal callbacks[]={&crprobe_dagger_init,&crprobe_dagger_tick};
  // Preflight BOTH slots before publishing either; foreign ownership is refused.
  for (std::size_t i=0;i<2;++i) {
    const auto& row=dagger_carrier::kRows[i];
    bool mapped=false,readable=false,writable=false,executable=false;
    std::uint64_t existing=0; std::uint32_t replay=0,continuation=0,recorder=0;
    if (!address_region_facts(image.base+row.slot,&mapped,&readable,&writable,&executable) ||
        !mapped || !readable || !writable || executable ||
        !read_u64(image.base+row.slot,&existing) ||
        (existing && existing!=reinterpret_cast<std::uint64_t>(callbacks[i])) ||
        !read_u32(image.base+row.cave+32,&replay) || replay!=row.original ||
        !read_u32(image.base+row.cave+36,&continuation) ||
        continuation!=(0x14000000u|((row.entry+4-row.cave-36)>>2 & 0x3ffffffu)) ||
        !read_u32(image.base+row.entry+4,&recorder) || recorder!=row.recorder) return false;
  }
  const TowerCarrierPresence chef=chef_preflight(owner);
  if (chef==TowerCarrierPresence::Invalid) return false;
  g_dagger_original_init.store(reinterpret_cast<DaggerOriginal>(image.base+init.cave+32),std::memory_order_release);
  g_dagger_original_tick.store(reinterpret_cast<DaggerOriginal>(image.base+dagger_carrier::kRows[1].cave+32),std::memory_order_release);
  for (std::size_t i=0;i<2;++i) {
    const auto slot=image.base+dagger_carrier::kRows[i].slot;
    const auto callback=reinterpret_cast<std::uint64_t>(callbacks[i]);
    // Paired with the thunk's LDAR: original publication must be visible on
    // another native thread BEFORE it can enter a nonzero callback slot.
    __atomic_store_n(reinterpret_cast<std::uint64_t*>(slot),callback,__ATOMIC_RELEASE); // RW DATA ONLY
    std::uint64_t actual=0;
    if (!read_u64(slot,&actual) || actual!=callback) return false;
  }
  // The existing prepare is BEFORE loadReplay (not first collect). Pending
  // owner generation/epoch becomes committed without resetting these records.
  // E13/CU-000391: the load boundary already began this generation. Do not
  // clear a same-identity ring on a rebind (D09); only a real identity change
  // starts a new epoch.
  if (towerEvents().generation.load(std::memory_order_acquire)!=owner.generation ||
      towerEvents().state_epoch.load(std::memory_order_acquire)!=owner.state_epoch) {
    begin_tower_troop_runtime_epoch(owner.generation,owner.state_epoch);
  }
  daggerEvents().dagger_state.begin({owner.manager,owner.world,owner.generation,owner.state_epoch});
  g_dagger_runtime_installed=true;
  if (chef==TowerCarrierPresence::Verified && !chef_publish(image)) return false;
  refresh_tower_runtime_installed();
  return true;
}

// Android 269-297: scan the ring, validate each slot's seqlock, and keep the
// highest published sequence for the requested object identity.
bool latest_tower_troop_runtime(std::uint64_t generation, std::uint64_t state_epoch,
                                std::int32_t observation_tick, std::uint32_t source_native_object_id,
                                TowerTroopRuntimeRecord *result) {
  std::lock_guard<std::recursive_mutex> lock(daggerEvents().dagger_state.mutex);
  if (result == nullptr || source_native_object_id == 0) return false;
  bool found = false;
  TowerTroopRuntimeRecord latest;
  for (TowerTroopRuntimeRingSlot &slot : towerEvents().ring) {
    const std::uint64_t sequence_before = slot.published_sequence.load(std::memory_order_acquire);
    if (sequence_before == 0) continue;
    const TowerTroopRuntimeRecord candidate = slot.record;
    const std::uint64_t sequence_after = slot.published_sequence.load(std::memory_order_acquire);
    if (sequence_before != sequence_after || candidate.sequence != sequence_before ||
        candidate.generation != generation || candidate.state_epoch != state_epoch ||
        candidate.tick > observation_tick || candidate.source_native_object_id != source_native_object_id) {
      continue;
    }
    if (!found || candidate.sequence > latest.sequence) {
      latest = candidate;
      found = true;
    }
  }
  if (found) *result = latest;
  return found;
}

// CU-000400 -> CU-000405: freeze the validated source-ID record into the
// SAME capture before writing JSON. The source entity is not an Action.
// No native read, Action execution, or record publication occurs here.
void snapshot_tower_troop_runtime(Capture &capture) {
  std::lock_guard<std::recursive_mutex> lock(daggerEvents().dagger_state.mutex);
  const auto generation = static_cast<std::uint64_t>(capture.generation);
  const auto state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  const bool identity = generation == towerEvents().generation.load(std::memory_order_acquire) &&
                        state_epoch == towerEvents().state_epoch.load(std::memory_order_acquire);
  for (std::uint32_t index = 0; index < capture.count; ++index) {
    ObjectView &object = capture.objects[index];
    object.tower_record_present = false;
    object.tower_record_tick = -1;
    object.dagger_ok = false;
    object.chef_ok = false;
    object.chef_target_known = false;
    if (!identity || object.native_object_id <= 0 || object.owner < 0 || object.owner > 1) continue;
    std::uint32_t matches = 0;
    for (std::uint32_t other = 0; other < capture.count; ++other) {
      if (capture.objects[other].native_object_id == object.native_object_id) ++matches;
    }
    if (matches != 1) continue;
    TowerTroopRuntimeRecord record;
    if (!latest_tower_troop_runtime(generation, state_epoch, static_cast<std::int32_t>(capture.tick),
                                    static_cast<std::uint32_t>(object.native_object_id), &record) || record.tick < 0) {
      continue;
    }
    if (record.kind == TowerTroopRuntimeKind::DaggerDuchess) {
      object.dagger_ok = true;
      object.dagger_charge_count = record.charge_count;
      object.dagger_max_charge_count = record.max_charge_count;
      object.dagger_recharge_elapsed_ms = record.recharge_elapsed_ms;
      object.dagger_recharge_duration_ms = record.recharge_duration_ms;
    } else if (record.kind == TowerTroopRuntimeKind::RoyalChef) {
      object.chef_ok = true;
      object.chef_start_delay_remaining_ms = record.start_delay_remaining_ms;
      object.chef_start_delay_duration_ms = record.start_delay_duration_ms;
      object.chef_cooking_contribution = record.cooking_contribution;
      object.chef_contribution_needed = record.contribution_needed;
      object.chef_throw_delay_remaining_ms = record.throw_delay_remaining_ms;
      object.chef_target_known = record.target_native_object_id != 0;
      object.chef_target_native_object_id = static_cast<std::int32_t>(record.target_native_object_id);
    } else {
      continue;
    }
    object.tower_record_tick = record.tick;
    object.tower_record_present = true;
  }
}

// Android 299-340: one entry per source object, the highest sequence wins.
std::size_t latest_tower_troop_runtimes(std::uint64_t generation, std::uint64_t state_epoch,
                                        std::int32_t observation_tick, TowerTroopRuntimeRecord *output,
                                        std::size_t capacity) {
  std::lock_guard<std::recursive_mutex> lock(daggerEvents().dagger_state.mutex);
  if (output == nullptr || capacity == 0 || observation_tick < 0) return 0;
  const std::size_t bounded = capacity < kMaxStoredTowerTroopRuntimes ? capacity : kMaxStoredTowerTroopRuntimes;
  std::uint64_t latest_sequences[kMaxStoredTowerTroopRuntimes] = {};
  std::size_t count = 0;
  for (TowerTroopRuntimeRingSlot &slot : towerEvents().ring) {
    const std::uint64_t sequence_before = slot.published_sequence.load(std::memory_order_acquire);
    if (sequence_before == 0) continue;
    const TowerTroopRuntimeRecord candidate = slot.record;
    const std::uint64_t sequence_after = slot.published_sequence.load(std::memory_order_acquire);
    if (sequence_before != sequence_after || candidate.sequence != sequence_before ||
        candidate.generation != generation || candidate.state_epoch != state_epoch ||
        candidate.tick > observation_tick || candidate.source_native_object_id == 0) {
      continue;
    }
    std::size_t slot_index = count;
    for (std::size_t current = 0; current < count; ++current) {
      if (output[current].source_native_object_id == candidate.source_native_object_id) {
        slot_index = current;
        break;
      }
    }
    if (slot_index == count) {
      if (count >= bounded) continue;
      ++count;
    } else if (latest_sequences[slot_index] >= candidate.sequence) {
      continue;
    }
    output[slot_index] = candidate;
    latest_sequences[slot_index] = candidate.sequence;
  }
  return count;
}

// Android 342-357.
StoredTowerTroopRuntimeState stored_tower_troop_runtime_state(const TowerTroopRuntimeRecord &record) {
  StoredTowerTroopRuntimeState stored;
  stored.kind = static_cast<std::uint8_t>(record.kind);
  stored.source_native_object_id = record.source_native_object_id;
  stored.charge_count = record.charge_count;
  stored.max_charge_count = record.max_charge_count;
  stored.recharge_elapsed_ms = record.recharge_elapsed_ms;
  stored.recharge_duration_ms = record.recharge_duration_ms;
  stored.start_delay_remaining_ms = record.start_delay_remaining_ms;
  stored.start_delay_duration_ms = record.start_delay_duration_ms;
  stored.cooking_contribution = record.cooking_contribution;
  stored.contribution_needed = record.contribution_needed;
  stored.throw_delay_remaining_ms = record.throw_delay_remaining_ms;
  stored.target_native_object_id = record.target_native_object_id;
  return stored;
}

// Android 360-369.
std::size_t copy_tower_troop_runtime_snapshot(std::uint64_t generation, std::uint64_t state_epoch, std::int32_t tick,
                                              StoredTowerTroopRuntimeState *output, std::size_t capacity) {
  std::lock_guard<std::recursive_mutex> lock(daggerEvents().dagger_state.mutex);
  if (output == nullptr) return 0;
  TowerTroopRuntimeRecord records[kMaxStoredTowerTroopRuntimes];
  const std::size_t count = latest_tower_troop_runtimes(generation, state_epoch, tick, records, capacity);
  for (std::size_t index = 0; index < count; ++index) output[index] = stored_tower_troop_runtime_state(records[index]);
  return count;
}

// Android 372-401.
void restore_tower_troop_runtime_snapshot(std::uint64_t generation, std::uint64_t state_epoch, std::int32_t tick,
                                          const StoredTowerTroopRuntimeState *states, std::size_t count) {
  std::lock_guard<std::recursive_mutex> lock(daggerEvents().dagger_state.mutex);
  if (states == nullptr || count > kMaxStoredTowerTroopRuntimes || generation == 0 || state_epoch == 0 || tick < 0) {
    return;
  }
  for (std::size_t index = 0; index < count; ++index) {
    const StoredTowerTroopRuntimeState &stored = states[index];
    if (stored.source_native_object_id == 0 ||
        (stored.kind != static_cast<std::uint8_t>(TowerTroopRuntimeKind::DaggerDuchess) &&
         stored.kind != static_cast<std::uint8_t>(TowerTroopRuntimeKind::RoyalChef))) {
      continue;
    }
    TowerTroopRuntimeRecord record;
    record.generation = generation;
    record.state_epoch = state_epoch;
    record.tick = tick;
    record.kind = static_cast<TowerTroopRuntimeKind>(stored.kind);
    record.source_native_object_id = stored.source_native_object_id;
    record.charge_count = stored.charge_count;
    record.max_charge_count = stored.max_charge_count;
    record.recharge_elapsed_ms = stored.recharge_elapsed_ms;
    record.recharge_duration_ms = stored.recharge_duration_ms;
    record.start_delay_remaining_ms = stored.start_delay_remaining_ms;
    record.start_delay_duration_ms = stored.start_delay_duration_ms;
    record.cooking_contribution = stored.cooking_contribution;
    record.contribution_needed = stored.contribution_needed;
    record.throw_delay_remaining_ms = stored.throw_delay_remaining_ms;
    record.target_native_object_id = stored.target_native_object_id;
    publish_tower_troop_runtime(record);
  }
}

// CU-000406: the Android envelope reads the global tower state during
// serialization (tower_troop_runtime_telemetry.inc:428-445), not at capture
// time. write_tower_envelope owns that live read; this file only owns the
// ring/record projection.

// Android 458-462: verify_native_binary(libg SHA-256, build-id) plus
// verify_native_hook_table(4 exact entries). iOS has no libg -- the engine is
// the main executable -- so the exact-build layer is eta_verify_loaded_image:
// the pinned main-image profile validates LC_UUID, the full __text hash and
// every approved disk/loaded range (device: full __text hash + ranges). It is
// required on every path, carrier or not, matching the unconditional
// verify_native_binary check in the reference.
//   * hook table: each of the four anchored entries must resolve to its pinned
//     RVA and its first 16 bytes must equal the canonical prologue -- exactly
//     the Android spec's 16-byte prologue span (probe_hook.h:36-45). Bytes
//     [4,8) are the build-time `b` word that telemetry-3 SITES[31..34]
//     rewrites, so they are excluded from the compare (same rule as the
//     special-movement verifier); bytes [0,4) and [8,16) stay exact.
// The remaining anchors are the runtime/static vtable and field offsets read by
// the capture helpers; they must still resolve to non-zero evidence values.
bool verify_tower_troop_runtime_hook_fingerprints() {
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  EtaImageVerification verified{};
  if (!eta_verify_loaded_image(&verified) || !verified.ok()) return false;

  struct EntryFingerprint {
    const char *anchor;
    std::uint64_t expected;
    const std::uint8_t *prologue;
  };
  static constexpr EntryFingerprint kEntries[] = {
      {"kDaggerInitOffset", kTowerTroopDaggerInitOffset, kTowerTroopDaggerInitPrologue},
      {"kDaggerTickOffset", kTowerTroopDaggerTickOffset, kTowerTroopDaggerTickPrologue},
      {"kChefInitOffset", kTowerTroopChefInitOffset, kTowerTroopChefInitPrologue},
      {"kChefTickOffset", kTowerTroopChefTickOffset, kTowerTroopChefTickPrologue},
  };
  for (const EntryFingerprint &entry : kEntries) {
    std::uint64_t offset = 0;
    if (!telemetry_anchor_value(entry.anchor, &offset) || offset != entry.expected) return false;
    std::uint8_t bytes[16] = {};
    if (!read_bytes(image.base + offset, bytes, sizeof(bytes))) return false;
    bool full_entry=false;
    for (const auto& row:dagger_carrier::kRows) {
      if (row.entry!=entry.expected) continue;
      std::uint32_t word=0; std::memcpy(&word,bytes,4);
      full_entry=word==(0x14000000u|((row.cave-row.entry)>>2 & 0x3ffffffu));
    }
    for (std::size_t index = 0; index < sizeof(bytes); ++index) {
      if (full_entry && index<4) continue;
      if (index >= 4 && index < 8) continue;
      if (bytes[index] != entry.prologue[index]) return false;
    }
  }

  static const char *const kAnchors[] = {
      "kDaggerRuntimeVtableOffset",           "kDaggerStaticVtableOffset",
      "kChefRuntimeVtableOffset",             "kChefStaticVtableOffset",
      "kDaggerChargeCountFieldOffset",        "kDaggerRechargeElapsedFieldOffset",
      "kDaggerMaxChargeFieldOffset",          "kDaggerRechargeDurationFieldOffset",
      "kChefStartDelayRemainingFieldOffset",  "kChefStartDelayDurationFieldOffset",
      "kChefCookingContributionFieldOffset",  "kChefContributionNeededFieldOffset",
      "kChefThrowDelayRemainingFieldOffset",  "kChefTargetObjectFieldOffset",
      "kDaggerRechargeIncrementFieldOffset",  "kEntityNativeObjectIdFieldOffset",
  };
  for (const char *anchor : kAnchors) {
    std::uint64_t value = 0;
    if (!telemetry_anchor_value(anchor, &value) || value == 0) return false;
  }
  return true;
}

// One frozen recorder site: entry+4 must be the pinned `b` into its cave.
// Reads __TEXT only, never writes. An unlocated image, a read failure, a
// different word or a different decoded target leaves the site false.
bool tower_troop_recorder_site_installed(const EngineImage &image, const TowerTroopRecorderSite &site) {
  if (!image.located || image.base == 0) return false;
  std::uint32_t stub_word = 0;
  if (!read_u32(image.base + site.entry_offset + 4, &stub_word)) return false;
  if (stub_word != site.stub_word) return false;
  // AArch64 b: imm26 is a signed word count relative to the branch PC.
  std::int64_t imm26 = static_cast<std::int64_t>(stub_word & 0x03ffffffu);
  if ((imm26 & 0x02000000) != 0) imm26 -= 0x04000000;
  const std::uint64_t branch_pc = image.base + site.entry_offset + 4;
  const std::uint64_t target =
      static_cast<std::uint64_t>(static_cast<std::int64_t>(branch_pc) + imm26 * 4);
  return target == image.base + site.cave_offset;
}

// CU-000408: this leg verifies the physical entry recorders. It does not
// publish the all-four installed bit: only the binder derives that from the
// four verified slots/continuations and this attested image identity.
bool install_tower_troop_runtime_installer_leg() {
  const bool attested = verify_tower_troop_runtime_hook_fingerprints();
  g_tower_troop_runtime_hooks_attested.store(attested, std::memory_order_release);
  EngineImage image{};
  engine_image(&image);
  bool recorders_installed = attested;
  for (const TowerTroopRecorderSite &site : kTowerTroopRecorderSites) {
    recorders_installed = recorders_installed && tower_troop_recorder_site_installed(image, site);
  }
  // A stamp audit is not a producer. Clear a stale claim; the binder sets this
  // bit only after the four full-entry slots and continuations verify.
  g_tower_troop_runtime_hooks_installed.store(false, std::memory_order_release);
  g_tower_troop_runtime_native_hooks_installed = false;
  return recorders_installed;
}
