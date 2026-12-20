// Includes code adapted from FL Royale and FirstLight CR (Apache-2.0).
// Modified for the FL Royale iOS port.

// iOS port of Android native_runner/probe/remaining_runtime_telemetry.inc
// (247-2338) and remaining_runtime_layout.h:124-126.
//
// The Android producer hooks native resource/area/tower/transform call sites.
// The pinned iOS image has no callback-slot ABI at those entries (split
// prologues; runtime __TEXT patching is forbidden), so the port keeps the
// pointer-free contracts that the observation boundary can prove: kind and
// transform labels, caller/vtable arithmetic, the area-eligibility cache, the
// lifetime store, area/tower identity predicates, the ring epoch and the
// envelope encoder. Units that need a synchronous native-call context
// (spawn provenance, remove brackets, fixed-point resource bridges) are
// recorded as external integration dependencies instead of being faked.
//
// Included inside probe_observe_telemetry.inc's anonymous namespace.

// Exact area-effect field offsets used by the spawn/remove producers
// (Android remaining_runtime_layout.h:97-102).
#include "remaining_runtime_layout.h"
#include "probe_remaining_entry.h"

constexpr std::uint32_t kRemainingRuntimeRingCapacity = 4096;
constexpr std::uint32_t kRemainingLifetimeEntryCapacity = 4096;
constexpr std::uint32_t kRemainingAreaEligibilityCacheCapacity = 1024;
constexpr std::size_t kRemainingAreaTickSpawnDepth = 16;
constexpr std::size_t kRemainingPendingRemovalCapacity = 256;
// Android 22 / 23: the pending SpawnAttach table and the remove bracket depth.
constexpr std::size_t kRemainingPendingSpawnAttachCapacity = 128;
constexpr std::size_t kRemainingRemoveDepth = 64;
constexpr std::size_t kRemainingPendingActionSpawnCapacity = 512;
// kRemainingRuntimeUnset / kRemainingRuntimeGlobalIdUnset and
// RemainingTransformKind are declared with the record carrier in
// probe_observe_telemetry.inc before this fragment is included.
static_assert((kRemainingAreaEligibilityCacheCapacity & (kRemainingAreaEligibilityCacheCapacity - 1)) == 0);

// Install/binding state (Android 188-195). Defined before first use.
bool g_remaining_attested = false;
bool g_remaining_area_damage_hook_installed = false;
bool g_remaining_installed_state = false;

// C19-B: definitions live below; telemetry_observe_capture() (compiled before
// this fragment) calls them for the epoch-begin provider refresh.
void remaining_refresh_installed_state();
void mark_remaining_runtime_shared_hooks_bound(bool area_lifecycle, bool tower_aggro, bool tower_activation,
                                               bool lifetime);
bool remaining_recorder_sites_installed(std::uint32_t first, std::uint32_t last);
bool verify_remaining_runtime_shared_hook_dependencies();
bool remaining_install_eligibility_carrier();
bool install_remaining_entry_carriers();
bool remaining_carrier_row_attested(std::uint32_t index);
bool remaining_combat_carrier_row_installed(std::uint32_t index);

// Android 22-26 / 212-213: the ActionWait native bracket and the two phase
// observer bindings that the original phase hooks call. The iOS lane had
// only observation predicates; B04 supplies the native call sites at the
// real entry (phase pre/original/post and ActionWait push/original/pop).
constexpr std::size_t kRemainingActionWaitDepth = 16;
thread_local const void *g_remaining_action_wait_stack[kRemainingActionWaitDepth];
thread_local std::size_t g_remaining_action_wait_depth = 0;

using RemainingActionDispatchObserver = void (*)(const void *, const void *, const void *,
                                                std::uint64_t);
using RemainingTowerAggroObserver = void (*)(const void *, const void *, const void *, bool);
using RemainingBuffAddedObserver = void (*)(const void *, const void *);
std::atomic<RemainingActionDispatchObserver> g_phase_remaining_action_observer{nullptr};
std::atomic<RemainingTowerAggroObserver> g_phase_remaining_tower_aggro_observer{nullptr};
// Android phase_runtime_telemetry.inc:164 defines this pointer and no
// assignment exists anywhere in the original tree (install binds only the
// action and tower-aggro observers at remaining:2325-2326). Keeping the
// always-null pointer reproduces the original observable no-op instead of
// inventing a provider. B04's buff pre reads it once, exactly like Android
// 652-653.
std::atomic<RemainingBuffAddedObserver> g_phase_remaining_buff_added_observer{nullptr};
// Android 247-283: the wire label is a direct function of the record's raw
// kind. RemainingRawKind is declared with the record carrier so producers and
// the envelope writer share one numbering family.
[[maybe_unused]] const char *remaining_raw_kind_label(RemainingRawKind kind) {
  switch (kind) {
    case RemainingRawKind::AreaCreate: return "area_create";
    case RemainingRawKind::AreaExpire: return "area_expire";
    case RemainingRawKind::ResourceDelta: return "resource_delta";
    case RemainingRawKind::TowerAggroAcquire: return "tower_aggro_acquire";
    case RemainingRawKind::TowerAggroChange: return "tower_aggro_change";
    case RemainingRawKind::TowerAggroLose: return "tower_aggro_lose";
    case RemainingRawKind::TowerActivate: return "tower_activate";
    case RemainingRawKind::LifetimeSpawn: return "lifetime_spawn";
    case RemainingRawKind::LifetimeDespawn: return "lifetime_despawn";
    case RemainingRawKind::Transform: return "transform";
    case RemainingRawKind::SpawnAttach: return "spawn_attach";
    case RemainingRawKind::AreaDamageEligibility: return "area_damage_eligibility";
    case RemainingRawKind::AreaRelationParent: return "area_relation_parent";
    case RemainingRawKind::AreaRelationFollow: return "area_relation_follow";
    case RemainingRawKind::AreaRelationRelated: return "area_relation_related";
    case RemainingRawKind::AreaActionSpawn: return "area_action_spawn";
  }
  return "unknown";
}

// Android 285-297.
const char *remaining_resource_cause_label(const char *cause) {
  if (cause == nullptr) return "none";
  if (std::strcmp(cause, "periodic") == 0) return "periodic";
  if (std::strcmp(cause, "death_owner") == 0) return "death_owner";
  if (std::strcmp(cause, "death_opponent") == 0) return "death_opponent";
  return "none";
}

// Android 299-309.
const char *remaining_transform_kind_label(RemainingTransformKind kind) {
  switch (kind) {
    case RemainingTransformKind::Character: return "character";
    case RemainingTransformKind::Projectile: return "projectile";
    case RemainingTransformKind::None: break;
  }
  return "none";
}

// Android 311-314.
[[maybe_unused]] std::uint64_t remaining_caller_offset(std::uint64_t address, std::uint64_t image_base) {
  return address == 0 || image_base == 0 || address < image_base ? 0 : address - image_base;
}

// Android 316-322.
[[maybe_unused]] std::uint64_t remaining_vtable_offset(std::uint64_t object) {
  if (object == 0) return 0;
  std::uint64_t vtable = 0;
  if (!read_u64(object, &vtable) || vtable == 0) return 0;
  std::int64_t offset = 0;
  if (!image_offset(vtable, &offset)) return 0;
  return static_cast<std::uint64_t>(offset);
}

// Resolve an attested iOS image-relative anchor. Every vtable/caller compare
// below uses this domain; the address/vtable constants in
// remaining_runtime_layout.h and phase_runtime_layout.h are the Android
// authority and are never compared against a measured iOS offset.
[[maybe_unused]] bool remaining_anchor_offset(const char *name, std::uint64_t *offset) {
  return name != nullptr && offset != nullptr && telemetry_anchor_value(name, offset) &&
         *offset != 0;
}

// Defined below; the area-relation body (Android 668-671) needs the same
// read-only region probe that Android's process_range_is_readable() uses.
[[maybe_unused]] bool remaining_range_readable(const void *pointer, std::size_t size);


// Android 324-329.
void remaining_lock(std::atomic_flag &lock) {
  while (lock.test_and_set(std::memory_order_acquire)) {
  }
}
void remaining_unlock(std::atomic_flag &lock) { lock.clear(std::memory_order_release); }

// Android 331-364. The fast epoch is the capture identity that the ring
// already holds; the Android armed/enabled globals are the ring's installed
// state on iOS.
bool remaining_area_eligibility_fast_epoch(std::uint64_t *generation, std::uint64_t *state_epoch) {
  if (generation == nullptr || state_epoch == nullptr) return false;
  // Android 331-358: double-read the epoch around the generation load so a
  // torn lifecycle read cannot publish a (generation, epoch) pair that never
  // existed together, and require the installed/active boundary each attempt.
  for (int attempt = 0; attempt < 2; ++attempt) {
    const std::uint64_t epoch_before = observationEvents().remaining_ring.state_epoch.load(std::memory_order_acquire);
    const std::uint64_t current_generation = observationEvents().remaining_ring.generation.load(std::memory_order_acquire);
    const std::uint64_t epoch_after = observationEvents().remaining_ring.state_epoch.load(std::memory_order_acquire);
    if (epoch_before == 0 || epoch_before != epoch_after || current_generation == 0 ||
        !g_remaining_installed_state || !observationEvents().remaining_ring.active.load(std::memory_order_acquire)) {
      continue;
    }
    *generation = current_generation;
    *state_epoch = epoch_before;
    return true;
  }
  return false;
}

[[maybe_unused]] bool remaining_area_eligibility_fast_epoch_matches(std::uint64_t generation, std::uint64_t state_epoch) {
  std::uint64_t current_generation = 0, current_epoch = 0;
  return remaining_area_eligibility_fast_epoch(&current_generation, &current_epoch) &&
         current_generation == generation && current_epoch == state_epoch;
}

// Android 366-368.
[[maybe_unused]] bool remaining_attested_native_object_id(const TelemetryFact &fact, std::uint32_t *native_object_id) {
  if (native_object_id == nullptr || !fact.present) return false;
  *native_object_id = static_cast<std::uint32_t>(fact.native_object_id);
  return *native_object_id != 0;
}

// Android 366-368 over the native pointer: the fast proof reads the id
// directly and has no manager argument (Android's attested accessor takes the
// object pointer). The readability check is the port's mechanism substitution
// for Android's direct load.
[[maybe_unused]] std::uint32_t remaining_attested_native_object_id(const void *object) {
  if (object == nullptr) return 0;
  if (!remaining_range_readable(object, cr_remaining_runtime::kObjectNativeIdOffset + sizeof(std::uint32_t))) {
    return 0;
  }
  std::uint32_t value = 0;
  if (!read_u32(reinterpret_cast<std::uint64_t>(object) + cr_remaining_runtime::kObjectNativeIdOffset, &value)) {
    return 0;
  }
  return value;
}
// Android 370-387.
[[maybe_unused]] bool remaining_fast_native_object_id(const TelemetryFact &fact, bool allow_null, std::uint32_t *native_object_id) {
  if (native_object_id == nullptr) return false;
  *native_object_id = 0;
  if (!fact.present) return allow_null;
  if (fact.native_object_id == 0) return false;
  *native_object_id = static_cast<std::uint32_t>(fact.native_object_id);
  return true;
}

// Android 396-488 (area eligibility cache). Keyed by measured object ids and
// the observation epoch; never stores a native pointer on the wire.
struct RemainingAreaEligibilityCacheEntry {
  bool valid = false;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::uint32_t subject_native_object_id = 0;
  std::uint32_t source_native_object_id = 0;
  std::int32_t option = 0;
  bool result = false;
  std::uintptr_t subject_pointer = 0;
  std::uintptr_t source_pointer = 0;
};

::crprobe::replay::WorldLocal<RemainingAreaEligibilityCacheEntry[kRemainingAreaEligibilityCacheCapacity]> g_remaining_area_eligibility_cache;
::crprobe::replay::WorldLocal<std::uint64_t> g_remaining_area_eligibility_cache_generation;
::crprobe::replay::WorldLocal<std::uint64_t> g_remaining_area_eligibility_cache_state_epoch;
::crprobe::replay::WorldLocal<std::size_t> g_remaining_area_eligibility_cache_eviction_cursor;
std::atomic_flag g_remaining_area_eligibility_cache_lock = ATOMIC_FLAG_INIT;

void remaining_area_eligibility_cache_refresh_locked(std::uint64_t generation, std::uint64_t state_epoch) {
  if (g_remaining_area_eligibility_cache_generation.get() == generation &&
      g_remaining_area_eligibility_cache_state_epoch.get() == state_epoch) {
    return;
  }
  for (RemainingAreaEligibilityCacheEntry &entry : g_remaining_area_eligibility_cache.get()) entry = {};
  g_remaining_area_eligibility_cache_generation.get() = generation;
  g_remaining_area_eligibility_cache_state_epoch.get() = state_epoch;
  g_remaining_area_eligibility_cache_eviction_cursor.get() = 0;
}

std::size_t remaining_area_eligibility_cache_hash(std::uintptr_t subject_pointer, std::uintptr_t source_pointer,
                                                  std::int32_t option) {
  std::uint64_t value = static_cast<std::uint64_t>(subject_pointer) * UINT64_C(0x9e3779b185ebca87);
  value ^= static_cast<std::uint64_t>(source_pointer) * UINT64_C(0xc2b2ae3d27d4eb4f);
  value ^= static_cast<std::uint32_t>(option);
  value ^= value >> 33;
  return static_cast<std::size_t>(value) & (kRemainingAreaEligibilityCacheCapacity - 1);
}

bool remaining_area_eligibility_cache_key_matches(const RemainingAreaEligibilityCacheEntry &entry,
                                                  std::uint64_t generation, std::uint64_t state_epoch,
                                                  std::uintptr_t subject_pointer, std::uintptr_t source_pointer,
                                                  std::int32_t option) {
  return entry.valid && entry.generation == generation && entry.state_epoch == state_epoch &&
         entry.subject_pointer == subject_pointer && entry.source_pointer == source_pointer && entry.option == option;
}

[[maybe_unused]] RemainingAreaEligibilityCacheEntry *remaining_area_eligibility_cache_find_locked(std::uint64_t generation,
                                                                                std::uint64_t state_epoch,
                                                                                std::uintptr_t subject_pointer,
                                                                                std::uintptr_t source_pointer,
                                                                                std::int32_t option) {
  const std::size_t start = remaining_area_eligibility_cache_hash(subject_pointer, source_pointer, option);
  for (std::size_t step = 0; step < kRemainingAreaEligibilityCacheCapacity; ++step) {
    RemainingAreaEligibilityCacheEntry &entry =
        g_remaining_area_eligibility_cache.get()[(start + step) & (kRemainingAreaEligibilityCacheCapacity - 1)];
    if (remaining_area_eligibility_cache_key_matches(entry, generation, state_epoch, subject_pointer, source_pointer,
                                                     option)) {
      return &entry;
    }
  }
  return nullptr;
}

[[maybe_unused]] RemainingAreaEligibilityCacheEntry *remaining_area_eligibility_cache_store_slot_locked(std::uintptr_t subject_pointer,
                                                                                      std::uintptr_t source_pointer,
                                                                                      std::int32_t option) {
  const std::size_t start = remaining_area_eligibility_cache_hash(subject_pointer, source_pointer, option);
  for (std::size_t step = 0; step < kRemainingAreaEligibilityCacheCapacity; ++step) {
    RemainingAreaEligibilityCacheEntry &entry =
        g_remaining_area_eligibility_cache.get()[(start + step) & (kRemainingAreaEligibilityCacheCapacity - 1)];
    if (!entry.valid) return &entry;
  }
  RemainingAreaEligibilityCacheEntry &evicted =
      g_remaining_area_eligibility_cache.get()[g_remaining_area_eligibility_cache_eviction_cursor.get() %
                                         kRemainingAreaEligibilityCacheCapacity];
  g_remaining_area_eligibility_cache_eviction_cursor.get() =
      (g_remaining_area_eligibility_cache_eviction_cursor.get() + 1) % kRemainingAreaEligibilityCacheCapacity;
  return &evicted;
}

[[maybe_unused]] void remaining_area_eligibility_cache_invalidate_pointer(std::uintptr_t object) {
  if (object == 0) return;
  remaining_lock(g_remaining_area_eligibility_cache_lock);
  for (RemainingAreaEligibilityCacheEntry &entry : g_remaining_area_eligibility_cache.get()) {
    if (entry.valid && (entry.subject_pointer == object || entry.source_pointer == object)) entry = {};
  }
  remaining_unlock(g_remaining_area_eligibility_cache_lock);
}

[[maybe_unused]] void remaining_area_eligibility_cache_invalidate(std::uint64_t generation, std::uint64_t state_epoch,
                                                 std::uint32_t native_object_id) {
  if (native_object_id == 0) return;
  remaining_lock(g_remaining_area_eligibility_cache_lock);
  if (g_remaining_area_eligibility_cache_generation.get() == generation &&
      g_remaining_area_eligibility_cache_state_epoch.get() == state_epoch) {
    for (RemainingAreaEligibilityCacheEntry &entry : g_remaining_area_eligibility_cache.get()) {
      if (entry.valid &&
          (entry.subject_native_object_id == native_object_id || entry.source_native_object_id == native_object_id)) {
        entry = {};
      }
    }
  }
  remaining_unlock(g_remaining_area_eligibility_cache_lock);
}

// Android 490-507 (object data/global id).
bool remaining_object_data_global_id(const ObjectView &object, std::int32_t *result) {
  if (result == nullptr || object.address == 0) return false;
  // Canonical Android helpers (probe_observe_entities.cpp:1197-1211) own the
  // offsets: kObjectDataOffset 0x48 then kLogicDataGlobalIdOffset 0x40.
  const std::uint64_t data = remaining_object_data(static_cast<std::uint64_t>(object.address));
  return data != 0 && remaining_data_global_id(data, result);
}

// Android 512-519 / remaining_runtime_layout.h:124-126. Requires the validated/present fact and classifies on the measured runtime vtable (Android 316-322), not a sampled kind.
[[maybe_unused]] bool remaining_exact_area_effect(const ObjectView &object, std::uint64_t *vtable_offset) {
  if (vtable_offset != nullptr) *vtable_offset = 0;
  if (!object.object_kind_known || !object.object_vptr_ok || object.address == 0) return false;
  if (!telemetry_make_fact(object).present || object.native_object_id <= 0) return false;
  const std::uint64_t measured_vtable = remaining_vtable_offset(object.address); if (measured_vtable == 0) return false;
  if (vtable_offset != nullptr) *vtable_offset = measured_vtable;
  // Build-order lock (B05-I01): the unqualified name resolves to the phase
  // lane's anchor-backed reader (probe_phase_runtime_telemetry_runtime.inc:402),
  // which is included before this fragment in the same anonymous namespace.
  // The qualified form pins that resolution; cr_remaining_runtime::exact_
  // area_effect_object compares the Android wire constant 0x0189c2e8 and
  // would reject every measured iOS area.
  return ::crprobe::exact_area_effect_object(object.object_kind, measured_vtable);
}

// Android 713-716.
struct RemainingRemovalCapture {
  bool validated = false;
  bool exact_area_effect = false;
  std::uintptr_t object_pointer = 0;
  std::uint32_t native_object_id = 0;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int64_t tick = -1;
  TelemetryFact entity;
  std::uint64_t runtime_vtable_offset = 0;
  std::int32_t data_global_id = kRemainingRuntimeGlobalIdUnset;
  std::int32_t area_remaining_life_ms = kRemainingRuntimeUnset;
};

struct RemainingLifetimeEntry {
  bool active = false;
  RemainingRemovalCapture capture;
};

// Android 121-128: a declared SpawnAttach source waits for the committed
// child spawn. The iOS observation boundary has no CombatCaptureContext, so
// the identity fields the reconcile pass needs are stored directly.
struct RemainingPendingSpawnAttach {
  bool active = false;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int64_t tick = -1;
  const void *source_pointer = nullptr;
  std::uint32_t source_native_object_id = 0;
  const void *child_pointer = nullptr;
  std::uint32_t child_native_object_id = 0;
  std::int32_t child_data_global_id = kRemainingRuntimeGlobalIdUnset;
};

// Android 159-173: the declared ActionSpawnToLocation mode-1 source. The
// Android producer keeps it on a TLS stack pushed by the execute hook; the
// iOS lane has no such hook, so the context is an explicit input of the
// mode-1 child-create bridge.
struct RemainingActionSpawnContext {
  bool active = false;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int64_t tick = -1;
  const void *source_pointer = nullptr;
  std::uint32_t source_native_object_id = 0;
  TelemetryFact source;
  std::uint64_t source_vtable_offset = 0;
  std::int32_t source_data_global_id = kRemainingRuntimeGlobalIdUnset;
  std::int32_t action_data_global_id = kRemainingRuntimeGlobalIdUnset;
  std::int32_t expected_child_data_global_id = kRemainingRuntimeGlobalIdUnset;
  std::int32_t action_mode = -1;
};

::crprobe::replay::WorldLocal<RemainingLifetimeEntry[kRemainingLifetimeEntryCapacity]> g_remaining_tracked_lifetimes;
std::atomic_flag g_remaining_tracked_lifetime_lock = ATOMIC_FLAG_INIT;

// Android 146-160 / 214-215: bounded private context for an exact
// LogicAreaEffectObject tick. The iOS observation boundary has no
// CombatCaptureContext, so the identity fields the consumer needs are
// stored directly instead of copying the whole Capture.
struct RemainingAreaTickSpawnContext {
  bool active = false;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int64_t tick = -1;
  const void *area_pointer = nullptr;
  std::uint32_t area_native_object_id = 0;
  std::int32_t area_data_global_id = kRemainingRuntimeGlobalIdUnset;
  std::uint64_t area_vtable_offset = 0;
  TelemetryFact area;
};

thread_local RemainingAreaTickSpawnContext g_remaining_area_tick_spawn_stack[kRemainingAreaTickSpawnDepth];
thread_local std::size_t g_remaining_area_tick_spawn_depth = 0;

// Android 196-203: the pending-removal table defers despawn publication
// until the public object vector proves the captured identity disappeared.
::crprobe::replay::WorldLocal<RemainingLifetimeEntry[kRemainingPendingRemovalCapacity]> g_remaining_pending_removals;
std::atomic_flag g_remaining_pending_removal_lock = ATOMIC_FLAG_INIT;

// Android 200-201: the pending SpawnAttach table.
::crprobe::replay::WorldLocal<RemainingPendingSpawnAttach[kRemainingPendingSpawnAttachCapacity]> g_remaining_pending_spawn_attaches;
std::atomic_flag g_remaining_pending_spawn_attach_lock = ATOMIC_FLAG_INIT;

// Android 210: the remove bracket stack. Android opens it in the native
// remove observer; the iOS lane opens and closes it inside one measured
// despawn observation (see remaining_runtime_begin_remove).
thread_local RemainingRemovalCapture g_remaining_remove_stack[kRemainingRemoveDepth];
thread_local std::size_t g_remaining_remove_depth = 0;
// The last opened remove bracket identity. iOS has no ambient
// CombatCaptureContext, so the underflow reject (Android 1233-1238) names
// the context recorded by remaining_runtime_begin_remove instead of being
// a silent no-op.
thread_local std::uint64_t g_remaining_remove_generation = 0;
thread_local std::uint64_t g_remaining_remove_state_epoch = 0;
thread_local std::int64_t g_remaining_remove_tick = -1;
thread_local bool g_remaining_remove_context_valid = false;

// Android 169-180 / 202-204: the ActionSpawnToLocation causal bridge stores
// a bounded pending table; the spawn commit consumes each entry exactly once.
struct RemainingPendingActionSpawn {
  bool active = false;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int64_t tick = -1;
  const void *source_pointer = nullptr;
  std::uint32_t source_native_object_id = 0;
  TelemetryFact source;
  std::uint64_t source_vtable_offset = 0;
  std::int32_t source_data_global_id = kRemainingRuntimeGlobalIdUnset;
  std::int32_t action_data_global_id = kRemainingRuntimeGlobalIdUnset;
  const void *child_pointer = nullptr;
};

::crprobe::replay::WorldLocal<RemainingPendingActionSpawn[kRemainingPendingActionSpawnCapacity]> g_remaining_pending_action_spawns;
std::atomic_flag g_remaining_pending_action_spawn_lock = ATOMIC_FLAG_INIT;

// The observation capture is this TU's public object vector: pointer
// membership is exact measured address equality, never an id or slot guess.
const ObjectView *remaining_object_at_address(const Capture &capture, std::uintptr_t address) {
  if (address == 0) return nullptr;
  for (std::uint32_t index = 0; index < capture.count; ++index) {
    if (static_cast<std::uintptr_t>(capture.objects[index].address) == address) return &capture.objects[index];
  }
  return nullptr;
}

// Android 713-716: generation, epoch, object pointer and native identity.
bool remaining_same_lifetime(const RemainingRemovalCapture &left, const RemainingRemovalCapture &right) {
  return left.generation == right.generation && left.state_epoch == right.state_epoch &&
         left.object_pointer == right.object_pointer &&
         left.entity.native_object_id == right.entity.native_object_id;
}

// Android 720-738.
template <std::size_t Capacity>
bool remaining_store_lifetime(const RemainingRemovalCapture &capture, RemainingLifetimeEntry (&entries)[Capacity],
                              std::atomic_flag &lock) {
  remaining_lock(lock);
  RemainingLifetimeEntry *available = nullptr;
  for (auto &entry : entries) {
    if (entry.active && remaining_same_lifetime(entry.capture, capture)) {
      remaining_unlock(lock);
      return true;
    }
    if (!entry.active && available == nullptr) available = &entry;
  }
  if (available != nullptr) {
    available->active = true;
    available->capture = capture;
  }
  remaining_unlock(lock);
  return available != nullptr;
}

template <std::size_t Capacity>
void remaining_reconcile_lifetimes(const Capture &observation, RemainingLifetimeEntry (&entries)[Capacity],
                                   std::atomic_flag &lock);

// Android 563-602. The native publisher and both rich observation paths use
// this transition to commit the same epoch. Arm the retained window in that
// commit, including when the first publisher runs before any observation.
void remaining_refresh_epoch(std::uint64_t generation, std::uint64_t state_epoch) {
  if (observationEvents().remaining_ring.identity(generation, state_epoch)) return;
  if (observationEvents().remaining_ring.epoch_lock.test_and_set(std::memory_order_acquire)) {
    observationEvents().remaining_ring.rejected.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  if (!observationEvents().remaining_ring.identity(generation, state_epoch)) {
    observationEvents().remaining_ring.resetting.store(true, std::memory_order_release);
    while (observationEvents().remaining_ring.publishers.load(std::memory_order_acquire) != 0) {
      // Finish publication under the previous owner before resetting its window.
    }
    observationEvents().remaining_ring.active.store(false, std::memory_order_release);
    remaining_lock(g_remaining_tracked_lifetime_lock);
    for (RemainingLifetimeEntry &entry : g_remaining_tracked_lifetimes.get()) entry = {};
    remaining_unlock(g_remaining_tracked_lifetime_lock);
    remaining_lock(g_remaining_pending_removal_lock);
    for (RemainingLifetimeEntry &pending : g_remaining_pending_removals.get()) pending = {};
    remaining_unlock(g_remaining_pending_removal_lock);
    remaining_lock(g_remaining_pending_spawn_attach_lock);
    for (RemainingPendingSpawnAttach &pending : g_remaining_pending_spawn_attaches.get()) pending = {};
    remaining_unlock(g_remaining_pending_spawn_attach_lock);
    remaining_lock(g_remaining_pending_action_spawn_lock);
    for (RemainingPendingActionSpawn &pending : g_remaining_pending_action_spawns.get()) pending = {};
    remaining_unlock(g_remaining_pending_action_spawn_lock);
    const std::uint64_t first = observationEvents().remaining_ring.next_sequence.load(std::memory_order_acquire);
    observationEvents().remaining_ring.epoch_first.store(first, std::memory_order_release);
    observationEvents().remaining_ring.oldest_retained.store(first, std::memory_order_release);
    observationEvents().remaining_ring.overflow.store(0, std::memory_order_release);
    observationEvents().remaining_ring.rejected.store(0, std::memory_order_release);
    observationEvents().remaining_ring.state_epoch.store(state_epoch, std::memory_order_release);
    observationEvents().remaining_ring.generation.store(generation, std::memory_order_release);
    observationEvents().remaining_ring.active.store(true, std::memory_order_release);
    observationEvents().remaining_ring.resetting.store(false, std::memory_order_release);
  }
  observationEvents().remaining_ring.epoch_lock.clear(std::memory_order_release);
}

// Android 604-614. Refresh, emit the source-line diagnostic with tick and ring identity, then count the rejection.
void remaining_reject_impl(std::uint64_t generation, std::uint64_t state_epoch, std::int64_t tick,
                           std::int32_t source_line) {
  // Android remaining_reject(nullptr) skips the epoch refresh and logs
  // tick=-1/generation=0; a real capture never carries generation 0.
  if (generation != 0 || state_epoch != 0) {
    remaining_refresh_epoch(generation, state_epoch);
  }
  CRPROBE_LOGE("remaining reject line=%d tick=%lld generation=%llu stateEpoch=%llu",
               static_cast<int>(source_line), static_cast<long long>(tick),
               static_cast<unsigned long long>(generation), static_cast<unsigned long long>(state_epoch));
  observationEvents().remaining_ring.rejected.fetch_add(1, std::memory_order_relaxed);
}

// Android 521-551 (area-effect tick spawn scope). Rejects an unvalidated /
// non-area object, derives the data global id and the measured vtable, then
// pushes a bounded TLS scope that Android's nested-spawn consumer reads.
[[maybe_unused]] bool remaining_area_tick_spawn_context_push(const Capture &capture, const ObjectView &area) {
  std::uint64_t area_vtable_offset = 0;
  if (!remaining_exact_area_effect(area, &area_vtable_offset)) return false;
  std::int32_t area_data_global_id = kRemainingRuntimeGlobalIdUnset;
  if (!remaining_object_data_global_id(area, &area_data_global_id)) return false;
  if (g_remaining_area_tick_spawn_depth >= kRemainingAreaTickSpawnDepth) {
    remaining_reject_impl(static_cast<std::uint64_t>(capture.generation),
                          static_cast<std::uint64_t>(capture.state_epoch), capture.tick, 539);
    return false;
  }
  RemainingAreaTickSpawnContext &pending = g_remaining_area_tick_spawn_stack[g_remaining_area_tick_spawn_depth++];
  pending.active = true;
  pending.generation = static_cast<std::uint64_t>(capture.generation);
  pending.state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  pending.tick = capture.tick;
  pending.area_pointer = reinterpret_cast<const void *>(area.address);
  pending.area_native_object_id = static_cast<std::uint32_t>(area.native_object_id);
  pending.area_data_global_id = area_data_global_id;
  pending.area_vtable_offset = area_vtable_offset;
  pending.area = telemetry_make_fact(area);
  return true;
}

// Android 553-561. The Android hook wraps the native AEO tick with the scope
// above and always calls the original. On iOS the only build-time callback
// slot for that entry (0x607cec) is owned by probe_combat_eta.cpp's
// combat_area_effect_tick_hook, so this adapted body has no install or caller
// in the telemetry lane (see CU-000482 evidence).
using RemainingAreaEffectTick = void (*)(void *);
RemainingAreaEffectTick g_original_remaining_area_effect_tick = nullptr;

[[maybe_unused]] void remaining_area_effect_tick_hook(void *area, const Capture &capture,
                                                      const ObjectView &area_view) {
  // iOS has no original-entry pointer: the Android hook's tail call has no
  // legal equivalent. Calling the empty slot would trap (CU-000482), so the
  // body fails closed before it pushes the area-tick scope.
  if (g_original_remaining_area_effect_tick == nullptr) return;
  const bool pushed = remaining_area_tick_spawn_context_push(capture, area_view);
  g_original_remaining_area_effect_tick(area);
  if (!pushed) {
    return;
  }
  --g_remaining_area_tick_spawn_depth;
  g_remaining_area_tick_spawn_stack[g_remaining_area_tick_spawn_depth] = {};
}

// Android 616-633. Vector validity is the measured observation vector; the
// iOS public object vector is the same capture, so membership is exact
// address equality, not native-id equality (a recycled object can reuse an id).
bool remaining_object_is_committed(const Capture &capture, const void *object,
                                   bool *object_vector_valid) {
  if (object_vector_valid == nullptr) return false;
  *object_vector_valid = capture.count > 0;
  if (object == nullptr) return false;
  const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(object);
  for (std::uint32_t index = 0; index < capture.count; ++index) {
    if (static_cast<std::uintptr_t>(capture.objects[index].address) == address) {
      return capture.objects[index].address != 0;
    }
  }
  return false;
}

// Android 389-394. The observation context is current when the tick is a
// measured value, no lifecycle reset is draining the ring, and the ring still
// holds the same identity.
bool remaining_capture_context_still_current(std::uint64_t generation, std::uint64_t state_epoch,
                                             std::int32_t tick) {
  if (tick < 0) return false;
  if (observationEvents().remaining_ring.resetting.load(std::memory_order_acquire)) return false;
  return observationEvents().remaining_ring.identity(generation, state_epoch) &&
         observationEvents().remaining_ring.next_sequence.load(std::memory_order_acquire) > 0;
}

// Android 636-645.
TelemetryRemainingEvent remaining_base_record(const Capture &capture, RemainingRawKind kind,
                                              std::uint64_t hook_offset, std::uint64_t caller_offset = 0) {
  TelemetryRemainingEvent record;
  record.generation = static_cast<std::uint64_t>(capture.generation);
  record.state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  record.tick = capture.tick;
  record.kind = kind;
  record.hook_offset = hook_offset;
  record.caller_offset = caller_offset;
  return record;
}

// Android 647-664. The Android publisher has no still-current gate: the
// record's own context is the only identity, the epoch refresh commits it,
// and the by-value ring publish admits it. Keeping the observation-only
// still-current test here dropped every native record produced before the
// process' first observation, which Android retains (B05/R1).
std::uint64_t publish_remaining_record(TelemetryRemainingEvent record) {
  remaining_refresh_epoch(record.generation, record.state_epoch);
  const std::uint64_t sequence = telemetry_ring_publish_record(observationEvents().remaining_ring, record.generation, record.state_epoch,
                                                               record);
  return sequence;
}

// Android 740-755.
void remaining_track_committed_lifetime(const Capture &capture, const ObjectView &object, bool exact_area_effect,
                                        std::int32_t area_remaining_life_ms) {
  RemainingRemovalCapture removal;
  removal.validated = true;
  removal.exact_area_effect = exact_area_effect;
  removal.object_pointer = static_cast<std::uintptr_t>(object.address);
  removal.native_object_id = static_cast<std::uint32_t>(object.native_object_id);
  removal.generation = static_cast<std::uint64_t>(capture.generation);
  removal.state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  removal.tick = capture.tick;
  removal.entity = telemetry_make_fact(object);
  removal.runtime_vtable_offset = static_cast<std::uint64_t>(object.object_vptr_offset);
  removal.data_global_id = kRemainingRuntimeGlobalIdUnset;
  (void)remaining_object_data_global_id(object, &removal.data_global_id);
  removal.area_remaining_life_ms = area_remaining_life_ms;
  if (!remaining_store_lifetime(removal, g_remaining_tracked_lifetimes.get(), g_remaining_tracked_lifetime_lock)) {
    remaining_reject_impl(removal.generation, removal.state_epoch, removal.tick, 752);
  }
}

// Android 667-711 (area relations). Publish each relation edge whose pointer
// resolves to a committed object in the same observation vector. A pointer
// outside the vector is skipped exactly like Android's
// `object_vector_valid && !committed` branch; a self relation stays
// fail-closed.
void remaining_publish_area_relations(const Capture &capture, const ObjectView &area,
                                      const TelemetryFact &area_fact, std::uint64_t area_vtable_offset) {
  if (area.address == 0) return;
  // Android 668-671: the relation slots must be readable as one bounded
  // area block before any pointer is trusted.
  if (!remaining_range_readable(reinterpret_cast<const void *>(area.address),
                                cr_remaining_runtime::kAreaEffectObjectRelatedTargetOffset +
                                    sizeof(void *))) {
    remaining_reject_impl(static_cast<std::uint64_t>(capture.generation),
                          static_cast<std::uint64_t>(capture.state_epoch), capture.tick, 668);
    return;
  }
  struct RelationInput {
    std::size_t offset;
    RemainingRawKind kind;
  };
  const RelationInput relations[] = {
      {cr_remaining_runtime::kAreaEffectObjectParentOffset, RemainingRawKind::AreaRelationParent},
      {cr_remaining_runtime::kAreaEffectObjectFollowTargetOffset, RemainingRawKind::AreaRelationFollow},
      {cr_remaining_runtime::kAreaEffectObjectRelatedTargetOffset, RemainingRawKind::AreaRelationRelated},
  };
  for (const RelationInput &relation : relations) {
    std::uint64_t pointer = 0;
    if (!read_u64(area.address + relation.offset, &pointer) || pointer == 0) continue;
    const ObjectView *target = nullptr;
    for (std::uint32_t index = 0; index < capture.count; ++index) {
      if (capture.objects[index].address == pointer) {
        target = &capture.objects[index];
        break;
      }
    }
    // Android 692-706: a target outside a readable object vector is a
    // non-relation and is skipped; an unreadable vector is a rejection.
    // The iOS membership proof is the measured capture vector, exactly at
    // the Android call position (Android :694).
    bool object_vector_valid = false;
    const bool committed =
        remaining_object_is_committed(capture, reinterpret_cast<const void *>(pointer), &object_vector_valid);
    const TelemetryFact target_fact = target != nullptr ? telemetry_make_fact(*target) : TelemetryFact{};
    if (target == nullptr || !target_fact.validated || !target_fact.present ||
        target_fact.native_object_id == area_fact.native_object_id) {
      // Android 691-706: a target outside a readable object vector is a
      // non-relation and is skipped; an unreadable vector, a committed object
      // that failed validation and a self relation stay fail-closed.
      if (object_vector_valid && !committed) continue;
      remaining_reject_impl(static_cast<std::uint64_t>(capture.generation),
                            static_cast<std::uint64_t>(capture.state_epoch), capture.tick, 705);
      continue;
    }
    // Original Android producer offset (wire identity), not the iOS RVA.
    TelemetryRemainingEvent record =
        remaining_base_record(capture, relation.kind, cr_remaining_runtime::kCombatSpawnOffset);
    record.entity = area_fact;
    record.object_kind = area.object_kind;
    // Android 689-706: the wire carries the original area vtable offset; the
    // measured iOS RVA is a behavior input only.
    record.runtime_vtable_offset = static_cast<std::int64_t>(cr_remaining_runtime::kAreaEffectObjectVtableOffset);
    (void)area_vtable_offset;
    record.target = target_fact;
    // Android 708: area-relation publish is a complete-context path.
    record.complete_context = true;
    publish_remaining_record(record);
  }
}

// Android 824-926 (ActionSpawnToLocation provenance). The Android body stamps
// a CombatRawRecord and publishes AreaActionSpawn; the iOS observation
// boundary has no CombatRawRecord type, so the identical validated
// source/target identity is published directly as the AreaActionSpawn record.
bool remaining_runtime_apply_action_spawn_provenance(const Capture &capture, const ObjectView &object) {
  if (object.address == 0) return false;
  const std::uint64_t generation = static_cast<std::uint64_t>(capture.generation);
  const std::uint64_t state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  RemainingPendingActionSpawn pending;
  remaining_lock(g_remaining_pending_action_spawn_lock);
  for (RemainingPendingActionSpawn &candidate : g_remaining_pending_action_spawns.get()) {
    if (!candidate.active || candidate.child_pointer != reinterpret_cast<const void *>(object.address) ||
        candidate.generation != generation || candidate.state_epoch != state_epoch) {
      continue;
    }
    pending = candidate;
    candidate = {};
    break;
  }
  remaining_unlock(g_remaining_pending_action_spawn_lock);
  if (!pending.active) return false;
  if (reinterpret_cast<const void *>(object.address) == pending.source_pointer) {
    remaining_reject_impl(generation, state_epoch, capture.tick, 824);
    return true;
  }
  const ObjectView *live_source =
      remaining_object_at_address(capture, reinterpret_cast<std::uintptr_t>(pending.source_pointer));
  const TelemetryFact live_fact = live_source != nullptr ? telemetry_make_fact(*live_source) : TelemetryFact{};
  const std::uint64_t target_id = static_cast<std::uint64_t>(object.native_object_id);
  const bool live_source_identity_exact =
      live_source != nullptr && live_fact.validated && live_fact.present &&
      live_fact.native_object_id == pending.source_native_object_id && live_fact.native_object_id != target_id;
  const bool live_source_absent = live_source == nullptr || !live_fact.validated || !live_fact.present;
  const bool stored_source_exact =
      capture.tick == pending.tick && pending.source.validated && pending.source.present &&
      pending.source.native_object_id == pending.source_native_object_id &&
      pending.source.native_object_id != target_id && pending.source_vtable_offset != 0;
  if (!stored_source_exact || (!live_source_absent && !live_source_identity_exact)) {
    remaining_reject_impl(generation, state_epoch, capture.tick, 824);
    return true;
  }
  TelemetryFact source = live_fact;
  bool live_source_data_exact = false;
  if (live_source_identity_exact) {
    std::int32_t live_source_data_global_id = kRemainingRuntimeGlobalIdUnset;
    live_source_data_exact = remaining_object_data_global_id(*live_source, &live_source_data_global_id) &&
                             live_source_data_global_id == pending.source_data_global_id;
  }
  if (!live_source_data_exact) {
    // Android 887-899: the exact ActionSpawnToLocation entry fact stays
    // authoritative when the source data was consumed before the child
    // committed; the stored identity is admitted only by the same-tick
    // contract above.
    source = pending.source;
  }
  std::int32_t child_data_global_id = kRemainingRuntimeGlobalIdUnset;
  if (!remaining_object_data_global_id(object, &child_data_global_id)) {
    remaining_reject_impl(generation, state_epoch, capture.tick, 824);
    return true;
  }
  // The wire hookOffset is the original Android producer offset, the key
  // the response consumer uses; the iOS RVA is not a wire identity.
  TelemetryRemainingEvent record = remaining_base_record(
      capture, RemainingRawKind::AreaActionSpawn, cr_remaining_runtime::kActionSpawnToLocationExecuteOffset);
  record.entity = telemetry_make_fact(object);
  record.source = source;
  record.target = record.entity;
  record.object_kind = source.object_kind;
  record.runtime_vtable_offset = static_cast<std::int64_t>(pending.source_vtable_offset);
  // Android 920-923: ActionSpawnToLocation carries the child data id as
  // dataAfter, the action data id as configured, and complete context.
  record.data_after_global_id = child_data_global_id;
  record.configured_data_global_id = pending.action_data_global_id;
  record.complete_context = true;
  record.committed = true;
  publish_remaining_record(record);
  return true;
}

// Android 928-993 (area-tick nested spawn provenance). The exact Tick scope
// pushed by remaining_area_tick_spawn_context_push is the dynamic scope the
// ActionSpawn-to-location body consumes first.
void remaining_runtime_apply_area_tick_spawn_provenance(const Capture &capture, const ObjectView &object) {
  if (remaining_runtime_apply_action_spawn_provenance(capture, object)) return;
  if (object.address == 0 || g_remaining_area_tick_spawn_depth == 0) return;
  const RemainingAreaTickSpawnContext &pending =
      g_remaining_area_tick_spawn_stack[g_remaining_area_tick_spawn_depth - 1];
  const std::uint64_t generation = static_cast<std::uint64_t>(capture.generation);
  const std::uint64_t state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  if (!pending.active || reinterpret_cast<const void *>(object.address) == pending.area_pointer) return;
  if (pending.generation != generation || pending.state_epoch != state_epoch) {
    remaining_reject_impl(generation, state_epoch, capture.tick, 928);
    return;
  }
  const ObjectView *area =
      remaining_object_at_address(capture, reinterpret_cast<std::uintptr_t>(pending.area_pointer));
  if (area == nullptr) {
    remaining_reject_impl(generation, state_epoch, capture.tick, 928);
    return;
  }
  const TelemetryFact area_fact = telemetry_make_fact(*area);
  if (!area_fact.validated || !area_fact.present ||
      area_fact.native_object_id != pending.area_native_object_id ||
      area_fact.native_object_id == static_cast<std::uint64_t>(object.native_object_id) ||
      pending.area_vtable_offset == 0 ||
      remaining_vtable_offset(reinterpret_cast<std::uint64_t>(pending.area_pointer)) != pending.area_vtable_offset ||
      // iOS domain: pending.area_vtable_offset is the measured image-relative
      // offset; the Android cr_remaining_runtime::exact_area_effect_object()
      // constant (0x0189c2e8) can never match it.
      !::crprobe::exact_area_effect_object(area_fact.object_kind, pending.area_vtable_offset)) {
    remaining_reject_impl(generation, state_epoch, capture.tick, 928);
    return;
  }
  std::int32_t source_data_global_id = kRemainingRuntimeGlobalIdUnset;
  std::int32_t child_data_global_id = kRemainingRuntimeGlobalIdUnset;
  if (!remaining_object_data_global_id(*area, &source_data_global_id) ||
      !remaining_object_data_global_id(object, &child_data_global_id) ||
      source_data_global_id != pending.area_data_global_id) {
    remaining_reject_impl(generation, state_epoch, capture.tick, 928);
    return;
  }
  // Original Android producer offset (wire identity), not the iOS RVA.
  TelemetryRemainingEvent record = remaining_base_record(
      capture, RemainingRawKind::AreaActionSpawn, cr_remaining_runtime::kAreaEffectObjectTickOffset);
  record.entity = telemetry_make_fact(object);
  record.source = area_fact;
  record.target = record.entity;
  record.object_kind = area_fact.object_kind;
  // The AEO-tick wire identity is the original area vtable offset; the measured
  // iOS RVA stays a behavior input.
  record.runtime_vtable_offset = static_cast<std::int64_t>(cr_remaining_runtime::kAreaEffectObjectVtableOffset);
  // Android 988-991: nested area-tick spawn carries the child data id as
  // dataAfter, the area data id as configured, and complete context.
  record.data_after_global_id = child_data_global_id;
  record.configured_data_global_id = source_data_global_id;
  record.complete_context = true;
  record.committed = true;
  publish_remaining_record(record);
}


// Android 757-822 (committed spawn note). The observation boundary knows the
// committed object and its measured identity; the record is the same
// lifetime_spawn kind.
bool remaining_runtime_note_observed_spawn(const Capture &capture, const ObjectView &object) {
  if (!object.object_kind_known || object.native_object_id <= 0) return false;
  // Android 757-764: clear any prior proof for the address before it can
  // represent a recycled object with the same native ID.
  remaining_area_eligibility_cache_invalidate_pointer(static_cast<std::uintptr_t>(object.address));
  TelemetryRemainingEvent record =
      remaining_base_record(capture, RemainingRawKind::LifetimeSpawn, cr_remaining_runtime::kCombatSpawnOffset);
  record.entity = telemetry_make_fact(object);
  record.object_kind = object.object_kind;
  std::uint32_t attested_id = 0;
  if (!remaining_attested_native_object_id(record.entity, &attested_id)) return false;
  record.entity.native_object_id = attested_id;
  const std::uint64_t measured_vtable = object.address != 0 ? remaining_vtable_offset(object.address) : 0;
  record.runtime_vtable_offset = static_cast<std::int64_t>(measured_vtable != 0
                                                               ? measured_vtable
                                                               : static_cast<std::uint64_t>(object.object_vptr_offset));
  record.committed = true;
  // Android 784/788: committed spawn carries the measured data id as
  // dataAfter and publishes a complete context.
  std::int32_t data_after_global_id = kRemainingRuntimeGlobalIdUnset;
  (void)remaining_object_data_global_id(object, &data_after_global_id);
  record.data_after_global_id = data_after_global_id;
  record.complete_context = true;
  publish_remaining_record(record);
  const bool exact_area_effect = remaining_exact_area_effect(object, nullptr);
  std::int32_t area_remaining_life_ms = kRemainingRuntimeUnset;
  if (exact_area_effect) {
    std::uint32_t area_life = 0;
    if (read_u32(object.address + cr_remaining_runtime::kAreaEffectObjectRemainingLifeOffset, &area_life)) {
      area_remaining_life_ms =
          area_life <= 0x7fffffffu ? static_cast<std::int32_t>(area_life) : 0;
    }
    TelemetryRemainingEvent area = record;
    area.kind = RemainingRawKind::AreaCreate;
    // Android 793-803: AreaCreate carries the measured remaining life and
    // the original area vtable offset on the wire.
    area.runtime_vtable_offset = static_cast<std::int64_t>(cr_remaining_runtime::kAreaEffectObjectVtableOffset);
    area.area_remaining_life_ms = area_remaining_life_ms;
    publish_remaining_record(area);
    remaining_publish_area_relations(capture, object, record.entity,
                                     static_cast<std::uint64_t>(object.object_vptr_offset));
  }
  remaining_track_committed_lifetime(capture, object, exact_area_effect, area_remaining_life_ms);
  // The Android shared spawn observer hands the same committed object to the
  // spawn-provenance slot (Android 2317); on iOS the observation spawn edge
  // is that boundary.
  remaining_runtime_apply_area_tick_spawn_provenance(capture, object);
  return true;
}

// Android 1037-1046: clear every table entry that matches the capture.
template <std::size_t Capacity>
void remaining_clear_lifetime(const RemainingRemovalCapture &capture, RemainingLifetimeEntry (&entries)[Capacity],
                              std::atomic_flag &lock) {
  remaining_lock(lock);
  for (auto &entry : entries) {
    if (entry.active && remaining_same_lifetime(entry.capture, capture)) entry = {};
  }
  remaining_unlock(lock);
}

// Android 995-1034 (pre-remove capture). Android reads the live object before
// the provider enters native removal; the iOS producer boundary is the last
// observation that measured the object while it was still present, so the
// capture is taken from that measured snapshot (address, vtable, data global
// id and exact-area remaining life are recorded per observation).
bool remaining_runtime_capture_before_remove(const Capture &observation, const TelemetryPreviousObject &previous,
                                            RemainingRemovalCapture *result) {
  if (result == nullptr) return false;
  *result = {};
  if (observation.tick < 0 || !previous.used || previous.tick < 0) return false;
  result->generation = static_cast<std::uint64_t>(observation.generation);
  result->state_epoch = static_cast<std::uint64_t>(observation.state_epoch);
  result->tick = observation.tick;
  if (previous.last_address == 0 || !previous.last_fact.validated || !previous.last_fact.present ||
      previous.native_object_id <= 0) {
    remaining_reject_impl(result->generation, result->state_epoch, result->tick, 995);
    return false;
  }
  result->entity = previous.last_fact;
  result->native_object_id = static_cast<std::uint32_t>(previous.native_object_id);
  result->runtime_vtable_offset = previous.last_vtable_offset;
  result->object_pointer = static_cast<std::uintptr_t>(previous.last_address);
  // iOS domain: result->runtime_vtable_offset is the measured image-relative
  // offset, so classify it with the anchor-backed helper, never with the
  // Android cr_remaining_runtime::exact_area_effect_object() constant.
  result->exact_area_effect = ::crprobe::exact_area_effect_object(result->entity.object_kind, result->runtime_vtable_offset);
  result->data_global_id = previous.last_data_global_id;
  result->area_remaining_life_ms = previous.last_area_remaining_life_ms;
  result->validated = true;
  return true;
}

// Android 1048-1079 (confirmed remove). A begin-remove capture whose native
// removal returned with the object still present is deferred in the pending
// table; only the absence proof clears the tables and publishes the despawn.
void remaining_runtime_note_confirmed_remove(const RemainingRemovalCapture &capture, bool absent_after) {
  if (!capture.validated) return;
  if (!absent_after) {
    if (!remaining_store_lifetime(capture, g_remaining_pending_removals.get(), g_remaining_pending_removal_lock)) {
      remaining_reject_impl(capture.generation, capture.state_epoch, capture.tick, 1048);
    }
    return;
  }
  remaining_clear_lifetime(capture, g_remaining_tracked_lifetimes.get(), g_remaining_tracked_lifetime_lock);
  remaining_clear_lifetime(capture, g_remaining_pending_removals.get(), g_remaining_pending_removal_lock);
  // A cached proof is valid only while both native identities remain live in
  // this epoch. Invalidate every predicate involving the removed object
  // before its address or object ID can be reused.
  remaining_area_eligibility_cache_invalidate(capture.generation, capture.state_epoch, capture.native_object_id);
  TelemetryRemainingEvent record;
  record.generation = capture.generation;
  record.state_epoch = capture.state_epoch;
  record.tick = capture.tick;
  record.kind = RemainingRawKind::LifetimeDespawn;
  record.hook_offset = cr_remaining_runtime::kCombatRemoveOffset;
  record.entity = capture.entity;
  record.object_kind = capture.entity.object_kind;
  record.runtime_vtable_offset = static_cast<std::int64_t>(capture.runtime_vtable_offset);
  // Android 1069-1070/1077: despawn carries the pre-remove data id and a
  // complete context; the AreaExpire copy also carries the measured life.
  record.data_before_global_id = capture.data_global_id;
  record.complete_context = true;
  publish_remaining_record(record);
  if (!capture.exact_area_effect) return;
  TelemetryRemainingEvent area = record;
  area.kind = RemainingRawKind::AreaExpire;
  area.runtime_vtable_offset = static_cast<std::int64_t>(cr_remaining_runtime::kAreaEffectObjectVtableOffset);
  area.area_remaining_life_ms = capture.area_remaining_life_ms;
  publish_remaining_record(area);
}

// ---------------------------------------------------------------------------
// B05/E16: the observation context that proves absence and re-reads identity.
//
// Android reconciles the deferred lifetimes against the exact ObjectManager
// (combat_try_pointer_membership + capture_combat_entity, remaining
// :1098-1112). Rich serialization reconciles only when that manager matches.
// A diagnostic observed remove can also reconcile against its measured vector.
// ---------------------------------------------------------------------------
struct RemainingObservationContext {
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int32_t tick = -1;
  void *object_manager = nullptr;
  const Capture *capture = nullptr;
};

// Android capture_combat_entity over the explicit manager (the B04 accessor
// carries the same fields), projected into the wire fact.
bool remaining_native_fact(const void *object, void *object_manager, TelemetryFact *out) {
  if (out == nullptr) return false;
  *out = TelemetryFact{};
  if (object == nullptr || object_manager == nullptr) return false;
  CombatEntityCapture capture{};
  if (!telemetry_capture_combat_entity(object, object_manager, &capture)) return false;
  out->validated = capture.validated;
  out->present = capture.present;
  out->native_object_id = capture.native_object_id;
  out->owner = capture.owner;
  out->object_index = capture.object_index;
  out->secondary_index = capture.secondary_index;
  out->card_id = capture.card_id;
  out->object_kind = capture.object_kind;
  out->x = capture.x;
  out->y = capture.y;
  out->visibility_validated = capture.visibility_validated;
  out->invisible_count = capture.invisible_count;
  return out->validated && out->present;
}

RemainingObservationContext remaining_observation_context(const Capture &capture) {
  RemainingObservationContext observation;
  observation.generation = static_cast<std::uint64_t>(capture.generation);
  observation.state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  observation.tick = static_cast<std::int32_t>(capture.tick);
  observation.capture = &capture;
  CombatTelemetryEpoch epoch{};
  if (telemetry_combat_epoch_snapshot(&epoch) && epoch.generation == observation.generation &&
      epoch.state_epoch == observation.state_epoch) {
    observation.object_manager = epoch.object_manager;
  }
  return observation;
}

// Android combat_try_pointer_membership: true only when the probe could read
// the vector (a failed probe keeps the deferred entry).
bool remaining_observation_member(const RemainingObservationContext &observation, std::uintptr_t pointer,
                                  bool *member) {
  if (member == nullptr || pointer == 0) return false;
  *member = false;
  if (observation.object_manager != nullptr) {
    return telemetry_combat_object_is_committed_in_manager(reinterpret_cast<const void *>(pointer),
                                                           observation.object_manager, member);
  }
  if (observation.capture == nullptr || observation.capture->count == 0) return false;
  *member = remaining_object_at_address(*observation.capture, pointer) != nullptr;
  return true;
}

TelemetryFact remaining_observation_fact(const RemainingObservationContext &observation,
                                          std::uintptr_t pointer) {
  TelemetryFact fact;
  if (pointer == 0) return fact;
  if (observation.object_manager != nullptr) {
    (void)remaining_native_fact(reinterpret_cast<const void *>(pointer), observation.object_manager, &fact);
    return fact;
  }
  if (observation.capture != nullptr) {
    const ObjectView *const view = remaining_object_at_address(*observation.capture, pointer);
    if (view != nullptr) return telemetry_make_fact(*view);
  }
  return fact;
}

// Android 1086-1126 (reconcile lifetimes). Both tables defer removal until
// the public object vector proves that the captured identity disappeared.
// The iOS object vector is the measured observation capture, so membership is
// exact address equality; an empty capture cannot prove absence and keeps the
// entries (the Android probe keeps them when the membership probe fails).
// A diagnostic observed remove can supply the measured capture vector as its
// membership proof; an empty vector never proves absence.
template <std::size_t Capacity>
void remaining_reconcile_lifetimes(const RemainingObservationContext &observation,
                                   RemainingLifetimeEntry (&entries)[Capacity],
                                   std::atomic_flag &lock) {
  RemainingRemovalCapture confirmed[kRemainingPendingRemovalCapacity];
  std::size_t confirmed_count = 0;
  remaining_lock(lock);
  for (RemainingLifetimeEntry &entry : entries) {
    if (!entry.active) continue;
    const RemainingRemovalCapture capture = entry.capture;
    if (capture.generation != observation.generation || capture.state_epoch != observation.state_epoch) {
      entry = {};
      continue;
    }
    // Android 1106-1109: a failed membership probe keeps the deferred entry.
    bool is_member = false;
    if (!remaining_observation_member(observation, capture.object_pointer, &is_member)) continue;
    if (is_member) {
      const TelemetryFact fact = remaining_observation_fact(observation, capture.object_pointer);
      if (!fact.validated || !fact.present ||
          fact.native_object_id == capture.entity.native_object_id) {
        continue;
      }
    }
    confirmed[confirmed_count] = capture;
    confirmed[confirmed_count].tick = observation.tick;
    ++confirmed_count;
    entry = {};
    if (confirmed_count == kRemainingPendingRemovalCapacity) break;
  }
  remaining_unlock(lock);
  for (std::size_t index = 0; index < confirmed_count; ++index) {
    remaining_runtime_note_confirmed_remove(confirmed[index], true);
  }
}

// Android 1128-1130.
void remaining_runtime_reconcile_pending_removals(const RemainingObservationContext &observation) {
  remaining_reconcile_lifetimes(observation, g_remaining_pending_removals.get(),
                                g_remaining_pending_removal_lock);
}

// Android 1132-1134.
void remaining_runtime_reconcile_tracked_lifetimes(const RemainingObservationContext &observation) {
  remaining_reconcile_lifetimes(observation, g_remaining_tracked_lifetimes.get(),
                                g_remaining_tracked_lifetime_lock);
}
// Android 1136-1210 (pending SpawnAttach reconcile). A declared source is
// published only after the committed child appears in the current object
// vector and both identities plus the child data global id are re-verified.
void remaining_runtime_reconcile_pending_spawn_attaches(const RemainingObservationContext &observation) {
  TelemetryRemainingEvent confirmed[kRemainingPendingSpawnAttachCapacity];
  std::size_t confirmed_count = 0;
  std::size_t rejected_count = 0;
  remaining_lock(g_remaining_pending_spawn_attach_lock);
  for (RemainingPendingSpawnAttach &pending : g_remaining_pending_spawn_attaches.get()) {
    if (!pending.active) continue;
    if (pending.generation != observation.generation || pending.state_epoch != observation.state_epoch) {
      pending = {};
      continue;
    }
    if (pending.child_pointer == nullptr) {
      // Android 1153-1159: a source that never produced a child inside the
      // bounded window is a rejected attach, not a deferred one.
      if (observation.tick > pending.tick + 2) {
        ++rejected_count;
        pending = {};
      }
      continue;
    }
    bool source_member = false;
    bool child_member = false;
    if (!remaining_observation_member(observation, reinterpret_cast<std::uintptr_t>(pending.source_pointer),
                                      &source_member) ||
        !remaining_observation_member(observation, reinterpret_cast<std::uintptr_t>(pending.child_pointer),
                                      &child_member)) {
      continue;
    }
    if (!source_member || !child_member) continue;
    const TelemetryFact source_fact =
        remaining_observation_fact(observation, reinterpret_cast<std::uintptr_t>(pending.source_pointer));
    const TelemetryFact child_fact =
        remaining_observation_fact(observation, reinterpret_cast<std::uintptr_t>(pending.child_pointer));
    if (!source_fact.validated || !source_fact.present || !child_fact.validated || !child_fact.present) continue;
    if ((pending.source_native_object_id != 0 &&
         source_fact.native_object_id != pending.source_native_object_id) ||
        child_fact.native_object_id != pending.child_native_object_id ||
        source_fact.native_object_id == child_fact.native_object_id) {
      ++rejected_count;
      pending = {};
      continue;
    }
    std::int32_t child_data_global_id = kRemainingRuntimeGlobalIdUnset;
    if (!remaining_data_global_id(remaining_object_data(reinterpret_cast<std::uint64_t>(pending.child_pointer)),
                                  &child_data_global_id) ||
        child_data_global_id != pending.child_data_global_id) {
      ++rejected_count;
      pending = {};
      continue;
    }
    // Original Android producer offsets (wire identity), not the iOS RVAs.
    TelemetryRemainingEvent attachment;
    attachment.generation = observation.generation;
    attachment.state_epoch = observation.state_epoch;
    attachment.tick = observation.tick;
    attachment.kind = RemainingRawKind::SpawnAttach;
    attachment.hook_offset = cr_remaining_runtime::kCharacterSpawnHelperOffset;
    attachment.caller_offset = cr_remaining_runtime::kSpawnAttachHelperReturnOffset;
    attachment.entity = child_fact;
    attachment.source = source_fact;
    attachment.target = child_fact;
    // Android 1196-1199: the attachment carries the configured child data id,
    // the measured child data id after the attach, and complete context.
    attachment.configured_data_global_id = pending.child_data_global_id;
    attachment.data_after_global_id = child_data_global_id;
    attachment.complete_context = true;
    attachment.committed = true;
    confirmed[confirmed_count++] = attachment;
    pending = {};
  }
  remaining_unlock(g_remaining_pending_spawn_attach_lock);
  for (std::size_t index = 0; index < rejected_count; ++index) {
    remaining_reject_impl(observation.generation, observation.state_epoch, observation.tick, 1160);
  }
  for (std::size_t index = 0; index < confirmed_count; ++index) {
    publish_remaining_record(confirmed[index]);
  }
}

// Android 1212-1230 (begin remove). Invalidate the eligibility proof first,
// then freeze the last measured identity on the bounded remove bracket. The
// iOS lane has no native remove callback (B-23 owns the combat remove
// observer slots), so the bracket opens and closes inside one measured
// despawn observation.
[[maybe_unused]] bool remaining_runtime_begin_observed_remove(const Capture &observation,
                                                              const TelemetryPreviousObject &previous,
                                                     RemainingRemovalCapture *result) {
  if (result == nullptr) return false;
  remaining_area_eligibility_cache_invalidate_pointer(static_cast<std::uintptr_t>(previous.last_address));
  const std::uint64_t generation = static_cast<std::uint64_t>(observation.generation);
  const std::uint64_t state_epoch = static_cast<std::uint64_t>(observation.state_epoch);
  if (g_remaining_remove_depth >= kRemainingRemoveDepth) {
    remaining_reject_impl(generation, state_epoch, observation.tick, 1218);
    return false;
  }
  if (!remaining_runtime_capture_before_remove(observation, previous, result)) return false;
  g_remaining_remove_generation = generation;
  g_remaining_remove_state_epoch = state_epoch;
  g_remaining_remove_tick = observation.tick;
  g_remaining_remove_context_valid = true;
  g_remaining_remove_stack[g_remaining_remove_depth++] = *result;
  return true;
}

// Android 1232-1243 (end remove). Pop the bracket and confirm the removal.
// A bracket underflow is a rejected capture on Android; the iOS lane has no
// ambient CombatCaptureContext, so it rejects against the identity recorded
// by the last begin-remove bracket instead of silently returning.
[[maybe_unused]] void remaining_runtime_end_observed_remove(bool absent_after) {
  if (g_remaining_remove_depth == 0) {
    if (g_remaining_remove_context_valid) {
      remaining_reject_impl(g_remaining_remove_generation, g_remaining_remove_state_epoch,
                            g_remaining_remove_tick, 1236);
    }
    return;
  }
  const RemainingRemovalCapture capture = g_remaining_remove_stack[--g_remaining_remove_depth];
  g_remaining_remove_stack[g_remaining_remove_depth] = {};
  remaining_runtime_note_confirmed_remove(capture, absent_after);
}

// Android 1245-1257 (exact tower fact). The engine tower identity is the
// measured -1 card sentinel, a player owner and one of the six fixed tower
// cells; a vtable match alone cannot exclude a non-tower object of that class.
[[maybe_unused]] bool remaining_exact_tower_fact(const ObjectView &object, std::uint64_t *vtable_offset) {
  constexpr std::int32_t kKingX = 9000;
  constexpr std::int32_t kLeftPrincessX = 3500;
  constexpr std::int32_t kRightPrincessX = 14500;
  constexpr std::int32_t kKingY[2] = {3000, 29000};
  constexpr std::int32_t kPrincessY[2] = {6500, 25500};
  if (vtable_offset != nullptr) *vtable_offset = 0;
  std::uint64_t tower_vtable = 0;
  if (!object.object_kind_known || object.object_kind != 4 || !object.object_vptr_ok) return false;
  if (!telemetry_anchor_value("kTowerObjectVtableOffset", &tower_vtable) || tower_vtable == 0) return false;
  if (static_cast<std::uint64_t>(object.object_vptr_offset) != tower_vtable) return false;
  if (vtable_offset != nullptr) *vtable_offset = tower_vtable;
  if (object.address == 0 || object.native_object_id <= 0) return false;
  if (object.card_id != -1 || (object.owner != 0 && object.owner != 1)) return false;
  return (object.x == kKingX && object.y == kKingY[object.owner]) ||
         ((object.x == kLeftPrincessX || object.x == kRightPrincessX) &&
          object.y == kPrincessY[object.owner]);
}

// Android 1260-1291 (tower aggro record). Both native validation flags gate
// publication; the absent side of the transition is the previous measured
// target, the present side is re-resolved in the same capture. The kind is the
// original Android raw kind (4 acquire, 5 change, 6 lose).
[[maybe_unused]] bool remaining_runtime_note_tower_aggro_edge(const Capture &observation, const ObjectView &tower,
                                                         const TelemetryPreviousObject &previous,
                                                         RemainingRawKind wire_kind,
                                                         bool attack_component_validated,
                                                         bool tower_identity_validated) {
  const std::uint64_t generation = static_cast<std::uint64_t>(observation.generation);
  const std::uint64_t state_epoch = static_cast<std::uint64_t>(observation.state_epoch);
  if (!attack_component_validated || !tower_identity_validated) {
    remaining_reject_impl(generation, state_epoch, observation.tick, 1263);
    return false;
  }
  std::uint64_t hook = 0;
  if (!telemetry_anchor_value("kCanonicalRemainingTowerAggroHook", &hook)) {
    remaining_reject_impl(generation, state_epoch, observation.tick, 1266);
    return false;
  }
  const TelemetryFact entity = telemetry_make_fact(tower);
  const TelemetryFact target_before = previous.last_target;
  TelemetryFact target_after;
  const bool after_present =
      tower.target_reference_resolved &&
      telemetry_find_fact(observation, tower.target_reference_owner, tower.target_reference_native_id, &target_after);
  if (!entity.validated || !entity.present || (previous.target_ok && !target_before.present) ||
      (after_present && !target_after.present)) {
    remaining_reject_impl(generation, state_epoch, observation.tick, 1276);
    return false;
  }
  TelemetryRemainingEvent record = remaining_base_record(observation, wire_kind, hook);
  record.entity = entity;
  record.target_before = target_before;
  record.target_after = target_after;
  record.target = target_after;
  // Android 1289: tower-aggro records are complete-context records.
  record.complete_context = true;
  publish_remaining_record(record);
  return true;
}

// Android 1260-1310 (tower aggro). Predicate over the measured target change.
bool remaining_runtime_observe_tower_aggro_edge(const ObjectView &object, const TelemetryPreviousObject &previous,
                                           RemainingRawKind *wire_kind) {
  if (wire_kind == nullptr || !remaining_exact_tower_fact(object, nullptr)) return false;
  const bool before = previous.target_ok;
  const bool after = object.target_reference_resolved;
  const bool changed = before != after ||
                       (before && after && (previous.target_owner != object.target_reference_owner ||
                                            previous.target_native_id != object.target_reference_native_id));
  if (!changed) return false;
  *wire_kind = after ? (before ? RemainingRawKind::TowerAggroChange : RemainingRawKind::TowerAggroAcquire)
                      : RemainingRawKind::TowerAggroLose;
  return true;
}

// Observation predicate that feeds the Android 1314-1352 tower-activation
// note. Android has no separate observe unit, so this is not a body-parity
// claim for the note body: it only detects the measured 0 -> >0 HP
// transition on the exact tower identity.
bool remaining_runtime_observe_tower_activation(const ObjectView &object, const TelemetryPreviousObject &previous) {
  return object.object_kind == 4 && object.hp_known && object.hp > 0 && (!previous.hp_ok || previous.hp <= 0);
}

// Android's process_range_is_readable (region-walked, read-only) for the two
// ActionWait objects. No text is written and no page is made executable.
[[maybe_unused]] bool remaining_range_readable(const void *pointer, std::size_t size) {
  if (pointer == nullptr || size == 0) return false;
  const std::uint64_t address = reinterpret_cast<std::uint64_t>(pointer);
  if (address > UINT64_MAX - size) return false;
  for (std::size_t offset = 0; offset < size;) {
    bool mapped = false;
    bool readable = false;
    if (!address_region_facts(address + offset, &mapped, &readable, nullptr, nullptr) || !mapped || !readable) {
      return false;
    }
    const std::size_t chunk = 4096 - ((address + offset) & 4095);
    if (size - offset <= chunk) break;
    offset += chunk;
  }
  return true;
}

// Android 1314-1352 (tower activation). The caller-return test, the two
// ActionWait vtables, the runtime/static linkage and the on-activate action
// identity are all required; anything else is a rejected capture. iOS has no
// ActionWait dispatch hook (see CU-000508/509), so this body has no caller.
[[maybe_unused]] void remaining_runtime_note_tower_activation_edge(
    const Capture &observation, const ObjectView &tower, const void *target, const void *dispatched_action,
    const void *wait_static, const void *wait_runtime, bool condition_result, const void *caller_return_address,
    bool tower_identity_validated) {
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return;
  // iOS domain: the behavior checks use the attested anchor RVAs. The
  // record's hookOffset/callerOffset stay the original Android producer
  // offsets, which are the response consumer's wire identity.
  std::uint64_t caller_anchor = 0;
  std::uint64_t static_vtable = 0;
  std::uint64_t runtime_vtable = 0;
  if (!remaining_anchor_offset("kActionWaitDispatchReturnOffset", &caller_anchor) ||
      !remaining_anchor_offset("kActionWaitStaticVtableOffset", &static_vtable) ||
      !remaining_anchor_offset("kActionWaitRuntimeVtableOffset", &runtime_vtable)) {
    return;
  }
  const std::uint64_t caller_offset =
      remaining_caller_offset(reinterpret_cast<std::uint64_t>(caller_return_address), image.base);
  if (caller_offset != caller_anchor) return;
  const std::uint64_t generation = static_cast<std::uint64_t>(observation.generation);
  const std::uint64_t state_epoch = static_cast<std::uint64_t>(observation.state_epoch);
  const bool readable =
      remaining_range_readable(wait_static,
                               cr_remaining_runtime::kActionWaitOnActivateActionOffset + sizeof(void *)) &&
      remaining_range_readable(wait_runtime, cr_remaining_runtime::kActionRuntimeOwnerOffset + sizeof(void *));
  std::uint64_t runtime_static_data = 0;
  std::uint64_t runtime_owner = 0;
  std::uint64_t activate_action = 0;
  std::uint64_t condition = 0;
  const bool fields_read =
      readable &&
      read_u64(reinterpret_cast<std::uint64_t>(wait_runtime) + cr_remaining_runtime::kActionRuntimeStaticDataOffset,
               &runtime_static_data) &&
      read_u64(reinterpret_cast<std::uint64_t>(wait_runtime) + cr_remaining_runtime::kActionRuntimeOwnerOffset,
               &runtime_owner) &&
      read_u64(reinterpret_cast<std::uint64_t>(wait_static) + cr_remaining_runtime::kActionWaitOnActivateActionOffset,
               &activate_action) &&
      read_u64(reinterpret_cast<std::uint64_t>(wait_static) + cr_remaining_runtime::kActionWaitConditionOffset,
               &condition);
  const bool exact =
      fields_read && condition_result && tower_identity_validated && tower.address != 0 &&
      reinterpret_cast<const void *>(tower.address) == target &&
      remaining_vtable_offset(reinterpret_cast<std::uint64_t>(wait_static)) == static_vtable &&
      remaining_vtable_offset(reinterpret_cast<std::uint64_t>(wait_runtime)) == runtime_vtable &&
      runtime_static_data == reinterpret_cast<std::uint64_t>(wait_static) &&
      runtime_owner == tower.address && activate_action == reinterpret_cast<std::uint64_t>(dispatched_action) &&
      condition != 0;
  if (!exact) {
    remaining_reject_impl(generation, state_epoch, observation.tick, 1334);
    return;
  }
  TelemetryRemainingEvent record = remaining_base_record(
      observation, RemainingRawKind::TowerActivate, cr_remaining_runtime::kActionDispatchOffset,
      cr_remaining_runtime::kActionWaitDispatchReturnOffset);
  record.entity = telemetry_make_fact(tower);
  if (!record.entity.validated || !record.entity.present) {
    remaining_reject_impl(generation, state_epoch, observation.tick, 1344);
    return;
  }
  std::int32_t configured_data_global_id = kRemainingRuntimeGlobalIdUnset;
  (void)remaining_data_global_id(reinterpret_cast<std::uint64_t>(dispatched_action),
                                 &configured_data_global_id);
  // Android 1348-1350: tower activation carries the dispatched action's
  // configured data id and sets complete context (committed stays false).
  record.configured_data_global_id = configured_data_global_id;
  record.complete_context = true;
  record.result = true;
  publish_remaining_record(record);
}
// Android 1355-1379 (action dispatch observer).
[[maybe_unused]] bool remaining_runtime_observe_action_dispatch_edge(const ObjectView &object, const TelemetryPreviousObject &previous) {
  if (!remaining_exact_tower_fact(object, nullptr) || object.x != 9000) return false;
  return object.target_reference_resolved &&
         (!previous.target_ok || previous.target_owner != object.target_reference_owner ||
          previous.target_native_id != object.target_reference_native_id);
}

// ---------------------------------------------------------------------------
// Native phase-observer entry points (Android 1260-1379).  The observation
// predicates above stay for the measured-edge fallback; these functions take
// the real native pointers and caller return address that the Android hook
// body passes, so the phase carrier can call them at the original site and
// the edge producer can be deduplicated when the native path is installed.
// ---------------------------------------------------------------------------

struct RemainingNativeEpoch {
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int32_t tick = -1;
};

bool remaining_native_epoch(RemainingNativeEpoch *out) {
  if (out == nullptr) return false;
  // Android's observers require current_combat_capture_context(); the
  // observation-pair fallback used by the B04 prestate is NOT a substitute for
  // that gate, so this native entry requires the real combat snapshot.
  CombatTelemetryEpoch epoch{};
  if (!telemetry_combat_epoch_snapshot(&epoch) || epoch.generation == 0 || epoch.state_epoch == 0) {
    return false;
  }
  out->generation = epoch.generation;
  out->state_epoch = epoch.state_epoch;
  out->tick = epoch.tick;
  return true;
}

// Project one native entity pointer into the same ObjectView fields the
// collector measures.  It reads only; the caller only dereferences the
// pointer while the same native call is on the stack.
bool remaining_native_object_view(const void *pointer, ObjectView *out) {
  if (out == nullptr) return false;
  *out = ObjectView{};
  const std::uint64_t address = reinterpret_cast<std::uint64_t>(pointer);
  if (address == 0) return false;
  EntityNativeIdentityView identity{};
  if (!read_native_entity_identity(address, &identity)) return false;
  out->address = address;
  out->native_object_id = static_cast<std::int32_t>(identity.native_object_id);
  out->owner = identity.owner;
  out->object_index = identity.object_index;
  out->secondary_index = identity.secondary_index;
  std::uint64_t card_offset = 0, x_offset = 0, y_offset = 0;
  if (telemetry_anchor_value("kEntityCardIdFieldOffset", &card_offset)) {
    (void)telemetry_read_i32(address + card_offset, &out->card_id);
  }
  if (telemetry_anchor_value("kEntityPositionXFieldOffset", &x_offset)) {
    (void)telemetry_read_i32(address + x_offset, &out->x);
  }
  if (telemetry_anchor_value("kEntityPositionYFieldOffset", &y_offset)) {
    (void)telemetry_read_i32(address + y_offset, &out->y);
  }
  telemetry_sample_object(out);
  return true;
}

bool remaining_native_fact(const void *pointer, TelemetryFact *out) {
  if (out == nullptr) return false;
  *out = TelemetryFact{};
  if (pointer == nullptr) return false;
  ObjectView view;
  if (!remaining_native_object_view(pointer, &view)) return false;
  *out = telemetry_make_fact(view);
  return out->validated && out->present;
}

TelemetryRemainingEvent remaining_native_base_record(const RemainingNativeEpoch &epoch,
                                                    RemainingRawKind kind,
                                                    std::uint64_t hook_offset,
                                                    std::uint64_t caller_offset = 0) {
  TelemetryRemainingEvent record;
  record.generation = epoch.generation;
  record.state_epoch = epoch.state_epoch;
  record.tick = epoch.tick;
  record.kind = kind;
  record.hook_offset = hook_offset;
  record.caller_offset = caller_offset;
  return record;
}

void remaining_native_reject(const RemainingNativeEpoch &epoch, std::int32_t source_line) {
  remaining_reject_impl(epoch.generation, epoch.state_epoch, epoch.tick, source_line);
}

// Android 1260-1291 (tower-aggro note) at the native target-set post site.
// target_before/target_after are the real component fields read after the
// original call; the absent side is an invalid fact, exactly like
// capture_combat_entity(nullptr).
void remaining_runtime_note_tower_aggro(const RemainingNativeEpoch &epoch,
                                               const ObjectView &tower,
                                               const void *target_before,
                                               const void *target_after,
                                               bool attack_component_validated) {
  if (target_before == target_after) return;
  if (!attack_component_validated) {
    remaining_native_reject(epoch, 1263);
    return;
  }
  const TelemetryFact entity = telemetry_make_fact(tower);
  TelemetryFact before_fact{}, after_fact{};
  const bool before_ok = target_before == nullptr || remaining_native_fact(target_before, &before_fact);
  const bool after_ok = target_after == nullptr || remaining_native_fact(target_after, &after_fact);
  if (!entity.validated || !entity.present || !before_ok || !after_ok ||
      (target_before != nullptr && !before_fact.present) ||
      (target_after != nullptr && !after_fact.present)) {
    remaining_native_reject(epoch, 1276);
    return;
  }
  RemainingRawKind kind = RemainingRawKind::TowerAggroChange;
  if (target_before == nullptr) {
    kind = RemainingRawKind::TowerAggroAcquire;
  } else if (target_after == nullptr) {
    kind = RemainingRawKind::TowerAggroLose;
  }
  TelemetryRemainingEvent record =
      remaining_native_base_record(epoch, kind, cr_remaining_runtime::kTowerTargetSetOffset);
  record.entity = entity;
  record.target_before = before_fact;
  record.target_after = after_fact;
  record.target = after_fact;
  record.complete_context = true;
  publish_remaining_record(record);
}

// Android 1294-1310 (tower-aggro observer): the exact tower identity is the
// shared CU-000504 predicate, then the note body above.
void remaining_runtime_observe_tower_aggro(const void *tower, const void *target_before,
                                                   const void *target_after,
                                                   bool attack_component_validated) {
  if (target_before == target_after) return;
  RemainingNativeEpoch epoch{};
  if (!remaining_native_epoch(&epoch)) return;
  ObjectView tower_view;
  if (!remaining_native_object_view(tower, &tower_view)) return;
  if (!remaining_exact_tower_fact(tower_view, nullptr)) return;
  remaining_runtime_note_tower_aggro(epoch, tower_view, target_before, target_after,
                                            attack_component_validated);
}

// Android 1314-1352 (tower activation note) at the native dispatch site.
void remaining_runtime_note_tower_activation(
    const RemainingNativeEpoch &epoch, const ObjectView &tower, const void *target,
    const void *dispatched_action, const void *wait_static, const void *wait_runtime,
    bool condition_result, std::uint64_t caller_return_address, bool tower_identity_validated) {
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return;
  std::uint64_t caller_anchor = 0, static_vtable = 0, runtime_vtable = 0;
  if (!remaining_anchor_offset("kActionWaitDispatchReturnOffset", &caller_anchor) ||
      !remaining_anchor_offset("kActionWaitStaticVtableOffset", &static_vtable) ||
      !remaining_anchor_offset("kActionWaitRuntimeVtableOffset", &runtime_vtable)) {
    return;
  }
  const std::uint64_t native_caller_offset = remaining_caller_offset(caller_return_address, image.base);
  if (native_caller_offset != caller_anchor) return;
  const bool readable =
      remaining_range_readable(wait_static,
                               cr_remaining_runtime::kActionWaitOnActivateActionOffset + sizeof(void *)) &&
      remaining_range_readable(wait_runtime, cr_remaining_runtime::kActionRuntimeOwnerOffset + sizeof(void *));
  std::uint64_t runtime_static_data = 0, runtime_owner = 0, activate_action = 0, condition = 0;
  const bool fields_read =
      readable &&
      read_u64(reinterpret_cast<std::uint64_t>(wait_runtime) +
                   cr_remaining_runtime::kActionRuntimeStaticDataOffset,
               &runtime_static_data) &&
      read_u64(reinterpret_cast<std::uint64_t>(wait_runtime) +
                   cr_remaining_runtime::kActionRuntimeOwnerOffset,
               &runtime_owner) &&
      read_u64(reinterpret_cast<std::uint64_t>(wait_static) +
                   cr_remaining_runtime::kActionWaitOnActivateActionOffset,
               &activate_action) &&
      read_u64(reinterpret_cast<std::uint64_t>(wait_static) + cr_remaining_runtime::kActionWaitConditionOffset,
               &condition);
  const bool exact =
      fields_read && condition_result && tower_identity_validated && tower.address != 0 &&
      reinterpret_cast<const void *>(tower.address) == target &&
      remaining_vtable_offset(reinterpret_cast<std::uint64_t>(wait_static)) == static_vtable &&
      remaining_vtable_offset(reinterpret_cast<std::uint64_t>(wait_runtime)) == runtime_vtable &&
      runtime_static_data == reinterpret_cast<std::uint64_t>(wait_static) &&
      runtime_owner == tower.address && activate_action == reinterpret_cast<std::uint64_t>(dispatched_action) &&
      condition != 0;
  if (!exact) {
    remaining_native_reject(epoch, 1334);
    return;
  }
  // The native return site admits the event; the wire names the original ActionWait edge.
  std::uint64_t wire_caller_offset = 0;
  if (!telemetry_anchor_value("kCanonicalRemainingTowerActivateCaller", &wire_caller_offset) ||
      wire_caller_offset == 0) {
    remaining_native_reject(epoch, 1341);
    return;
  }
  TelemetryRemainingEvent record = remaining_native_base_record(
      epoch, RemainingRawKind::TowerActivate, cr_remaining_runtime::kActionDispatchOffset, wire_caller_offset);
  record.entity = telemetry_make_fact(tower);
  if (!record.entity.validated || !record.entity.present) {
    remaining_native_reject(epoch, 1344);
    return;
  }
  std::int32_t configured_data_global_id = kRemainingRuntimeGlobalIdUnset;
  (void)remaining_data_global_id(reinterpret_cast<std::uint64_t>(dispatched_action),
                                 &configured_data_global_id);
  record.configured_data_global_id = configured_data_global_id;
  record.complete_context = true;
  record.result = true;
  publish_remaining_record(record);
}

// Android 1355-1379 (action dispatch observer) at the native pre site.
// The caller is the real x30; the wait TLS frame is the one the ActionWait
// update bracket pushed immediately above this call.
void remaining_runtime_observe_action_dispatch(const void *owner, const void *target,
                                                      const void *action,
                                                      std::uint64_t caller_return_address) {
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return;
  std::uint64_t caller_anchor = 0;
  if (!remaining_anchor_offset("kActionWaitDispatchReturnOffset", &caller_anchor)) return;
  if (remaining_caller_offset(caller_return_address, image.base) != caller_anchor ||
      g_remaining_action_wait_depth == 0) {
    return;
  }
  RemainingNativeEpoch epoch{};
  if (!remaining_native_epoch(&epoch)) return;
  const void *const wait_runtime = g_remaining_action_wait_stack[g_remaining_action_wait_depth - 1];
  std::uint64_t wait_static_value = 0;
  const void *const wait_static =
      remaining_range_readable(wait_runtime,
                               cr_remaining_runtime::kActionRuntimeStaticDataOffset + sizeof(void *)) &&
              read_u64(reinterpret_cast<std::uint64_t>(wait_runtime) +
                           cr_remaining_runtime::kActionRuntimeStaticDataOffset,
                       &wait_static_value)
          ? reinterpret_cast<const void *>(wait_static_value)
          : nullptr;
  ObjectView owner_view;
  if (!remaining_native_object_view(owner, &owner_view)) return;
  if (!remaining_exact_tower_fact(owner_view, nullptr) || owner_view.x != 9000) return;
  remaining_runtime_note_tower_activation(epoch, owner_view, target, action, wait_static, wait_runtime,
                                                 true, caller_return_address, true);
}

// Android 1545-1573 (ActionWait update bracket): exact vtable admission,
// TLS push, original update, pop.  The B04 row calls these around the real
// original, so the dispatch observer above sees the exact top frame.
bool remaining_runtime_native_action_wait_push(const void *wait_runtime, std::uint64_t generation,
                                                std::uint64_t state_epoch, std::int32_t tick) {
  if (!remaining_range_readable(wait_runtime,
                                cr_remaining_runtime::kActionRuntimeOwnerOffset + sizeof(void *))) {
    return false;
  }
  std::uint64_t wait_static = 0;
  if (!read_u64(reinterpret_cast<std::uint64_t>(wait_runtime) +
                    cr_remaining_runtime::kActionRuntimeStaticDataOffset,
                &wait_static)) {
    return false;
  }
  std::uint64_t static_vtable = 0, runtime_vtable = 0;
  if (!remaining_anchor_offset("kActionWaitStaticVtableOffset", &static_vtable) ||
      !remaining_anchor_offset("kActionWaitRuntimeVtableOffset", &runtime_vtable)) {
    return false;
  }
  const bool exact =
      remaining_vtable_offset(reinterpret_cast<std::uint64_t>(wait_runtime)) == runtime_vtable &&
      remaining_vtable_offset(wait_static) == static_vtable;
  if (!exact) return false;
  if (g_remaining_action_wait_depth >= kRemainingActionWaitDepth) {
    remaining_reject_impl(generation, state_epoch, tick, 1562);
    return false;
  }
  g_remaining_action_wait_stack[g_remaining_action_wait_depth++] = wait_runtime;
  return true;
}

void remaining_runtime_native_action_wait_pop() {
  if (g_remaining_action_wait_depth == 0) return;
  --g_remaining_action_wait_depth;
  g_remaining_action_wait_stack[g_remaining_action_wait_depth] = nullptr;
}

void remaining_bind_native_phase_observers(bool installed) {
  g_phase_remaining_action_observer.store(
      installed ? &remaining_runtime_observe_action_dispatch : nullptr, std::memory_order_release);
  g_phase_remaining_tower_aggro_observer.store(
      installed ? &remaining_runtime_observe_tower_aggro : nullptr, std::memory_order_release);
  // Android never assigns the buff-added observer; keep it null unconditionally.
  g_phase_remaining_buff_added_observer.store(nullptr, std::memory_order_release);
}

// Android 1385-1462 (ActionSpawnToLocation mode-1 child create). The Android
// entry is an inline hook at libg+0x00f2ffb8 whose ambient source frame is a
// TLS stack pushed by the execute hook. The iOS pinned entry has no
// patchable prologue and runtime __TEXT patching is forbidden, and the
// execute hook is unported, so the same gates run over an explicit declared
// source context. No install site and no caller exist on iOS: body only.
[[maybe_unused]] void remaining_runtime_action_spawn_mode1_child_create_bridge(
    const RemainingActionSpawnContext &source, const void *child, std::int32_t option, std::int32_t commit_to_live,
    const void *caller_return_address, const void *ambient_source, const void *request_plus_0x48) {
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return;
  std::uint64_t child_return_anchor = 0;
  if (!remaining_anchor_offset("kActionSpawnMode1ChildCreateReturnOffset", &child_return_anchor)) return;
  if (remaining_caller_offset(reinterpret_cast<std::uint64_t>(caller_return_address), image.base) !=
          child_return_anchor ||
      option != 1 || commit_to_live != 0) {
    return;
  }
  const std::uintptr_t request_slot = reinterpret_cast<std::uintptr_t>(request_plus_0x48);
  const bool request_base_valid = request_slot >= cr_remaining_runtime::kActionSpawnMode1RequestBaseFromSlot;
  const void *const request =
      request_base_valid
          ? reinterpret_cast<const void *>(request_slot - cr_remaining_runtime::kActionSpawnMode1RequestBaseFromSlot)
          : nullptr;
  std::uint64_t request_data = 0;
  std::uint64_t request_source = 0;
  if (request != nullptr) {
    (void)read_u64(reinterpret_cast<std::uint64_t>(request) +
                       cr_remaining_runtime::kActionSpawnMode1RequestDataOffset,
                   &request_data);
    (void)read_u64(reinterpret_cast<std::uint64_t>(request) +
                       cr_remaining_runtime::kActionSpawnMode1RequestSourceOffset,
                   &request_source);
  }
  const std::uint64_t child_data =
      child != nullptr ? remaining_object_data(reinterpret_cast<std::uint64_t>(child)) : 0;
  std::int32_t child_data_global_id = kRemainingRuntimeGlobalIdUnset;
  const bool exact =
      source.active && source.action_mode == 1 && child != nullptr && child != source.source_pointer &&
      ambient_source == source.source_pointer &&
      request_source == reinterpret_cast<std::uint64_t>(source.source_pointer) && request_data != 0 &&
      child_data == request_data;
  if (!exact || !remaining_data_global_id(child_data, &child_data_global_id) ||
      child_data_global_id != source.expected_child_data_global_id) {
    remaining_reject_impl(source.generation, source.state_epoch, source.tick, 1448);
    return;
  }
  RemainingPendingActionSpawn pending;
  pending.active = true;
  pending.generation = source.generation;
  pending.state_epoch = source.state_epoch;
  pending.tick = source.tick;
  pending.source_pointer = source.source_pointer;
  pending.source_native_object_id = source.source_native_object_id;
  pending.source = source.source;
  pending.source_vtable_offset = source.source_vtable_offset;
  pending.source_data_global_id = source.source_data_global_id;
  pending.action_data_global_id = source.action_data_global_id;
  pending.child_pointer = child;
  remaining_lock(g_remaining_pending_action_spawn_lock);
  RemainingPendingActionSpawn *available = nullptr;
  for (RemainingPendingActionSpawn &candidate : g_remaining_pending_action_spawns.get()) {
    if (candidate.active && candidate.generation == source.generation &&
        candidate.state_epoch == source.state_epoch && candidate.child_pointer == child) {
      available = &candidate;
      break;
    }
    if (!candidate.active && available == nullptr) available = &candidate;
  }
  if (available != nullptr) *available = pending;
  remaining_unlock(g_remaining_pending_action_spawn_lock);
  if (available == nullptr) {
    remaining_reject_impl(source.generation, source.state_epoch, source.tick, 1455);
  }
}

// Android 1817-1824. The Android body resolves the current
// CombatCaptureContext (or nullptr) and rejects it. iOS has no ambient combat
// context: the current context is the ring identity of the live measured
// capture, which the callers pass explicitly. Called from the live per-capture
// remaining lane (probe_observe_telemetry.inc:977,1004,1128,1161).
[[maybe_unused]] void remaining_reject_current_context(std::uint64_t generation, std::uint64_t state_epoch,
                                                     std::int64_t tick) {
  remaining_reject_impl(generation, state_epoch, tick, 1817);
}

// Android 1949-2009. Same field set as the existing envelope; kept here so
// the kind/resourceCause/transformKind labels are the Android units.
bool append_remaining_record_json(JsonWriter &json, const TelemetryRemainingEvent &record) {
  json.element_object();
  json.field("sequence", record.sequence);
  json.field("tick", record.tick);
  // Android 1954: the label is a direct function of the record's raw kind.
  json.field("kind", remaining_raw_kind_label(record.kind));
  json.field("hookOffset", record.hook_offset);
  // Android 1962: the wire nulls callerOffset exactly when the measured offset
  // is zero; there is no separate carrier flag in RemainingRawRecord.
  if (record.caller_offset != 0) json.field("callerOffset", record.caller_offset);
  else json.field("callerOffset", nullptr);
  write_telemetry_fact(json, "entity", record.entity);
  write_telemetry_fact(json, "source", record.source);
  write_telemetry_fact(json, "target", record.target);
  write_telemetry_fact(json, "targetBefore", record.target_before);
  write_telemetry_fact(json, "targetAfter", record.target_after);
  if (record.object_kind >= 0) json.field("objectKind", record.object_kind);
  else json.field("objectKind", nullptr);
  if (record.runtime_vtable_offset != 0) json.field("runtimeVtableOffset", record.runtime_vtable_offset);
  else json.field("runtimeVtableOffset", nullptr);
  // C09-B/CU-000521: fill the Android RemainingRawRecord integers from the
  // record carrier. The sentinel is the Android "not set" value -> null.
  json.nullable("dataBeforeGlobalId", static_cast<std::uint32_t>(record.data_before_global_id),
                record.data_before_global_id != kRemainingRuntimeGlobalIdUnset);
  json.nullable("dataAfterGlobalId", static_cast<std::uint32_t>(record.data_after_global_id),
                record.data_after_global_id != kRemainingRuntimeGlobalIdUnset);
  json.nullable("expectedCharacterDataGlobalId",
                static_cast<std::uint32_t>(record.expected_character_data_global_id),
                record.expected_character_data_global_id != kRemainingRuntimeGlobalIdUnset);
  json.nullable("expectedProjectileDataGlobalId",
                static_cast<std::uint32_t>(record.expected_projectile_data_global_id),
                record.expected_projectile_data_global_id != kRemainingRuntimeGlobalIdUnset);
  json.nullable("configuredDataGlobalId", static_cast<std::uint32_t>(record.configured_data_global_id),
                record.configured_data_global_id != kRemainingRuntimeGlobalIdUnset);
  // Android 1993-2002: every optional value is gated on its own sentinel, so
  // a real zero stays 0 and an unset value becomes null regardless of kind.
  json.nullable("resourcePreFixed", record.resource_pre, record.resource_pre != kRemainingRuntimeUnset);
  json.nullable("resourcePostFixed", record.resource_post, record.resource_post != kRemainingRuntimeUnset);
  json.nullable("resourceActualDeltaFixed", record.resource_delta,
                record.resource_delta != kRemainingRuntimeUnset);
  json.nullable("amountArgument", record.amount, record.amount != kRemainingRuntimeUnset);
  json.nullable("configuredAmountArgument", record.configured_amount,
                record.configured_amount != kRemainingRuntimeUnset);
  json.nullable("resourceOwner", record.resource_owner, record.resource_owner != kRemainingRuntimeUnset);
  json.nullable("areaRemainingLifeMs", record.area_remaining_life_ms,
                record.area_remaining_life_ms != kRemainingRuntimeUnset);
  json.field("resourceCause", remaining_resource_cause_label(record.resource_cause));
  json.field("transformKind", remaining_transform_kind_label(record.transform_kind));
  json.field("result", record.result);
  json.field("option", record.option);
  json.field("committed", record.committed);
  json.field("resetTarget", record.reset_target);
  json.field("completeContext", record.complete_context);
  json.end_object();
  return json.good();
}

// iOS platform equivalent of Android's per-entry fingerprint gate: an anchored
// entry must resolve to its recorded iOS RVA and its first 16 bytes must equal
// the recorded native bytes. A raw offset is an RVA, not a task address, so
// the region probe is always image.base + offset.
struct RemainingRuntimeHookFingerprint {
  const char *anchor;
  std::uint64_t offset;
  std::uint8_t bytes[16];
};

// B24: the original Android verifier has exactly 16 items (10 entry prologues
// plus 6 caller offsets).  Ten are verified directly here at their recorded iOS
// RVA; six are entry prologues installed by the B04/B05 full-entry carriers and
// are inherited from those carriers' own byte proofs.  The table keeps the
// original item names so coverage is checked by correspondence, not by count.
enum class RemainingRuntimeProof : std::uint8_t { Direct, CarrierSpan };
struct RemainingRuntimeOriginalItem {
  const char *anchor;
  RemainingRuntimeProof proof;
  const char *owner;
  const char *note;
};
static const RemainingRuntimeOriginalItem kOriginalItems[] = {
    {"kResourceWholeDeltaOffset", RemainingRuntimeProof::Direct, "CU-000515", "prologue"},
    {"kResourceFixedDeltaOffset", RemainingRuntimeProof::Direct, "CU-000516", "prologue"},
    {"kPeriodicResourceCallOffset", RemainingRuntimeProof::Direct, "CU-000514", "caller"},
    {"kDeathOwnerResourceCallOffset", RemainingRuntimeProof::Direct, "CU-000514", "caller"},
    {"kDeathOpponentResourceCallOffset", RemainingRuntimeProof::Direct, "CU-000516", "caller"},
    {"kCharacterSpawnHelperOffset", RemainingRuntimeProof::CarrierSpan, "CU-000517",
     "SpawnAttach helper prologue; B05 full-entry carrier proof"},
    {"kSpawnAttachHelperCallOffset", RemainingRuntimeProof::Direct, "CU-000589",
     "exact caller; CU-000589's pure predicate is not-needed, the static caller exists"},
    {"kAreaEffectObjectTickOffset", RemainingRuntimeProof::Direct, "CU-000482", "prologue"},
    {"kAreaDamageEligibleOffset", RemainingRuntimeProof::CarrierSpan, "CU-000520",
     "area eligibility prologue; B05 full-entry carrier proof"},
    {"kActionWaitUpdateOffset", RemainingRuntimeProof::Direct, "CU-000512",
     "prologue; B04 ActionWait carrier installs entry+4"},
    {"kActionSpawnToLocationExecuteOffset", RemainingRuntimeProof::CarrierSpan, "CU-000510",
     "execute prologue; B05 full-entry carrier proof"},
    {"kActionSpawnMode1ChildCreateOffset", RemainingRuntimeProof::CarrierSpan, "CU-000509",
     "mode-1 child create prologue; B05 full-entry carrier proof"},
    {"kPendingObjectAddOffset", RemainingRuntimeProof::CarrierSpan, "CU-000511",
     "pending add prologue; B05 full-entry carrier proof"},
    {"kActionWaitDispatchCallOffset", RemainingRuntimeProof::Direct, "CU-000508/512", "caller"},
    {"kChangeGameObjectDataExecuteOffset", RemainingRuntimeProof::CarrierSpan, "CU-000518",
     "transform execute prologue; B05 full-entry carrier proof"},
    {"kChangeMutationCallOffset", RemainingRuntimeProof::Direct, "CU-000518", "caller"},
};
static_assert(sizeof(kOriginalItems) / sizeof(kOriginalItems[0]) == 16,
              "B24: the remaining verifier must map all 16 original items");

// C19-B D-3.2/D-8.3: the old anchor-addressability provider gate is gone.
// Provider readiness is evaluated at the remaining epoch begin from the
// owning modules' accessors (eta_provider_state / phase_provider_state) and
// written through mark_remaining_runtime_shared_hooks_bound(); the artifact
// verifier below returns the artifact result only.

// C19-B: measured pair-dependent word(s). Only a pair measured in
// verification.log §3 may appear here; every other entry uses the common
// invariant bytes in kEntries. This replaces the old global [4,8) skip,
// which would have weakened the check for every pair.
struct RemainingRuntimePairSpan {
  const char *image_sha256;
  const char *anchor;
  std::uint8_t bytes[16];
};

// B04 carrier rows: selected by the already verified carrier profile, never by
// a whole-file SHA.  Re-signing/embedding moves the whole SHA while the T1
// body cave keeps the same entry+4 words; the real loaded bytes at the anchor
// are still compared below, so this is an exact byte contract, not a skip.
struct RemainingRuntimeCarrierSpan {
  const char *anchor;
  std::uint8_t bytes[16];
};

// B04 ActionWait update carrier: this row is patched at entry+4 (not at the
// entry word), so it needs its own installed-form contract.  The recorder cave
// begins with the displaced stock word and the entry+4 branch must land on it.
struct RemainingRuntimeEntryPlus4Form {
  const char *anchor;
  std::uint64_t entry;
  std::uint64_t patch;
  std::uint64_t cave;
  std::uint32_t original;
  std::uint32_t first;
};

// B05 carrier installed forms for the six CarrierSpan original items. The
// original attested bit covers all sixteen items; on iOS these six are
// installed by build-time carrier rows, so their installed form (entry
// branch, leaf replay of the displaced stock word, continuation at
// entry+4) is the attested-form equivalent of the original 16-byte prologue
// compare for those sites.
struct RemainingRuntimeCarrierItem {
  const char *anchor;
  bool combat;
  std::uint32_t index;
};
static const RemainingRuntimeCarrierItem kCarrierItems[] = {
    {"kCharacterSpawnHelperOffset", false, 2},
    {"kAreaDamageEligibleOffset", false, 4},
    {"kActionSpawnToLocationExecuteOffset", true, 10},
    {"kActionSpawnMode1ChildCreateOffset", true, 12},
    {"kPendingObjectAddOffset", true, 11},
    {"kChangeGameObjectDataExecuteOffset", false, 3},
};
static_assert(sizeof(kCarrierItems) / sizeof(kCarrierItems[0]) == 6,
              "B24: the six carrier-span original items need an installed-form check");

// Android 2137-2203. iOS has no libg image: the engine is the main
// executable.  The identity gate is either an exact measured whole-file pair
// or a generated carrier profile; a profile may additionally pin the
// signature-excluded whole-image SHA-256 (probe_image_digest.h), which is the
// iOS equivalent of Android's whole-libg SHA-256.  Android then evaluates the
// 523 shared-provider dependency gate (2193) and only after it the 16-item
// fingerprint loop (2194-2204), which accumulates mismatches and continues.
// This function keeps that exact identity -> 523 -> 16 order; the six
// CarrierSpan items are checked in their installed carrier form so the
// attested result still covers the original sixteen.
bool verify_remaining_runtime_hook_fingerprints() {
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  ProbeImageIdentity identity{};
  const char *carrier_profile = nullptr;
  if (!probe_image_identity(&identity) ||
      !probe_image_identity_is_approved_or_b04_profile(identity, nullptr, &carrier_profile)) {
    CRPROBE_LOGE("remaining-runtime image identity is not an approved pair");
    return false;
  }
  // A verified carrier profile is the exact contract for the B04 T1 body rows;
  // an exact measured pair keeps its own measured word.  (C19-B identity fix)
  const bool b04_carrier_rows = probe_image_identity_is_carrier_profile_name(carrier_profile);
  static const RemainingRuntimePairSpan kPairSpans[] = {
      {"3df9d74d0dfcbeade51b9527371e1d79f98b7c92ede3cef182a6aead3d016d43",
       "kResourceWholeDeltaOffset",
       {0x08, 0xe2, 0x84, 0x52, 0xd6, 0xf8, 0x34, 0x14, 0x94, 0xfe, 0xff, 0x17, 0xf4, 0x4f, 0xbe, 0xa9}},
      {"3df9d74d0dfcbeade51b9527371e1d79f98b7c92ede3cef182a6aead3d016d43",
       "kResourceFixedDeltaOffset",
       {0xf4, 0x4f, 0xbe, 0xa9, 0x20, 0xfa, 0x34, 0x14, 0xfd, 0x43, 0x00, 0x91, 0xf4, 0x03, 0x01, 0xaa}},
      {"3df9d74d0dfcbeade51b9527371e1d79f98b7c92ede3cef182a6aead3d016d43",
       "kAreaEffectObjectTickOffset",
       {0xe5, 0x79, 0x35, 0x14, 0xfc, 0x6f, 0x0e, 0xa9, 0xfa, 0x67, 0x0f, 0xa9, 0xf8, 0x5f, 0x10, 0xa9}},
  };
  // B04 T1 body rows on any verified carrier profile (b04-native-carrier or
  // joint-b03-b04-b06-001).  The measured words are the candidate's real
  // entry+4; a mismatching image fails the byte loop below.
  static const RemainingRuntimeCarrierSpan kB04CarrierSpans[] = {
      {"kResourceWholeDeltaOffset",
       {0x08, 0xe2, 0x84, 0x52, 0x36, 0xf8, 0x34, 0x14, 0x94, 0xfe, 0xff, 0x17, 0xf4, 0x4f, 0xbe, 0xa9}},
      {"kResourceFixedDeltaOffset",
       {0xf4, 0x4f, 0xbe, 0xa9, 0x80, 0xf9, 0x34, 0x14, 0xfd, 0x43, 0x00, 0x91, 0xf4, 0x03, 0x01, 0xaa}},
      {"kAreaEffectObjectTickOffset",
       {0xff, 0x03, 0x05, 0xd1, 0x44, 0x7b, 0x35, 0x14, 0xfa, 0x67, 0x0f, 0xa9, 0xf8, 0x5f, 0x10, 0xa9}},
  };
  // The ten direct original items.  The four added by B24 are the SpawnAttach
  // caller, the ActionWait update prologue and its dispatch caller, and the
  // change-mutation caller.  Their 16-byte words were measured identical on
  // every approved device product in the data root.
  static const RemainingRuntimeHookFingerprint kEntries[] = {
      {"kResourceWholeDeltaOffset", 0x628824,
       {0x08, 0xe2, 0x84, 0x52, 0x21, 0x7c, 0x08, 0x1b, 0x94, 0xfe, 0xff, 0x17, 0xf4, 0x4f, 0xbe, 0xa9}},
      {"kResourceFixedDeltaOffset", 0x62827c,
       {0xf4, 0x4f, 0xbe, 0xa9, 0xfd, 0x7b, 0x01, 0xa9, 0xfd, 0x43, 0x00, 0x91, 0xf4, 0x03, 0x01, 0xaa}},
      {"kPeriodicResourceCallOffset", 0x60dd88,
       {0xa7, 0x6a, 0x00, 0x94, 0xe0, 0x03, 0x13, 0xaa, 0x14, 0x3e, 0x00, 0x94, 0x36, 0x3a, 0xf9, 0x97}},
      {"kDeathOwnerResourceCallOffset", 0x64c8f8,
       {0xcb, 0x6f, 0xff, 0x97, 0xe0, 0x03, 0x16, 0xaa, 0x5b, 0x3f, 0xf8, 0x97, 0xf8, 0x0f, 0x00, 0xf9}},
      {"kDeathOpponentResourceCallOffset", 0x64c86c,
       {0x84, 0x6e, 0xff, 0x97, 0xe0, 0x03, 0x16, 0xaa, 0x7e, 0x3f, 0xf8, 0x97, 0xf4, 0x03, 0x00, 0xaa}},
      {"kSpawnAttachHelperCallOffset", 0x60c480,
       {0xc7, 0x00, 0x00, 0x94, 0xe0, 0x43, 0x01, 0x91, 0xa7, 0x5c, 0x27, 0x94, 0xbf, 0x2e, 0x00, 0x71}},
      {"kAreaEffectObjectTickOffset", 0x607cec,
       {0xff, 0x03, 0x05, 0xd1, 0xfc, 0x6f, 0x0e, 0xa9, 0xfa, 0x67, 0x0f, 0xa9, 0xf8, 0x5f, 0x10, 0xa9}},
      {"kActionWaitUpdateOffset", 0x642d1c,
       {0xf8, 0x5f, 0xbc, 0xa9, 0xd8, 0x8f, 0x34, 0x14, 0xf4, 0x4f, 0x02, 0xa9, 0xfd, 0x7b, 0x03, 0xa9}},
      {"kActionWaitDispatchCallOffset", 0x642d74,
       {0x92, 0x48, 0xff, 0x97, 0xe0, 0x03, 0x13, 0xaa, 0xfd, 0x7b, 0x43, 0xa9, 0xf4, 0x4f, 0x42, 0xa9}},
      {"kChangeMutationCallOffset", 0x57a224,
       {0x00, 0x01, 0x3f, 0xd6, 0xf3, 0x02, 0x00, 0xb4, 0xe0, 0x03, 0x15, 0xaa, 0xbd, 0x8e, 0x02, 0x94}},
  };
  // Four iOS-only checks.  They are deliberately outside the original 16-item
  // loop: three are the return anchors the 514/516/586 resource wire mapping
  // consumes, and the area-effect factory has no original 524 consumer.  They
  // stay fail-closed but their presence proves nothing about the 16.
  static const RemainingRuntimeHookFingerprint kPlatformExtraEntries[] = {
      {"kPeriodicResourceReturnOffset", 0x60dd8c,
       {0xe0, 0x03, 0x13, 0xaa, 0x14, 0x3e, 0x00, 0x94, 0x36, 0x3a, 0xf9, 0x97, 0xf6, 0x03, 0x00, 0xaa}},
      {"kDeathOwnerResourceReturnOffset", 0x64c8fc,
       {0xe0, 0x03, 0x16, 0xaa, 0x5b, 0x3f, 0xf8, 0x97, 0xf8, 0x0f, 0x00, 0xf9, 0xf8, 0x03, 0x15, 0xaa}},
      {"kDeathOpponentResourceReturnOffset", 0x64c870,
       {0xe0, 0x03, 0x16, 0xaa, 0x7e, 0x3f, 0xf8, 0x97, 0xf4, 0x03, 0x00, 0xaa, 0xe0, 0x03, 0x13, 0xaa}},
      {"kAreaEffectObjectFactoryOffset", 0x6154a4,
       {0xf4, 0x4f, 0xbe, 0xa9, 0xfd, 0x7b, 0x01, 0xa9, 0xfd, 0x43, 0x00, 0x91, 0xf3, 0x03, 0x00, 0xaa}},
  };
  static const RemainingRuntimeEntryPlus4Form kEntryPlus4Forms[] = {
      {"kActionWaitUpdateOffset", 0x642d1c, 0x642d20, 0x1366c80, 0xa90157f6u, 0xa9bc5ff8u},
  };
  // The map is the coverage contract: a Direct item must have a kEntries row,
  // and every kEntries row must be a Direct original item.  A CarrierSpan
  // item must resolve to a real installed carrier row at its anchored iOS
  // RVA; those rows are attested below, not merely declared.
  for (const RemainingRuntimeOriginalItem &item : kOriginalItems) {
    std::uint64_t mapped_offset = 0;
    if (!telemetry_anchor_value(item.anchor, &mapped_offset) || mapped_offset == 0) {
      CRPROBE_LOGE("remaining-runtime original item has no anchor anchor=%s", item.anchor);
      return false;
    }
    if (item.proof == RemainingRuntimeProof::CarrierSpan) {
      bool found = false;
      for (const RemainingRuntimeCarrierItem &carrier : kCarrierItems) {
        if (std::strcmp(carrier.anchor, item.anchor) == 0) {
          found = true;
          break;
        }
      }
      if (!found) {
        CRPROBE_LOGE("remaining-runtime carrier item has no installed form anchor=%s", item.anchor);
        return false;
      }
      continue;
    }
    bool found = false;
    for (const RemainingRuntimeHookFingerprint &entry : kEntries) {
      if (std::strcmp(entry.anchor, item.anchor) == 0) {
        found = true;
        break;
      }
    }
    if (!found) {
      CRPROBE_LOGE("remaining-runtime direct item has no byte row anchor=%s", item.anchor);
      return false;
    }
  }
  for (const RemainingRuntimeHookFingerprint &entry : kEntries) {
    bool direct = false;
    for (const RemainingRuntimeOriginalItem &item : kOriginalItems) {
      if (item.proof == RemainingRuntimeProof::Direct &&
          std::strcmp(item.anchor, entry.anchor) == 0) {
        direct = true;
        break;
      }
    }
    if (!direct) {
      CRPROBE_LOGE("remaining-runtime byte row is not an original item anchor=%s", entry.anchor);
      return false;
    }
  }
  const auto verify_fingerprint = [&](const RemainingRuntimeHookFingerprint &entry) -> bool {
    std::uint64_t offset = 0;
    if (!telemetry_anchor_value(entry.anchor, &offset) || offset != entry.offset) {
      CRPROBE_LOGE("remaining-runtime fingerprint anchor mismatch anchor=%s", entry.anchor);
      return false;
    }
    bool mapped = false, readable = false, executable = false;
    if (!address_region_facts(image.base + offset, &mapped, &readable, nullptr, &executable) || !mapped ||
        !readable || !executable) {
      CRPROBE_LOGE("remaining-runtime fingerprint region mismatch anchor=%s", entry.anchor);
      return false;
    }
    std::uint8_t bytes[16] = {};
    if (!read_bytes(image.base + offset, bytes, sizeof(bytes))) return false;
    // C19-B: do not skip the per-build instrumentation word globally. The
    // measured RT-02 pair supplies its own word; b15ipa/g15 were measured
    // equal to the common kEntries bytes.
    const std::uint8_t *expected = entry.bytes;
    if (b04_carrier_rows) {
      for (const RemainingRuntimeCarrierSpan &pair : kB04CarrierSpans) {
        if (std::strcmp(pair.anchor, entry.anchor) == 0) {
          expected = pair.bytes;
          break;
        }
      }
    } else {
      for (const RemainingRuntimePairSpan &pair : kPairSpans) {
        if (std::strcmp(pair.image_sha256, identity.image_sha256) == 0 &&
            std::strcmp(pair.anchor, entry.anchor) == 0) {
          expected = pair.bytes;
          break;
        }
      }
    }
    // B24: the ActionWait update carrier patches entry+4 rather than the entry
    // word.  Check the displaced first word, the exact branch target and the
    // recorder replay before comparing the installed 16 bytes.
    for (const RemainingRuntimeEntryPlus4Form &form : kEntryPlus4Forms) {
      if (std::strcmp(form.anchor, entry.anchor) != 0) continue;
      std::uint32_t first = 0, patch = 0, replay = 0;
      if (!read_u32(image.base + form.entry, &first) || first != form.first) {
        CRPROBE_LOGE("remaining-runtime entry+4 carrier lost its first word anchor=%s", entry.anchor);
        return false;
      }
      if (!read_u32(image.base + form.patch, &patch)) return false;
      const auto delta = static_cast<std::int64_t>(form.cave) - static_cast<std::int64_t>(form.patch);
      const std::uint32_t expected_patch =
          0x14000000u | (static_cast<std::uint32_t>(delta >> 2) & 0x3ffffffu);
      if (patch != expected_patch) {
        CRPROBE_LOGE("remaining-runtime entry+4 carrier branch mismatch anchor=%s", entry.anchor);
        return false;
      }
      if (!read_u32(image.base + form.cave, &replay) || replay != form.original) {
        CRPROBE_LOGE("remaining-runtime entry+4 recorder replay mismatch anchor=%s", entry.anchor);
        return false;
      }
    }
    // B05/C01: the three entries that also carry a full-entry branch must be
    // verified in their installed form: the entry word is the leaf branch,
    // entry+4 is the existing T3 recorder, and the leaf replays the exact
    // displaced stock word and continues at entry+4. Verifying the stock
    // entry bytes here would reject the real installed product (R01/R3).
    std::uint8_t carrier_expected[16] = {};
    const struct {
      const char *anchor;
      std::uint64_t entry;
      std::uint64_t cave;
      std::uint32_t recorder;
      std::uint32_t original;
    } kCarrierForms[] = {
        {"kResourceFixedDeltaOffset", 0x62827c, 0x136a980, 0x1434f980u, 0xa9be4ff4u},
        {"kResourceWholeDeltaOffset", 0x628824, 0x136ae00, 0x1434f836u, 0x5284e208u},
        {"kAreaEffectObjectTickOffset", 0x607cec, 0x136a480, 0x14357b44u, 0xd10503ffu},
    };
    for (const auto &form : kCarrierForms) {
      if (std::strcmp(form.anchor, entry.anchor) != 0) continue;
      std::uint32_t entry_word = 0, replay = 0;
      if (!read_u32(image.base + form.entry, &entry_word)) return false;
      const auto carrier_delta = static_cast<std::int64_t>(form.cave) - static_cast<std::int64_t>(form.entry);
      const std::uint32_t expected_entry =
          0x14000000u | (static_cast<std::uint32_t>(carrier_delta >> 2) & 0x3ffffffu);
      if (entry_word != expected_entry) continue;  // not the carrier form
      if (!read_u32(image.base + form.cave + 32, &replay) || replay != form.original) {
        CRPROBE_LOGE("remaining-runtime carrier replay mismatch anchor=%s", entry.anchor);
        return false;
      }
      std::memcpy(carrier_expected, expected, sizeof(carrier_expected));
      std::memcpy(carrier_expected, &expected_entry, sizeof(expected_entry));
      std::memcpy(carrier_expected + 4, &form.recorder, sizeof(form.recorder));
      expected = carrier_expected;
      break;
    }
    for (std::size_t index = 0; index < sizeof(bytes); ++index) {
      if (bytes[index] != expected[index]) {
        CRPROBE_LOGE("remaining-runtime fingerprint mismatch anchor=%s", entry.anchor);
        return false;
      }
    }
    return true;
  };
  // B05 installed-form attestation for the six CarrierSpan original items. The
  // anchored iOS RVA and the granted carrier row must name the same entry; the
  // real B05 helper then checks the branch, the displaced-word replay and the
  // continuation, which is the installed form of the original prologue bytes.
  const auto verify_carrier_span = [&](const RemainingRuntimeOriginalItem &item) -> bool {
    for (const RemainingRuntimeCarrierItem &carrier : kCarrierItems) {
      if (std::strcmp(carrier.anchor, item.anchor) != 0) continue;
      std::uint64_t offset = 0;
      const std::uint64_t row_entry = carrier.combat
          ? combat_carrier::kRows[carrier.index].entry
          : remaining_carrier::kRows[carrier.index].entry;
      if (!telemetry_anchor_value(item.anchor, &offset) || offset != row_entry) {
        CRPROBE_LOGE("remaining-runtime carrier anchor/row mismatch anchor=%s", item.anchor);
        return false;
      }
      const bool attested = carrier.combat
          ? remaining_combat_carrier_row_installed(carrier.index)
          : remaining_carrier_row_attested(carrier.index);
      if (!attested) {
        CRPROBE_LOGE("remaining-runtime carrier installed form mismatch anchor=%s", item.anchor);
      }
      return attested;
    }
    CRPROBE_LOGE("remaining-runtime carrier item has no installed form anchor=%s", item.anchor);
    return false;
  };
  // Android 2193: the shared-provider dependency gate seeds the accumulated
  // result and is evaluated before the 16-item loop, not after it.
  bool verified = verify_remaining_runtime_shared_hook_dependencies();
  // Android 2194-2204: all sixteen original items in original order, each in
  // its real installed form.  A mismatch clears the accumulated result and the
  // loop continues, exactly like the original `verified = false;` body.
  for (const RemainingRuntimeOriginalItem &item : kOriginalItems) {
    bool item_ok = false;
    if (item.proof == RemainingRuntimeProof::Direct) {
      for (const RemainingRuntimeHookFingerprint &entry : kEntries) {
        if (std::strcmp(entry.anchor, item.anchor) != 0) continue;
        item_ok = verify_fingerprint(entry);
        break;
      }
    } else {
      item_ok = verify_carrier_span(item);
    }
    if (!item_ok) verified = false;
  }
  // The four iOS-only rows stay fail-closed but are outside the original 16:
  // the mandatory whole-image identity already fixes these bytes, so they can
  // only repeat an accepted image's bytes and never widen or narrow Android's
  // sixteen-item acceptance domain.
  for (const RemainingRuntimeHookFingerprint &entry : kPlatformExtraEntries) {
    if (!verify_fingerprint(entry)) verified = false;
  }
  return verified;
}

// Android 2205-2247. The area-damage eligibility entry is attested, never
// patched: the iOS equivalent of the prologue gate is the approved
// (LC_UUID, whole-file SHA-256) pair plus
// the recorded 16 native bytes at the anchored iOS RVA. The Android
// RWX/JIT entry patch is forbidden and is not reproduced.
struct RemainingRecorderSite {
  std::uint64_t entry_offset;
  std::uint32_t stub_word;
  std::uint64_t cave_offset;
};

// SITES[17..26] (patch-log.tsv).  s19/s23 have no T1 body row but are still
// patched by telemetry-3 and are part of the CU-000528 aggregate.
static const RemainingRecorderSite kRemainingRecorderSites[] = {
    {0x62827c, 0x1434f980u, 0x1366880},  // s17 kResourceFixedDelta
    {0x628824, 0x1434f836u, 0x1366900},  // s18 kResourceWholeDelta
    {0x60c79c, 0x14356878u, 0x1366980},  // s19 kCharacterSpawnHelper
    {0x607cec, 0x14357b44u, 0x1366a00},  // s20 kAreaEffectObjectTick
    {0x597fb0, 0x14373ab3u, 0x1366a80},  // s21 kActionSpawnToLocationExecute
    {0x616cc0, 0x14353f8fu, 0x1366b00},  // s22 kPendingObjectAdd
    {0x61fb3c, 0x14351c10u, 0x1366b80},  // s23 kActionSpawnMode1ChildCreate
    {0x57a1e4, 0x1437b286u, 0x1366c00},  // s24 kChangeGameObjectDataExecute
    {0x642d1c, 0x14348fd8u, 0x1366c80},  // s25 kActionWaitUpdate
    {0x60fa1c, 0x14355cb8u, 0x1366d00},  // s26 kAreaDamageEligible
};

bool remaining_recorder_site_installed(const EngineImage &image, const RemainingRecorderSite &site) {
  if (!image.located || image.base == 0) return false;
  std::uint32_t stub_word = 0;
  if (!read_u32(image.base + site.entry_offset + 4, &stub_word) || stub_word != site.stub_word) return false;
  std::int64_t imm26 = static_cast<std::int64_t>(stub_word & 0x03ffffffu);
  if ((imm26 & 0x02000000) != 0) imm26 -= 0x04000000;
  const std::uint64_t branch_pc = image.base + site.entry_offset + 4;
  const std::uint64_t target =
      static_cast<std::uint64_t>(static_cast<std::int64_t>(branch_pc) + imm26 * 4);
  return target == image.base + site.cave_offset;
}

bool remaining_recorder_sites_installed(std::uint32_t first, std::uint32_t last) {
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  if (first > last || last >= sizeof(kRemainingRecorderSites) / sizeof(kRemainingRecorderSites[0])) return false;
  for (std::uint32_t index = first; index <= last; ++index) {
    if (!remaining_recorder_site_installed(image, kRemainingRecorderSites[index])) return false;
  }
  return true;
}

// Defined at the end of this fragment (the carrier body and its original live
// with the native bridge lane). Android 2205-2247 installs the eligibility
// trampoline; on iOS the same body is the granted full-entry carrier.
bool remaining_install_eligibility_carrier();

bool install_remaining_area_damage_eligible_hook() {
  return remaining_install_eligibility_carrier();
}

// Android 2249-2265. iOS has no independent inline-hook install; the
// independent gate is the attested entry set plus the area-damage entry
// attestation, and the four shared-provider flags are stored separately so a
// missing provider is visible instead of collapsed into one boolean.
bool g_remaining_area_lifecycle_bound = false;
bool g_remaining_tower_aggro_bound = false;
bool g_remaining_tower_activation_bound = false;
bool g_remaining_lifetime_bound = false;

void remaining_refresh_installed_state() {
  const RemainingProviderBinding binding{g_remaining_area_lifecycle_bound, g_remaining_tower_aggro_bound,
                                         g_remaining_tower_activation_bound, g_remaining_lifetime_bound};
  g_remaining_installed_state =
      probe_remaining_installed_state(g_remaining_attested, g_remaining_area_damage_hook_installed, binding);
}

void mark_remaining_runtime_shared_hooks_bound(bool area_lifecycle, bool tower_aggro, bool tower_activation,
                                               bool lifetime) {
  g_remaining_area_lifecycle_bound = area_lifecycle;
  g_remaining_tower_aggro_bound = tower_aggro;
  g_remaining_tower_activation_bound = tower_activation;
  g_remaining_lifetime_bound = lifetime;
  remaining_refresh_installed_state();
}


// ---------------------------------------------------------------------------
// Android 1464-1815: the remaining native call-site bodies. Android reaches
// every one of them through an inline hook installed at a libg entry; the iOS
// pinned image has no patchable entry (runtime __TEXT patch / trampoline is
// forbidden), so each body keeps the exact Android gates and receives the
// native frame it used to read as an explicit input. The original-entry
// call/return bracket that the Android hook owns cannot be reproduced, so
// these units stay body-only in the ledger.
// ---------------------------------------------------------------------------

// Android 1464-1503 (ActionSpawnToLocation execute, context-build half).
// Android pushes the context on a thread-local stack, calls the original
// execute, then pops; that bracket is the missing half here. The source fact
// is the measured ObjectView instead of an ObjectManager capture.
[[maybe_unused]] bool remaining_action_spawn_to_location_execute_hook(
    const Capture &capture, const void *action_data, const void *action_context,
    RemainingActionSpawnContext *pending) {
  if (pending == nullptr) return false;
  *pending = {};
  std::uint64_t execute_vtable = 0;
  if (!remaining_anchor_offset("kActionSpawnToLocationStaticVtableOffset", &execute_vtable)) return false;
  if (action_data == nullptr || action_context == nullptr ||
      remaining_vtable_offset(reinterpret_cast<std::uint64_t>(action_data)) != execute_vtable ||
      !remaining_range_readable(action_context, 0x10)) {
    return false;
  }
  std::uint64_t source_address = 0;
  if (!read_u64(reinterpret_cast<std::uint64_t>(action_context) + 0x08, &source_address)) return false;
  const ObjectView *const source_view =
      remaining_object_at_address(capture, static_cast<std::uintptr_t>(source_address));
  const TelemetryFact source_fact = source_view != nullptr ? telemetry_make_fact(*source_view) : TelemetryFact{};
  const std::uint64_t source_data = source_address != 0 ? remaining_object_data(source_address) : 0;
  pending->generation = static_cast<std::uint64_t>(capture.generation);
  pending->state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  pending->tick = capture.tick;
  pending->source_pointer = reinterpret_cast<const void *>(source_address);
  pending->source_native_object_id = static_cast<std::uint32_t>(source_fact.native_object_id);
  pending->source = source_fact;
  pending->source_vtable_offset = remaining_vtable_offset(source_address);
  pending->active = source_fact.validated && source_fact.present;
  pending->active =
      pending->active && remaining_data_global_id(source_data, &pending->source_data_global_id);
  pending->active = pending->active && remaining_data_global_id(reinterpret_cast<std::uint64_t>(action_data),
                                                                &pending->action_data_global_id);
  pending->active = pending->active && pending->source_vtable_offset != 0;
  pending->action_mode = -1;
  if (remaining_range_readable(action_data, 0xf0)) {
    std::uint32_t mode = 0;
    if (read_u32(reinterpret_cast<std::uint64_t>(action_data) + 0xec, &mode)) {
      pending->action_mode = static_cast<std::int32_t>(mode);
    }
  }
  if (remaining_range_readable(action_data, cr_remaining_runtime::kActionSpawnToLocationDataOffset +
                                              sizeof(void *))) {
    std::uint64_t expected_child_data = 0;
    if (read_u64(reinterpret_cast<std::uint64_t>(action_data) +
                     cr_remaining_runtime::kActionSpawnToLocationDataOffset,
                 &expected_child_data)) {
      (void)remaining_data_global_id(expected_child_data, &pending->expected_child_data_global_id);
    }
  }
  return pending->active;
}

// Android 1505-1543 (pending object add). Android consumes the thread-local
// execute context (depth != 0) and calls the original object-add entry
// afterwards; the context is explicit here and the original call is absent.
[[maybe_unused]] bool remaining_pending_object_add_hook(const RemainingActionSpawnContext &context,
                                                       bool object_manager_present, const void *object) {
  if (!object_manager_present || object == nullptr || !context.active) return false;
  RemainingPendingActionSpawn pending;
  pending.active = true;
  pending.generation = context.generation;
  pending.state_epoch = context.state_epoch;
  pending.tick = context.tick;
  pending.source_pointer = context.source_pointer;
  pending.source_native_object_id = context.source_native_object_id;
  pending.source = context.source;
  pending.source_vtable_offset = context.source_vtable_offset;
  pending.source_data_global_id = context.source_data_global_id;
  pending.action_data_global_id = context.action_data_global_id;
  pending.child_pointer = object;
  remaining_lock(g_remaining_pending_action_spawn_lock);
  RemainingPendingActionSpawn *available = nullptr;
  for (RemainingPendingActionSpawn &candidate : g_remaining_pending_action_spawns.get()) {
    if (candidate.active && candidate.generation == pending.generation &&
        candidate.state_epoch == pending.state_epoch && candidate.child_pointer == object) {
      available = &candidate;
      break;
    }
    if (!candidate.active && available == nullptr) available = &candidate;
  }
  if (available != nullptr) *available = pending;
  remaining_unlock(g_remaining_pending_action_spawn_lock);
  if (available == nullptr) {
    remaining_reject_impl(pending.generation, pending.state_epoch, pending.tick, 1538);
    return false;
  }
  return true;
}

// Android 1545-1572 (ActionWait update). The Android body pushes the exact
// runtime on a thread-local scope, calls the original update and pops. The
// scope stack and the original call are absent on iOS, so the body returns the
// exactness verdict its consumer (tower activation) tests.
[[maybe_unused]] bool remaining_action_wait_update_hook(const Capture &capture, const void *wait_runtime) {
  if (!remaining_capture_context_still_current(static_cast<std::uint64_t>(capture.generation),
                                               static_cast<std::uint64_t>(capture.state_epoch), capture.tick)) {
    return false;
  }
  if (!remaining_range_readable(wait_runtime,
                                cr_remaining_runtime::kActionRuntimeOwnerOffset + sizeof(void *))) {
    return false;
  }
  std::uint64_t wait_static = 0;
  if (!read_u64(reinterpret_cast<std::uint64_t>(wait_runtime) +
                    cr_remaining_runtime::kActionRuntimeStaticDataOffset,
                &wait_static)) {
    return false;
  }
  // A vtable mismatch is outside the exact tower-activation observable; only
  // an attested ActionWait is exact (Android 1552-1554).
  std::uint64_t wait_static_vtable = 0;
  std::uint64_t wait_runtime_vtable = 0;
  if (!remaining_anchor_offset("kActionWaitStaticVtableOffset", &wait_static_vtable) ||
      !remaining_anchor_offset("kActionWaitRuntimeVtableOffset", &wait_runtime_vtable)) {
    return false;
  }
  return remaining_vtable_offset(reinterpret_cast<std::uint64_t>(wait_runtime)) == wait_runtime_vtable &&
         remaining_vtable_offset(wait_static) == wait_static_vtable;
}

// Android 1575-1611 (resource source validation). Same predicate over the same
// measured fields; the source fact is the measured ObjectView and readability
// is the read-only region probe (no page is written or made executable).
[[maybe_unused]] bool remaining_validate_resource_source(
    const Capture &capture, const ObjectView &source, cr_remaining_runtime::ResourceDeltaCause cause,
    std::int32_t amount_argument, TelemetryFact *source_fact, std::int32_t *configured_amount,
    std::int32_t *resource_owner) {
  (void)capture;
  if (source_fact == nullptr || configured_amount == nullptr || resource_owner == nullptr ||
      source.address == 0 ||
      !remaining_range_readable(reinterpret_cast<const void *>(source.address),
                                cr_remaining_runtime::kObjectDataOffset + sizeof(void *))) {
    return false;
  }
  *source_fact = telemetry_make_fact(source);
  if (!source_fact->validated || !source_fact->present ||
      (source_fact->owner != 0 && source_fact->owner != 1)) {
    return false;
  }
  const std::uint64_t data = remaining_object_data(static_cast<std::uint64_t>(source.address));
  if (data == 0 ||
      !remaining_range_readable(reinterpret_cast<const void *>(data),
                                cr_remaining_runtime::kManaOnDeathForOpponentOffset + sizeof(std::int32_t))) {
    return false;
  }
  switch (cause) {
  case cr_remaining_runtime::ResourceDeltaCause::Periodic: {
    std::uint8_t enabled = 0;
    std::uint32_t interval = 0;
    std::uint32_t collect = 0;
    (void)read_u8(data + cr_remaining_runtime::kManaGenerationEnabledOffset, &enabled);
    (void)read_u32(data + cr_remaining_runtime::kManaGenerateTimeMsOffset, &interval);
    (void)read_u32(data + cr_remaining_runtime::kManaCollectAmountOffset, &collect);
    *configured_amount = static_cast<std::int32_t>(collect);
    *resource_owner = source_fact->owner;
    return enabled != 0 && static_cast<std::int32_t>(interval) > 0 &&
           *configured_amount == amount_argument;
  }
  case cr_remaining_runtime::ResourceDeltaCause::DeathOwner: {
    std::uint32_t configured = 0;
    (void)read_u32(data + cr_remaining_runtime::kManaOnDeathOffset, &configured);
    *configured_amount = static_cast<std::int32_t>(configured);
    *resource_owner = source_fact->owner;
    return *configured_amount == amount_argument;
  }
  case cr_remaining_runtime::ResourceDeltaCause::DeathOpponent: {
    std::uint32_t configured = 0;
    (void)read_u32(data + cr_remaining_runtime::kManaOnDeathForOpponentOffset, &configured);
    *configured_amount = static_cast<std::int32_t>(configured);
    *resource_owner = source_fact->owner ^ 1;
    return *configured_amount == amount_argument;
  }
  case cr_remaining_runtime::ResourceDeltaCause::None:
    break;
  }
  return false;
}

// Android 1614-1668 (resource delta bridge). The Android body wraps the native
// resource call: pre-read, original, post-read. On iOS the two reads are the
// consecutive measured elixir values and the original call is the game tick
// between two captures, so the wrapper is supplied by the caller; the body
// owns the exact cause classification, source validation, accept/reject
// arithmetic and the record build.
struct RemainingResourceDeltaOutcome {
  bool capture = false;
  bool publish = false;
  bool reject = false;
  std::int32_t pre = kRemainingRuntimeUnset;
  std::int32_t post = kRemainingRuntimeUnset;
  std::int32_t actual = 0;
  std::int32_t amount_argument = 0;
  std::int32_t configured_amount = kRemainingRuntimeUnset;
  std::int32_t resource_owner = kRemainingRuntimeUnset;
  cr_remaining_runtime::ResourceDeltaCause cause = cr_remaining_runtime::ResourceDeltaCause::None;
  TelemetryFact source;
  TelemetryRemainingEvent record;
};

[[maybe_unused]] RemainingResourceDeltaOutcome remaining_resource_delta_bridge(
    const Capture &capture, const ObjectView *source, std::uintptr_t hook_offset,
    std::uintptr_t caller_offset, std::int32_t amount_argument, std::int32_t pre, std::int32_t post) {
  RemainingResourceDeltaOutcome outcome;
  outcome.cause = cr_remaining_runtime::classify_resource_delta(hook_offset, caller_offset);
  outcome.pre = pre;
  outcome.post = post;
  outcome.amount_argument = amount_argument;
  outcome.capture = outcome.cause != cr_remaining_runtime::ResourceDeltaCause::None;
  if (!outcome.capture) return outcome;
  const bool resource_readable = pre != kRemainingRuntimeUnset && post != kRemainingRuntimeUnset;
  bool source_valid = false;
  if (source != nullptr) {
    source_valid = remaining_validate_resource_source(capture, *source, outcome.cause, amount_argument,
                                                     &outcome.source, &outcome.configured_amount,
                                                     &outcome.resource_owner);
  }
  const std::int64_t requested =
      cr_remaining_runtime::requested_resource_delta_fixed(outcome.cause, amount_argument);
  const std::int64_t actual = static_cast<std::int64_t>(post) - static_cast<std::int64_t>(pre);
  if (!resource_readable || !source_valid || pre < 0 || post < pre || requested <= 0 ||
      requested > 0x7fffffffLL || actual < 0 || actual > requested || actual > 0x7fffffffLL) {
    outcome.reject = true;
    return outcome;
  }
  // A call made at the elixir cap is an attempted generation, not a delta.
  if (actual == 0) return outcome;
  outcome.actual = static_cast<std::int32_t>(actual);
  outcome.record = remaining_base_record(capture, RemainingRawKind::ResourceDelta, hook_offset,
                                         caller_offset);
  outcome.record.source = outcome.source;
  outcome.record.resource_pre = pre;
  outcome.record.resource_post = post;
  outcome.record.resource_delta = outcome.actual;
  outcome.record.amount = amount_argument;
  outcome.record.configured_amount = outcome.configured_amount;
  outcome.record.resource_owner = outcome.resource_owner;
  switch (outcome.cause) {
  case cr_remaining_runtime::ResourceDeltaCause::Periodic:
    outcome.record.resource_cause = "periodic";
    break;
  case cr_remaining_runtime::ResourceDeltaCause::DeathOwner:
    outcome.record.resource_cause = "death_owner";
    break;
  case cr_remaining_runtime::ResourceDeltaCause::DeathOpponent:
    outcome.record.resource_cause = "death_opponent";
    break;
  case cr_remaining_runtime::ResourceDeltaCause::None:
    break;
  }
  outcome.record.committed = true;
  // Android 1666: resource-delta records are complete-context records.
  outcome.record.complete_context = true;
  outcome.publish = true;
  return outcome;
}

// Android 1670-1674 (whole-delta entry). The cause is still decided by the
// caller-return pair, so the measured periodic edge passes
// kPeriodicResourceReturnOffset.
[[maybe_unused]] RemainingResourceDeltaOutcome remaining_resource_whole_bridge(
    const Capture &capture, const ObjectView *source, std::uintptr_t caller_offset,
    std::int32_t amount_argument, std::int32_t pre, std::int32_t post) {
  return remaining_resource_delta_bridge(capture, source, cr_remaining_runtime::kResourceWholeDeltaOffset,
                                         caller_offset, amount_argument, pre, post);
}

// Android 1676-1680 (fixed-delta entry). No iOS measured edge can supply this
// caller-return pair today (death-opponent resource transfer), so this body has
// no caller.
[[maybe_unused]] RemainingResourceDeltaOutcome remaining_resource_fixed_bridge(
    const Capture &capture, const ObjectView *source, std::uintptr_t caller_offset,
    std::int32_t amount_argument, std::int32_t pre, std::int32_t post) {
  return remaining_resource_delta_bridge(capture, source, cr_remaining_runtime::kResourceFixedDeltaOffset,
                                         caller_offset, amount_argument, pre, post);
}

// Android 1682-1738 (spawn-helper begin). Android installs the
// character-spawn-helper inline hook and queues the pending attach from the
// caller return offset, then tail-calls the original helper (always returning
// false). The caller return address is explicit here; there is no install.
[[maybe_unused]] bool remaining_spawn_helper_begin_bridge(const Capture &capture, const void *source,
                                                          const void *child_data, const void *caller_address) {
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  std::uint64_t helper_return_anchor = 0;
  if (!remaining_anchor_offset("kSpawnAttachHelperReturnOffset", &helper_return_anchor)) return false;
  if (remaining_caller_offset(reinterpret_cast<std::uint64_t>(caller_address), image.base) !=
      helper_return_anchor) {
    return false;
  }
  std::int32_t child_data_global_id = kRemainingRuntimeGlobalIdUnset;
  const bool source_readable =
      remaining_range_readable(source, cr_remaining_runtime::kObjectDataOffset + sizeof(void *));
  const std::uint64_t source_data =
      source_readable ? remaining_object_data(reinterpret_cast<std::uint64_t>(source)) : 0;
  const bool source_data_readable =
      remaining_range_readable(reinterpret_cast<const void *>(source_data),
                                cr_remaining_runtime::kSpawnAttachOffset + sizeof(std::uint8_t));
  std::uint8_t spawn_attach = 0;
  const bool exact = source != nullptr && source_readable && child_data != nullptr &&
                     remaining_data_global_id(reinterpret_cast<std::uint64_t>(child_data),
                                              &child_data_global_id) &&
                     source_data_readable &&
                     read_u8(source_data + cr_remaining_runtime::kSpawnAttachOffset, &spawn_attach) &&
                     spawn_attach != 0;
  if (!exact) {
    // The helper/caller pair is shared by ordinary character creation; a
    // clear static SpawnAttach flag is outside this observable, not a
    // failed capture (Android 1698-1703).
    return false;
  }
  std::uint32_t source_native_object_id = 0;
  std::uint32_t raw_native_id = 0;
  if (read_u32(reinterpret_cast<std::uint64_t>(source) + cr_remaining_runtime::kObjectNativeIdOffset,
               &raw_native_id)) {
    source_native_object_id = raw_native_id;
  }
  remaining_lock(g_remaining_pending_spawn_attach_lock);
  RemainingPendingSpawnAttach *available = nullptr;
  for (RemainingPendingSpawnAttach &pending : g_remaining_pending_spawn_attaches.get()) {
    if (pending.active && pending.generation == static_cast<std::uint64_t>(capture.generation) &&
        pending.state_epoch == static_cast<std::uint64_t>(capture.state_epoch) &&
        pending.source_pointer == source && pending.child_pointer == nullptr &&
        pending.child_data_global_id == child_data_global_id) {
      remaining_unlock(g_remaining_pending_spawn_attach_lock);
      return false;
    }
    if (!pending.active && available == nullptr) available = &pending;
  }
  if (available != nullptr) {
    available->active = true;
    available->generation = static_cast<std::uint64_t>(capture.generation);
    available->state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
    available->tick = capture.tick;
    available->source_pointer = source;
    available->source_native_object_id = source_native_object_id;
    available->child_data_global_id = child_data_global_id;
  }
  remaining_unlock(g_remaining_pending_spawn_attach_lock);
  if (available == nullptr) {
    remaining_reject_impl(static_cast<std::uint64_t>(capture.generation),
                          static_cast<std::uint64_t>(capture.state_epoch), capture.tick, 1727);
  }
  // The tail-call of the original helper is absent on iOS; the queued context
  // survives independently, exactly as in Android.
  return false;
}

// Android 1740-1815 (ChangeGameObjectData execute). Android snapshots the pre
// data pointer, calls the original execute, then re-reads the subject. The
// pre/post data pointers are explicit here (no execute interception); the
// subject identity, expected character/projectile data and exact transition
// test are the Android gates.
[[maybe_unused]] bool remaining_transform_execute_hook(const Capture &capture, const void *action_data,
                                                       const void *action_context, const void *data_before,
                                                       const void *data_after) {
  const std::uint64_t generation = static_cast<std::uint64_t>(capture.generation);
  const std::uint64_t state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  if (!remaining_capture_context_still_current(generation, state_epoch, capture.tick)) return false;
  const bool readable =
      remaining_range_readable(action_data,
                               cr_remaining_runtime::kChangeResetTargetOffset + sizeof(std::uint8_t)) &&
      remaining_range_readable(action_context, 0x08 + sizeof(void *));
  std::uint64_t transform_vtable = 0;
  if (!remaining_anchor_offset("kChangeGameObjectDataVtableOffset", &transform_vtable)) {
    remaining_reject_impl(generation, state_epoch, capture.tick, 1786);
    return false;
  }
  const bool action_exact =
      readable &&
      remaining_vtable_offset(reinterpret_cast<std::uint64_t>(action_data)) == transform_vtable;
  std::uint64_t subject = 0;
  std::uint64_t expected_character = 0;
  std::uint64_t expected_projectile = 0;
  if (action_exact) {
    (void)read_u64(reinterpret_cast<std::uint64_t>(action_context) + 0x08, &subject);
    (void)read_u64(reinterpret_cast<std::uint64_t>(action_data) +
                       cr_remaining_runtime::kChangeNewCharacterDataOffset,
                   &expected_character);
    (void)read_u64(reinterpret_cast<std::uint64_t>(action_data) +
                       cr_remaining_runtime::kChangeNewProjectileDataOffset,
                   &expected_projectile);
  }
  const ObjectView *const subject_view =
      action_exact ? remaining_object_at_address(capture, static_cast<std::uintptr_t>(subject)) : nullptr;
  const TelemetryFact before_fact = subject_view != nullptr ? telemetry_make_fact(*subject_view) : TelemetryFact{};
  std::int32_t before_id = kRemainingRuntimeGlobalIdUnset;
  std::int32_t expected_character_id = kRemainingRuntimeGlobalIdUnset;
  std::int32_t expected_projectile_id = kRemainingRuntimeGlobalIdUnset;
  bool pre_valid = false;
  if (action_exact) {
    pre_valid = before_fact.validated && before_fact.present &&
                remaining_data_global_id(reinterpret_cast<std::uint64_t>(data_before), &before_id);
    if (expected_character != 0) {
      pre_valid = pre_valid && remaining_data_global_id(expected_character, &expected_character_id);
    }
    if (expected_projectile != 0) {
      pre_valid = pre_valid && remaining_data_global_id(expected_projectile, &expected_projectile_id);
    }
  }
  if (!action_exact || !pre_valid) {
    remaining_reject_impl(generation, state_epoch, capture.tick, 1786);
    return false;
  }
  if (data_after == data_before) return false;
  const ObjectView *const after_view =
      remaining_object_at_address(capture, static_cast<std::uintptr_t>(subject));
  const TelemetryFact after_fact = after_view != nullptr ? telemetry_make_fact(*after_view) : TelemetryFact{};
  std::int32_t after_id = kRemainingRuntimeGlobalIdUnset;
  const bool exact_transition =
      after_fact.validated && after_fact.present &&
      after_fact.native_object_id == before_fact.native_object_id &&
      remaining_data_global_id(reinterpret_cast<std::uint64_t>(data_after), &after_id) &&
      cr_remaining_runtime::exact_transform_transition(reinterpret_cast<std::uintptr_t>(data_before),
                                                       reinterpret_cast<std::uintptr_t>(data_after),
                                                       static_cast<std::uintptr_t>(expected_character),
                                                       static_cast<std::uintptr_t>(expected_projectile));
  if (!exact_transition) {
    remaining_reject_impl(generation, state_epoch, capture.tick, 1798);
    return false;
  }
  // Original Android producer offset (wire identity), not the iOS RVA.
  TelemetryRemainingEvent record =
      remaining_base_record(capture, RemainingRawKind::Transform,
                            cr_remaining_runtime::kChangeGameObjectDataExecuteOffset);
  record.entity = after_fact;
  std::uint8_t reset_target = 0;
  if (read_u8(reinterpret_cast<std::uint64_t>(action_data) + cr_remaining_runtime::kChangeResetTargetOffset,
              &reset_target)) {
    record.reset_target = reset_target != 0;
  }
  // Android 1793-1813: wire the measured transform ids and classify the
  // transition from the data pointer the Android body compares.
  record.data_before_global_id = before_id;
  record.data_after_global_id = after_id;
  record.expected_character_data_global_id = expected_character_id;
  record.expected_projectile_data_global_id = expected_projectile_id;
  if (reinterpret_cast<std::uint64_t>(data_after) == expected_character) {
    record.transform_kind = RemainingTransformKind::Character;
    record.configured_data_global_id = expected_character_id;
  } else {
    record.transform_kind = RemainingTransformKind::Projectile;
    record.configured_data_global_id = expected_projectile_id;
  }
  record.complete_context = true;
  publish_remaining_record(record);
  return true;
}

// Android 1826-1946 (remaining_area_damage_eligible_hook). The Android body
// wraps the native bool(subject, source, option) predicate installed at
// kAreaDamageEligibleOffset by an RWX trampoline. On iOS that install is
// forbidden (runtime __TEXT writes, mprotect, RWX and JIT are not used) and
// the canonical build-time patch table publishes only the two
// kAuthority*/kSetter* slots, so this entry has no legal install site. The
// original libg predicate cannot be reached; the native result is therefore
// an explicit input, the CombatCaptureContext/ObjectManager is the measured
// observation capture, and the epoch/cache/identity/commit gates below are
// kept verbatim over that measured vector. Body-only: no install, caller or
// lifecycle exists in this lane.
[[maybe_unused]] std::uint64_t remaining_measured_class_vtable(const Capture &capture,
                                                             std::uintptr_t object) {
  const ObjectView *const view = remaining_object_at_address(capture, object);
  if (view != nullptr && view->object_vptr_ok && view->object_vptr_offset > 0) {
    return static_cast<std::uint64_t>(view->object_vptr_offset);
  }
  return remaining_vtable_offset(static_cast<std::uint64_t>(object));
}

[[maybe_unused]] bool remaining_area_damage_eligible_hook(const Capture &capture, std::uintptr_t subject,
                                                        std::uintptr_t source_or_area, std::int32_t option,
                                                        bool native_result) {
  const bool result = native_result;
  std::uint64_t character_vtable = 0;
  std::uint64_t area_vtable = 0;
  if (!telemetry_anchor_value("kCharacterVtableOffset", &character_vtable) ||
      !telemetry_anchor_value("kAreaEffectObjectVtableOffset", &area_vtable)) {
    return result;
  }

  // Android 1831-1855: exact hook plus both attested lifecycle providers.
  std::uint64_t fast_generation = 0;
  std::uint64_t fast_state_epoch = 0;
  const bool fast_epoch_valid =
      remaining_area_eligibility_fast_epoch(&fast_generation, &fast_state_epoch);
  remaining_lock(g_remaining_area_eligibility_cache_lock);
  if (fast_epoch_valid && remaining_area_eligibility_fast_epoch_matches(fast_generation, fast_state_epoch)) {
    remaining_area_eligibility_cache_refresh_locked(fast_generation, fast_state_epoch);
    RemainingAreaEligibilityCacheEntry *const fast_entry = remaining_area_eligibility_cache_find_locked(
        fast_generation, fast_state_epoch, subject, source_or_area, option);
    if (fast_entry != nullptr && fast_entry->result == result) {
      const ObjectView *const subject_view = remaining_object_at_address(capture, subject);
      const ObjectView *const source_view =
          source_or_area != 0 ? remaining_object_at_address(capture, source_or_area) : nullptr;
      const TelemetryFact subject_fact =
          subject_view != nullptr ? telemetry_make_fact(*subject_view) : TelemetryFact{};
      const TelemetryFact source_fact =
          source_view != nullptr ? telemetry_make_fact(*source_view) : TelemetryFact{};
      std::uint32_t subject_native_object_id = 0;
      std::uint32_t source_native_object_id = 0;
      const bool subject_id_ok = remaining_attested_native_object_id(subject_fact, &subject_native_object_id);
      const bool source_id_ok =
          source_or_area == 0 || remaining_attested_native_object_id(source_fact, &source_native_object_id);
      if (subject_id_ok && source_id_ok && fast_entry->subject_native_object_id == subject_native_object_id &&
          fast_entry->source_native_object_id == source_native_object_id &&
          remaining_area_eligibility_fast_epoch_matches(fast_generation, fast_state_epoch)) {
        remaining_unlock(g_remaining_area_eligibility_cache_lock);
        return result;
      }
    }
  }

  // Android 1857-1869: the measured capture is the materialized context;
  // require the exact Character/AreaEffect vtable pair.  Every other
  // predicate returns early without publishing or rejecting (Android has no
  // still-current gate here).
  const std::uint64_t generation = static_cast<std::uint64_t>(capture.generation);
  const std::uint64_t state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  remaining_area_eligibility_cache_refresh_locked(generation, state_epoch);
  if (remaining_measured_class_vtable(capture, subject) != character_vtable ||
      remaining_measured_class_vtable(capture, source_or_area) != area_vtable) {
    remaining_unlock(g_remaining_area_eligibility_cache_lock);
    return result;
  }

  // Android 1870-1879.
  const ObjectView *const subject_view = remaining_object_at_address(capture, subject);
  const ObjectView *const source_view =
      source_or_area != 0 ? remaining_object_at_address(capture, source_or_area) : nullptr;
  const TelemetryFact subject_fact =
      subject_view != nullptr ? telemetry_make_fact(*subject_view) : TelemetryFact{};
  const TelemetryFact source_fact =
      source_view != nullptr ? telemetry_make_fact(*source_view) : TelemetryFact{};
  std::uint32_t subject_native_object_id = 0;
  std::uint32_t source_native_object_id = 0;
  const bool fast_identity_valid =
      remaining_fast_native_object_id(subject_fact, false, &subject_native_object_id) &&
      remaining_fast_native_object_id(source_fact, source_or_area == 0, &source_native_object_id) &&
      remaining_measured_class_vtable(capture, subject) == character_vtable;
  if (!fast_identity_valid) {
    remaining_unlock(g_remaining_area_eligibility_cache_lock);
    remaining_reject_impl(generation, state_epoch, capture.tick, 1877);
    return result;
  }

  // Android 1881-1893.
  if (!remaining_capture_context_still_current(generation, state_epoch, capture.tick)) {
    remaining_unlock(g_remaining_area_eligibility_cache_lock);
    remaining_reject_impl(generation, state_epoch, capture.tick, 1883);
    return result;
  }
  RemainingAreaEligibilityCacheEntry *entry = remaining_area_eligibility_cache_find_locked(
      generation, state_epoch, subject, source_or_area, option);
  if (entry != nullptr && entry->subject_native_object_id == subject_native_object_id &&
      entry->source_native_object_id == source_native_object_id && entry->subject_pointer == subject &&
      entry->source_pointer == source_or_area && entry->result == result) {
    remaining_unlock(g_remaining_area_eligibility_cache_lock);
    return result;
  }

  // Android 1895-1921. capture_combat_entity reads the same committed entity
  // relation from the measured capture that the observation vector proved.
  // Original Android producer offset (wire identity), not the iOS RVA.
  TelemetryRemainingEvent record = remaining_base_record(
      capture, RemainingRawKind::AreaDamageEligibility, cr_remaining_runtime::kAreaDamageEligibleOffset);
  record.entity = subject_fact;
  record.source = source_fact;
  const bool source_valid = source_fact.validated && (source_or_area == 0 || source_fact.present) &&
                            source_fact.native_object_id == source_native_object_id;
  if (!subject_fact.validated || !subject_fact.present ||
      subject_fact.native_object_id != subject_native_object_id ||
      remaining_measured_class_vtable(capture, subject) != character_vtable || !source_valid) {
    remaining_unlock(g_remaining_area_eligibility_cache_lock);
    const bool subject_vector_valid = capture.count > 0;
    const bool source_vector_valid = capture.count > 0;
    const bool subject_committed = remaining_object_at_address(capture, subject) != nullptr;
    const bool source_committed =
        source_or_area != 0 && remaining_object_at_address(capture, source_or_area) != nullptr;
    if (subject_vector_valid && source_vector_valid && (!subject_committed || !source_committed)) {
      return result;
    }
    remaining_reject_impl(generation, state_epoch, capture.tick, 1919);
    return result;
  }
  if (!remaining_capture_context_still_current(generation, state_epoch, capture.tick)) {
    remaining_unlock(g_remaining_area_eligibility_cache_lock);
    remaining_reject_impl(generation, state_epoch, capture.tick, 1924);
    return result;
  }
  // Android 1929-1930: eligibility records are complete-context records.
  record.option = option != 0;
  record.result = result;
  record.complete_context = true;
  publish_remaining_record(record);
  if (entry == nullptr) {
    entry = remaining_area_eligibility_cache_store_slot_locked(subject, source_or_area, option);
  }
  *entry = RemainingAreaEligibilityCacheEntry{};
  entry->valid = true;
  entry->generation = generation;
  entry->state_epoch = state_epoch;
  entry->subject_native_object_id = subject_native_object_id;
  entry->source_native_object_id = source_native_object_id;
  entry->option = option;
  entry->result = result;
  entry->subject_pointer = subject;
  entry->source_pointer = source_or_area;
  remaining_unlock(g_remaining_area_eligibility_cache_lock);
  return result;
}

// ===========================================================================
// B05 (K14/E16): the remaining native provider lane.
//
// Android reaches these bodies through the shared observer slots
// (combat_event_telemetry.inc:250-253) that
// install_remaining_runtime_hooks binds at remaining_runtime_telemetry.inc:
// 2316-2321. On iOS the accepted build-time carriers at kCombatSpawn /
// kCombatRemove (probe_combat_eta.cpp extra[2]/extra[3]) and the
// ActionSpawnToLocation / AEO-tick / pending-object-add entries (extra[9..11]
// / extra[8]) call them at the same native positions. The observation-diff
// producers above stay only as the fallback for an image without those
// carriers; while these observers are bound they are the single owner of
// every lifetime/spawn-provenance record.
// ===========================================================================

// Android current_combat_capture_context() projected for this TU. The
// B04 accessor exposes the same proven context (enabled hooks, active epoch,
// two-attempt epoch read, generation/epoch, manager tick and both managers).
struct RemainingNativeFrame {
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int32_t tick = -1;
  void *object_manager = nullptr;
  void *game_manager = nullptr;
};

bool remaining_native_frame(RemainingNativeFrame *out) {
  if (out == nullptr) return false;
  CombatTelemetryEpoch epoch{};
  if (!telemetry_combat_epoch_snapshot(&epoch) || epoch.generation == 0 || epoch.state_epoch == 0) {
    return false;
  }
  out->generation = epoch.generation;
  out->state_epoch = epoch.state_epoch;
  out->tick = epoch.tick;
  out->object_manager = epoch.object_manager;
  out->game_manager = epoch.game_manager;
  return true;
}

TelemetryRemainingEvent remaining_native_base_record(const RemainingNativeFrame &frame, RemainingRawKind kind,
                                                     std::uint64_t hook_offset,
                                                     std::uint64_t caller_offset = 0) {
  TelemetryRemainingEvent record;
  record.generation = frame.generation;
  record.state_epoch = frame.state_epoch;
  record.tick = frame.tick;
  record.kind = kind;
  record.hook_offset = hook_offset;
  record.caller_offset = caller_offset;
  return record;
}

void remaining_reject_frame(const RemainingNativeFrame &frame, std::int32_t source_line) {
  remaining_reject_impl(frame.generation, frame.state_epoch, frame.tick, source_line);
}

// Android 1817-1824: remaining_reject_current_context() re-reads the live
// context and rejects that identity; an unavailable context rejects nullptr
// (no epoch refresh, count only). The eligibility still-current failures use
// this fresh read, not the captured frame.
void remaining_reject_live_context(std::int32_t source_line) {
  RemainingNativeFrame current;
  if (remaining_native_frame(&current)) {
    remaining_reject_impl(current.generation, current.state_epoch, current.tick, source_line);
  } else {
    remaining_reject_impl(0, 0, -1, source_line);
  }
}

// Defined below; the spawn body classifies the area after it captured the
// entity with the Android identity/vtable predicate.
bool remaining_exact_area_effect(const void *object, void *object_manager, const TelemetryFact &entity,
                                 std::uint64_t *vtable_offset);

// Android 667-711 (area relations) over the exact ObjectManager. The wire
// vtable identity is the original area vtable offset (B02/D05); the measured
// iOS RVA is a behavior input only.
void remaining_publish_area_relations_native(const RemainingNativeFrame &frame, void *area,
                                             const TelemetryFact &area_fact) {
  if (area == nullptr || !remaining_range_readable(
                              area, cr_remaining_runtime::kAreaEffectObjectRelatedTargetOffset + sizeof(void *))) {
    remaining_reject_frame(frame, 668);
    return;
  }
  struct RelationInput {
    std::size_t offset;
    RemainingRawKind kind;
  };
  const RelationInput relations[] = {
      {cr_remaining_runtime::kAreaEffectObjectParentOffset, RemainingRawKind::AreaRelationParent},
      {cr_remaining_runtime::kAreaEffectObjectFollowTargetOffset, RemainingRawKind::AreaRelationFollow},
      {cr_remaining_runtime::kAreaEffectObjectRelatedTargetOffset, RemainingRawKind::AreaRelationRelated},
  };
  for (const RelationInput &relation : relations) {
    std::uint64_t pointer = 0;
    if (!read_u64(reinterpret_cast<std::uint64_t>(area) + relation.offset, &pointer) || pointer == 0) continue;
    bool object_vector_valid = false;
    const bool committed = telemetry_combat_object_is_committed_in_manager(
        reinterpret_cast<const void *>(pointer), frame.object_manager, &object_vector_valid);
    TelemetryFact target;
    const bool target_valid = remaining_native_fact(reinterpret_cast<const void *>(pointer),
                                                     frame.object_manager, &target);
    if (!target_valid || target.native_object_id == area_fact.native_object_id) {
      // Android 691-706: a pointer outside a readable vector is a
      // non-relation; a committed object that failed validation and a self
      // relation stay fail-closed.
      if (object_vector_valid && !committed) continue;
      remaining_reject_frame(frame, 705);
      continue;
    }
    TelemetryRemainingEvent record =
        remaining_native_base_record(frame, relation.kind, cr_remaining_runtime::kCombatSpawnOffset);
    record.entity = area_fact;
    record.object_kind = area_fact.object_kind;
    record.runtime_vtable_offset = static_cast<std::int64_t>(cr_remaining_runtime::kAreaEffectObjectVtableOffset);
    record.target = target;
    record.complete_context = true;
    publish_remaining_record(record);
  }
}

// Android 742-755 (track committed lifetime) over the native frame.
void remaining_track_committed_lifetime_native(const RemainingNativeFrame &frame, const void *object,
                                               const TelemetryFact &entity, std::uint64_t runtime_vtable_offset,
                                               std::int32_t data_global_id, bool exact_area_effect,
                                               std::int32_t area_remaining_life_ms) {
  RemainingRemovalCapture capture;
  capture.validated = true;
  capture.exact_area_effect = exact_area_effect;
  capture.object_pointer = reinterpret_cast<std::uintptr_t>(object);
  capture.native_object_id = static_cast<std::uint32_t>(entity.native_object_id);
  capture.generation = frame.generation;
  capture.state_epoch = frame.state_epoch;
  capture.tick = frame.tick;
  capture.entity = entity;
  capture.runtime_vtable_offset = runtime_vtable_offset;
  capture.data_global_id = data_global_id;
  capture.area_remaining_life_ms = area_remaining_life_ms;
  if (!remaining_store_lifetime(capture, g_remaining_tracked_lifetimes.get(), g_remaining_tracked_lifetime_lock)) {
    remaining_reject_frame(frame, 752);
  }
}

// FirstLight d7d7deb remaining_runtime_telemetry.inc:759-822 at the shared
// spawn observer. The combat TU owns deferred ActionSpawn identity binding
// immediately before this callback, including commit_to_live=0.
void remaining_runtime_note_committed_spawn(void *object_manager, void *object,
                                            std::int32_t commit_to_live) {
  RemainingNativeFrame frame;
  if (!remaining_native_frame(&frame)) return;
  if (frame.object_manager == nullptr) frame.object_manager = object_manager;
  if (object_manager == nullptr || frame.object_manager != object_manager) {
    if (commit_to_live != 0) remaining_reject_frame(frame, 768);
    return;
  }
  if (commit_to_live == 0) return;
  // A committed object can recycle an address with the same native ID.
  remaining_area_eligibility_cache_invalidate_pointer(reinterpret_cast<std::uintptr_t>(object));
  TelemetryFact entity;
  if (!remaining_native_fact(object, object_manager, &entity)) {
    remaining_reject_frame(frame, 772);
    return;
  }
  std::int32_t data_after_global_id = kRemainingRuntimeGlobalIdUnset;
  (void)remaining_data_global_id(remaining_object_data(reinterpret_cast<std::uint64_t>(object)),
                                 &data_after_global_id);
  TelemetryRemainingEvent lifetime = remaining_native_base_record(
      frame, RemainingRawKind::LifetimeSpawn, cr_remaining_runtime::kCombatSpawnOffset);
  lifetime.entity = entity;
  lifetime.object_kind = entity.object_kind;
  const std::uint64_t measured_vtable = remaining_vtable_offset(reinterpret_cast<std::uint64_t>(object));
  lifetime.runtime_vtable_offset = static_cast<std::int64_t>(measured_vtable);
  lifetime.data_after_global_id = data_after_global_id;
  lifetime.committed = true;
  lifetime.complete_context = true;
  publish_remaining_record(lifetime);

  std::uint64_t area_vtable_offset = 0;
  const bool exact_area_effect = remaining_exact_area_effect(
      object, object_manager, entity, &area_vtable_offset);
  std::int32_t area_remaining_life_ms = kRemainingRuntimeUnset;
  if (exact_area_effect) {
    std::uint32_t area_life = 0;
    if (read_u32(reinterpret_cast<std::uint64_t>(object) +
                     cr_remaining_runtime::kAreaEffectObjectRemainingLifeOffset,
                 &area_life)) {
      area_remaining_life_ms =
          area_life <= 0x7fffffffu ? static_cast<std::int32_t>(area_life) : 0;
    }
    TelemetryRemainingEvent area = lifetime;
    area.kind = RemainingRawKind::AreaCreate;
    // Wire identity is the original area vtable offset; the measured iOS RVA
    // classified the object and stays a behavior input (B02/D05).
    area.runtime_vtable_offset = static_cast<std::int64_t>(cr_remaining_runtime::kAreaEffectObjectVtableOffset);
    area.area_remaining_life_ms = area_remaining_life_ms;
    publish_remaining_record(area);
    remaining_publish_area_relations_native(frame, object, entity);
  }
  // Android 747: the tracked capture carries the same measured vtable the
  // lifetime record published, not the classified area vtable.
  remaining_track_committed_lifetime_native(frame, object, entity, measured_vtable, data_after_global_id,
                                            exact_area_effect, area_remaining_life_ms);

  // Android 783-822: a declared SpawnAttach source consumes the committed
  // child inside the bounded two-tick window of the same generation/epoch.
  remaining_lock(g_remaining_pending_spawn_attach_lock);
  for (RemainingPendingSpawnAttach &pending : g_remaining_pending_spawn_attaches.get()) {
    if (!pending.active || pending.child_pointer != nullptr || pending.generation != frame.generation ||
        pending.state_epoch != frame.state_epoch ||
        pending.child_data_global_id != data_after_global_id || frame.tick < pending.tick ||
        frame.tick - pending.tick > 2) {
      continue;
    }
    pending.child_pointer = object;
    pending.child_native_object_id = static_cast<std::uint32_t>(entity.native_object_id);
    break;
  }
  remaining_unlock(g_remaining_pending_spawn_attach_lock);
}

// Android 996-1034 (pre-remove capture) with the live object still present.
bool remaining_native_capture_before_remove(void *object_manager, const void *object,
                                            RemainingRemovalCapture *result) {
  if (result == nullptr) return false;
  *result = {};
  RemainingNativeFrame frame;
  if (!remaining_native_frame(&frame)) return false;
  if (frame.object_manager == nullptr) frame.object_manager = object_manager;
  if (object_manager == nullptr || frame.object_manager != object_manager) {
    remaining_reject_frame(frame, 1010);
    return false;
  }
  TelemetryFact entity;
  if (!remaining_native_fact(object, object_manager, &entity)) {
    remaining_reject_frame(frame, 1015);
    return false;
  }
  result->generation = frame.generation;
  result->state_epoch = frame.state_epoch;
  result->tick = frame.tick;
  result->entity = entity;
  result->native_object_id = static_cast<std::uint32_t>(entity.native_object_id);
  result->runtime_vtable_offset = remaining_vtable_offset(reinterpret_cast<std::uint64_t>(object));
  result->object_pointer = reinterpret_cast<std::uintptr_t>(object);
  // iOS domain: the classification uses the measured image-relative vtable,
  // never the Android absolute constant.
  result->exact_area_effect = ::crprobe::exact_area_effect_object(entity.object_kind, result->runtime_vtable_offset);
  (void)remaining_data_global_id(remaining_object_data(reinterpret_cast<std::uint64_t>(object)),
                                 &result->data_global_id);
  if (result->exact_area_effect) {
    std::uint32_t area_life = 0;
    if (read_u32(reinterpret_cast<std::uint64_t>(object) +
                     cr_remaining_runtime::kAreaEffectObjectRemainingLifeOffset,
                 &area_life)) {
      result->area_remaining_life_ms =
          area_life <= 0x7fffffffu ? static_cast<std::int32_t>(area_life) : 0;
    }
  }
  result->validated = true;
  return true;
}

// Android 1212-1230 (begin remove) at the real shared remove observer.
bool remaining_runtime_begin_remove(void *object_manager, void *object) {
  // Android 1215-1220: invalidate before the provider enters native removal.
  remaining_area_eligibility_cache_invalidate_pointer(reinterpret_cast<std::uintptr_t>(object));
  if (g_remaining_remove_depth >= kRemainingRemoveDepth) {
    RemainingNativeFrame frame;
    if (remaining_native_frame(&frame)) remaining_reject_frame(frame, 1218);
    return false;
  }
  RemainingRemovalCapture capture;
  if (!remaining_native_capture_before_remove(object_manager, object, &capture)) return false;
  g_remaining_remove_generation = capture.generation;
  g_remaining_remove_state_epoch = capture.state_epoch;
  g_remaining_remove_tick = capture.tick;
  g_remaining_remove_context_valid = true;
  g_remaining_remove_stack[g_remaining_remove_depth++] = capture;
  return true;
}

// Android 1232-1243 (end remove). A bracket underflow is a rejected capture.
void remaining_runtime_end_remove(bool absent_after) {
  if (g_remaining_remove_depth == 0) {
    RemainingNativeFrame frame;
    if (remaining_native_frame(&frame)) remaining_reject_frame(frame, 1236);
    return;
  }
  const RemainingRemovalCapture capture = g_remaining_remove_stack[--g_remaining_remove_depth];
  g_remaining_remove_stack[g_remaining_remove_depth] = {};
  remaining_runtime_note_confirmed_remove(capture, absent_after);
}

// Android 908-923 / 978-991: the remaining sibling of the combat record's
// provenance. The provider proved the exact dynamic scope, both identities and
// the data ids; this body owns the remaining ring record and publishes the
// facts the provider handed over (Android reads combat_record->target and the
// stored source fact, never a re-resolved pointer).
TelemetryFact remaining_fact_from_delivery(const CombatRemainingFact &fact) {
  TelemetryFact out;
  out.validated = fact.validated;
  out.present = fact.present;
  out.visibility_validated = fact.visibility_validated;
  out.native_object_id = fact.native_object_id;
  out.owner = fact.owner;
  out.object_index = fact.object_index;
  out.secondary_index = fact.secondary_index;
  out.card_id = fact.card_id;
  out.object_kind = fact.object_kind;
  out.x = fact.x;
  out.y = fact.y;
  out.invisible_count = fact.invisible_count;
  return out;
}

void remaining_note_combat_spawn_provenance(const CombatRemainingProvenance &delivery) {
  if (delivery.object_manager == nullptr || delivery.child_pointer == nullptr) {
    return;
  }
  RemainingNativeFrame frame;
  frame.generation = delivery.generation;
  frame.state_epoch = delivery.state_epoch;
  frame.tick = delivery.tick;
  frame.object_manager = delivery.object_manager;
  RemainingNativeFrame live;
  if (!remaining_native_frame(&live) || live.object_manager != frame.object_manager ||
      live.generation != frame.generation || live.state_epoch != frame.state_epoch ||
      live.tick != frame.tick) {
    // Android 825-826/841-857: the live context must still be the producer
    // capture (manager/generation/epoch/tick). This is an identity check,
    // not the observation-only ring gate removed from publish (B05/R1).
    remaining_reject_frame(frame, 908);
    return;
  }
  const TelemetryFact target = remaining_fact_from_delivery(delivery.target);
  const TelemetryFact source = remaining_fact_from_delivery(delivery.source);
  if (!target.validated || !target.present || !source.validated || !source.present ||
      source.native_object_id == target.native_object_id) {
    remaining_reject_frame(frame, 914);
    return;
  }
  std::int32_t child_data_global_id = kRemainingRuntimeGlobalIdUnset;
  if (!remaining_data_global_id(remaining_object_data(
                                    reinterpret_cast<std::uint64_t>(delivery.child_pointer)),
                                &child_data_global_id)) {
    remaining_reject_frame(frame, 918);
    return;
  }
  std::int64_t wire_vtable = 0;
  if (delivery.kind == CombatRemainingProvenanceKind::AreaTickNestedSpawn) {
    // The wire requires the original area vtable offset and an exact area
    // source; the measured RVA still has to classify the source as the same
    // exact area class (Android 971-976).
    if (!::crprobe::exact_area_effect_object(source.object_kind, delivery.source_vtable_offset)) {
      remaining_reject_frame(frame, 971);
      return;
    }
    wire_vtable = static_cast<std::int64_t>(cr_remaining_runtime::kAreaEffectObjectVtableOffset);
  } else {
    if (delivery.source_vtable_offset == 0) {
      remaining_reject_frame(frame, 976);
      return;
    }
    wire_vtable = static_cast<std::int64_t>(delivery.source_vtable_offset);
  }
  TelemetryRemainingEvent record =
      remaining_native_base_record(frame, RemainingRawKind::AreaActionSpawn, delivery.hook_offset);
  record.entity = target;
  record.source = source;
  record.target = target;
  record.object_kind = source.object_kind;
  record.runtime_vtable_offset = wire_vtable;
  record.data_after_global_id = child_data_global_id;
  record.configured_data_global_id = delivery.configured_data_global_id;
  record.committed = true;
  record.complete_context = true;
  publish_remaining_record(record);
}

// Physical classification of an exact area object over the native frame.
bool remaining_exact_area_effect(const void *object, void *object_manager, const TelemetryFact &entity,
                                 std::uint64_t *vtable_offset) {
  (void)object_manager;  // the entity was captured with it by the caller
  if (vtable_offset != nullptr) *vtable_offset = 0;
  const std::uint64_t measured = remaining_vtable_offset(reinterpret_cast<std::uint64_t>(object));
  if (vtable_offset != nullptr) *vtable_offset = measured;
  return entity.validated && entity.present && ::crprobe::exact_area_effect_object(entity.object_kind, measured);
}
// B05: the remaining owner of the shared observers. Bound exactly when the
// remaining install is physical (Android remaining:2316-2321).
bool g_remaining_lifecycle_bound = false;

// The provider half reports a reject identity with the Android tick width
// (CombatRemainingRejectNote uses int32); remaining_reject_impl keeps the
// original int64 tick used by its log and refresh.
void remaining_reject_note_bridge(std::uint64_t generation, std::uint64_t state_epoch, std::int32_t tick,
                                  std::int32_t source_line) {
  remaining_reject_impl(generation, state_epoch, static_cast<std::int64_t>(tick), source_line);
}

bool remaining_native_lifecycle_bound() { return g_remaining_lifecycle_bound; }

void remaining_bind_lifecycle_providers(bool installed) {
  g_remaining_lifecycle_bound = installed;
  telemetry_bind_remaining_lifecycle_observers(
      installed ? &remaining_runtime_note_committed_spawn : nullptr,
      installed ? &remaining_runtime_begin_remove : nullptr,
      installed ? &remaining_runtime_end_remove : nullptr,
      installed ? &remaining_note_combat_spawn_provenance : nullptr);
  // CU-000493/494/509/511: the provider half hands its remaining-owned
  // rejects back to this counter. Android performs remaining_reject in the
  // same body; null keeps an uninstalled remaining lane from counting.
  telemetry_bind_remaining_reject_observer(installed ? &remaining_reject_note_bridge : nullptr);
}

// ---------------------------------------------------------------------------
// B05/C01: the five real remaining entries. The Android inline hooks install
// at these native entries; on iOS each entry is a build-time branch into a
// zero __TEXT leaf owned by this probe (patch_remaining_carrier.py), and the
// leaf publishes the callback below through the granted __J_W slot. The
// bodies keep the Android order: original first/last exactly where the
// reference calls it, the same gates, the same rejection counter and the
// same wire offsets (measured iOS RVA only classifies behavior).
// ---------------------------------------------------------------------------

using RemainingResourceDeltaFn = void (*)(void *, std::int32_t, std::int32_t);
RemainingResourceDeltaFn g_original_remaining_resource_whole = nullptr;
RemainingResourceDeltaFn g_original_remaining_resource_fixed = nullptr;
using RemainingSpawnHelperFn = void (*)(void);
using RemainingTransformFn = void (*)(void *, void *, void *, void *);
RemainingTransformFn g_original_remaining_transform_execute = nullptr;
using RemainingAreaEligibleFn = bool (*)(void *, void *, std::int32_t);
RemainingAreaEligibleFn g_original_remaining_area_damage_eligible = nullptr;

// Map the measured iOS return RVA of a resource call site to the original
// Android caller offset (the wire identity). Android classifies the caller
// by its libg-relative offset; comparing the iOS RVA to the Android constant
// would always return None.
bool remaining_resource_wire_caller(std::uintptr_t ios_caller_rva, std::uintptr_t *wire_caller) {
  if (wire_caller == nullptr) return false;
  static const struct {
    const char *anchor;
    std::uintptr_t wire;
  } kCallers[] = {
      {"kPeriodicResourceReturnOffset", cr_remaining_runtime::kPeriodicResourceReturnOffset},
      {"kDeathOwnerResourceReturnOffset", cr_remaining_runtime::kDeathOwnerResourceReturnOffset},
      {"kDeathOpponentResourceReturnOffset", cr_remaining_runtime::kDeathOpponentResourceReturnOffset},
  };
  for (const auto &caller : kCallers) {
    std::uint64_t anchored = 0;
    if (remaining_anchor_offset(caller.anchor, &anchored) && anchored == ios_caller_rva) {
      *wire_caller = caller.wire;
      return true;
    }
  }
  return false;
}

// Android 1578-1612 over the exact ObjectManager.
bool remaining_validate_resource_source_native(const RemainingNativeFrame &frame, const void *source,
                                               cr_remaining_runtime::ResourceDeltaCause cause,
                                               std::int32_t amount_argument, TelemetryFact *source_fact,
                                               std::int32_t *configured_amount, std::int32_t *resource_owner) {
  if (source_fact == nullptr || configured_amount == nullptr || resource_owner == nullptr || source == nullptr ||
      !remaining_range_readable(source, cr_remaining_runtime::kObjectDataOffset + sizeof(void *))) {
    return false;
  }
  if (!remaining_native_fact(source, frame.object_manager, source_fact) ||
      (source_fact->owner != 0 && source_fact->owner != 1)) {
    return false;
  }
  const std::uint64_t data = remaining_object_data(reinterpret_cast<std::uint64_t>(source));
  if (data == 0 ||
      !remaining_range_readable(reinterpret_cast<const void *>(data),
                                cr_remaining_runtime::kManaOnDeathForOpponentOffset + sizeof(std::int32_t))) {
    return false;
  }
  std::uint8_t enabled = 0;
  std::uint32_t interval = 0, collect = 0, on_death = 0, on_death_opponent = 0;
  (void)read_u8(data + cr_remaining_runtime::kManaGenerationEnabledOffset, &enabled);
  (void)read_u32(data + cr_remaining_runtime::kManaGenerateTimeMsOffset, &interval);
  (void)read_u32(data + cr_remaining_runtime::kManaCollectAmountOffset, &collect);
  (void)read_u32(data + cr_remaining_runtime::kManaOnDeathOffset, &on_death);
  (void)read_u32(data + cr_remaining_runtime::kManaOnDeathForOpponentOffset, &on_death_opponent);
  switch (cause) {
  case cr_remaining_runtime::ResourceDeltaCause::Periodic:
    *configured_amount = static_cast<std::int32_t>(collect);
    *resource_owner = source_fact->owner;
    return enabled != 0 && static_cast<std::int32_t>(interval) > 0 && *configured_amount == amount_argument;
  case cr_remaining_runtime::ResourceDeltaCause::DeathOwner:
    *configured_amount = static_cast<std::int32_t>(on_death);
    *resource_owner = source_fact->owner;
    return *configured_amount == amount_argument;
  case cr_remaining_runtime::ResourceDeltaCause::DeathOpponent:
    *configured_amount = static_cast<std::int32_t>(on_death_opponent);
    *resource_owner = source_fact->owner ^ 1;
    return *configured_amount == amount_argument;
  case cr_remaining_runtime::ResourceDeltaCause::None:
    break;
  }
  return false;
}

// Android 1614-1668: pre-read, original, post-read, accept/reject, publish.
void remaining_resource_delta_native(RemainingResourceDeltaFn original, std::uintptr_t android_hook,
                                     std::uintptr_t ios_caller_rva, void *resource, std::int32_t amount_argument,
                                     std::int32_t accounting, const void *source) {
  std::uintptr_t wire_caller = 0;
  const bool known_caller = remaining_resource_wire_caller(ios_caller_rva, &wire_caller);
  const cr_remaining_runtime::ResourceDeltaCause cause =
      known_caller ? cr_remaining_runtime::classify_resource_delta(android_hook, wire_caller)
                   : cr_remaining_runtime::ResourceDeltaCause::None;
  RemainingNativeFrame frame;
  // Android 1620-1622: capture is the cause gate AND the live context. The
  // whole entry tails into the fixed entry (0x100628824 -> 0x10062827c), so
  // the nested fixed call has a caller LR outside the three classified
  // anchors; cause=None must return after the original without counting a
  // reject or publishing a record (Android 1639-1641).
  const bool capture = cause != cr_remaining_runtime::ResourceDeltaCause::None && remaining_native_frame(&frame);
  std::int32_t pre = kRemainingRuntimeUnset;
  bool resource_readable = false;
  TelemetryFact source_fact;
  std::int32_t configured_amount = kRemainingRuntimeGlobalIdUnset;
  std::int32_t resource_owner = kRemainingRuntimeGlobalIdUnset;
  bool source_valid = false;
  if (capture) {
    resource_readable = remaining_range_readable(
        resource, cr_remaining_runtime::kResourceFixedValueOffset + sizeof(std::int32_t));
    if (resource_readable) {
      std::uint32_t value = 0;
      if (read_u32(reinterpret_cast<std::uint64_t>(resource) +
                       cr_remaining_runtime::kResourceFixedValueOffset,
                   &value)) {
        pre = static_cast<std::int32_t>(value);
      } else {
        resource_readable = false;
      }
    }
    source_valid = remaining_validate_resource_source_native(frame, source, cause, amount_argument, &source_fact,
                                                            &configured_amount, &resource_owner);
  }
  original(resource, amount_argument, accounting);
  if (!capture) return;
  std::int32_t post = kRemainingRuntimeUnset;
  if (resource_readable) {
    std::uint32_t value = 0;
    if (read_u32(reinterpret_cast<std::uint64_t>(resource) +
                     cr_remaining_runtime::kResourceFixedValueOffset,
                 &value)) {
      post = static_cast<std::int32_t>(value);
    } else {
      resource_readable = false;
    }
  }
  const std::int64_t requested =
      cr_remaining_runtime::requested_resource_delta_fixed(cause, amount_argument);
  const std::int64_t actual = static_cast<std::int64_t>(post) - static_cast<std::int64_t>(pre);
  if (!resource_readable || !source_valid || pre < 0 || post < pre || requested <= 0 ||
      requested > 0x7fffffffLL || actual < 0 || actual > requested || actual > 0x7fffffffLL) {
    remaining_reject_frame(frame, 1649);
    return;
  }
  // A call made at the elixir cap is an attempted generation, not a delta.
  if (actual == 0) return;
  TelemetryRemainingEvent record =
      remaining_native_base_record(frame, RemainingRawKind::ResourceDelta, android_hook, wire_caller);
  record.source = source_fact;
  record.resource_pre = pre;
  record.resource_post = post;
  record.resource_delta = static_cast<std::int32_t>(actual);
  record.amount = amount_argument;
  record.configured_amount = configured_amount;
  record.resource_owner = resource_owner;
  switch (cause) {
  case cr_remaining_runtime::ResourceDeltaCause::Periodic:
    record.resource_cause = "periodic";
    break;
  case cr_remaining_runtime::ResourceDeltaCause::DeathOwner:
    record.resource_cause = "death_owner";
    break;
  case cr_remaining_runtime::ResourceDeltaCause::DeathOpponent:
    record.resource_cause = "death_opponent";
    break;
  case cr_remaining_runtime::ResourceDeltaCause::None:
    break;
  }
  record.complete_context = true;
  publish_remaining_record(record);
}

// Android 1683-1738: queue the declared SpawnAttach source from the real
// helper caller return. The original helper is tail-called by the entry
// assembly after this returns, exactly like Android's tail branch.
bool remaining_spawn_helper_begin_native(const void *source, const void *child_data, std::int32_t,
                                         const void *caller_address) {
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  std::uint64_t helper_return_anchor = 0;
  if (!remaining_anchor_offset("kSpawnAttachHelperReturnOffset", &helper_return_anchor)) return false;
  if (remaining_caller_offset(reinterpret_cast<std::uint64_t>(caller_address), image.base) !=
      helper_return_anchor) {
    return false;
  }
  RemainingNativeFrame frame;
  if (!remaining_native_frame(&frame)) return false;
  std::int32_t child_data_global_id = kRemainingRuntimeGlobalIdUnset;
  const bool source_readable = remaining_range_readable(source, cr_remaining_runtime::kObjectDataOffset + sizeof(void *));
  const std::uint64_t source_data =
      source_readable ? remaining_object_data(reinterpret_cast<std::uint64_t>(source)) : 0;
  const bool source_data_readable =
      remaining_range_readable(reinterpret_cast<const void *>(source_data),
                                cr_remaining_runtime::kSpawnAttachOffset + sizeof(std::uint8_t));
  std::uint8_t spawn_attach = 0;
  const bool exact = source != nullptr && source_readable && child_data != nullptr &&
                     remaining_data_global_id(reinterpret_cast<std::uint64_t>(child_data),
                                              &child_data_global_id) &&
                     source_data_readable &&
                     read_u8(source_data + cr_remaining_runtime::kSpawnAttachOffset, &spawn_attach) &&
                     spawn_attach != 0;
  if (!exact) return false;  // shared by ordinary character creation
  std::uint32_t source_native_object_id = 0;
  ObjectView source_view;
  if (remaining_native_object_view(source, &source_view)) {
    // Android 1713 reads the native id field directly (the source is live
    // in this call); it is not a committed-entity capture.
    (void)remaining_fast_native_object_id(telemetry_make_fact(source_view), false,
                                        &source_native_object_id);
  }
  remaining_lock(g_remaining_pending_spawn_attach_lock);
  RemainingPendingSpawnAttach *available = nullptr;
  for (RemainingPendingSpawnAttach &pending : g_remaining_pending_spawn_attaches.get()) {
    if (pending.active && pending.generation == frame.generation &&
        pending.state_epoch == frame.state_epoch && pending.source_pointer == source &&
        pending.child_pointer == nullptr && pending.child_data_global_id == child_data_global_id) {
      remaining_unlock(g_remaining_pending_spawn_attach_lock);
      return false;
    }
    if (!pending.active && available == nullptr) available = &pending;
  }
  if (available != nullptr) {
    available->active = true;
    available->generation = frame.generation;
    available->state_epoch = frame.state_epoch;
    available->tick = frame.tick;
    available->source_pointer = source;
    available->source_native_object_id = source_native_object_id;
    available->child_data_global_id = child_data_global_id;
  }
  remaining_unlock(g_remaining_pending_spawn_attach_lock);
  if (available == nullptr) remaining_reject_frame(frame, 1727);
  return false;
}

// Android 1740-1815: snapshot the pre data pointer, call the original, then
// re-read the subject. The entry assembly tail-calls the original from C, so
// this body owns the exact pre/original/post bracket.
void remaining_transform_execute_native(void *action_data, void *action_context, void *target, void *auxiliary) {
  RemainingNativeFrame frame;
  const bool capture = remaining_native_frame(&frame);
  const bool readable =
      capture && remaining_range_readable(action_data,
                                          cr_remaining_runtime::kChangeResetTargetOffset + sizeof(std::uint8_t)) &&
      remaining_range_readable(action_context, 0x08 + sizeof(void *));
  std::uint64_t transform_vtable = 0;
  const bool action_exact =
      readable && remaining_anchor_offset("kChangeGameObjectDataVtableOffset", &transform_vtable) &&
      remaining_vtable_offset(reinterpret_cast<std::uint64_t>(action_data)) == transform_vtable;
  std::uint64_t subject = 0;
  std::uint64_t expected_character = 0;
  std::uint64_t expected_projectile = 0;
  if (action_exact) {
    (void)read_u64(reinterpret_cast<std::uint64_t>(action_context) + 0x08, &subject);
    (void)read_u64(reinterpret_cast<std::uint64_t>(action_data) +
                       cr_remaining_runtime::kChangeNewCharacterDataOffset,
                   &expected_character);
    (void)read_u64(reinterpret_cast<std::uint64_t>(action_data) +
                       cr_remaining_runtime::kChangeNewProjectileDataOffset,
                   &expected_projectile);
  }
  const std::uint64_t data_before = subject != 0 ? remaining_object_data(subject) : 0;
  TelemetryFact before_fact;
  std::int32_t before_id = kRemainingRuntimeGlobalIdUnset;
  std::int32_t expected_character_id = kRemainingRuntimeGlobalIdUnset;
  std::int32_t expected_projectile_id = kRemainingRuntimeGlobalIdUnset;
  bool pre_valid = false;
  if (action_exact) {
    pre_valid = remaining_native_fact(reinterpret_cast<const void *>(subject), frame.object_manager,
                                      &before_fact) &&
                remaining_data_global_id(data_before, &before_id);
    if (expected_character != 0) {
      pre_valid = pre_valid && remaining_data_global_id(expected_character, &expected_character_id);
    }
    if (expected_projectile != 0) {
      pre_valid = pre_valid && remaining_data_global_id(expected_projectile, &expected_projectile_id);
    }
  }
  g_original_remaining_transform_execute(action_data, action_context, target, auxiliary);
  if (!capture) return;
  if (!action_exact || !pre_valid) {
    remaining_reject_frame(frame, 1777);
    return;
  }
  const std::uint64_t data_after = remaining_object_data(subject);
  if (data_after == data_before) return;
  std::int32_t after_id = kRemainingRuntimeGlobalIdUnset;
  TelemetryFact after_fact;
  const bool exact_transition =
      remaining_native_fact(reinterpret_cast<const void *>(subject), frame.object_manager, &after_fact) &&
      after_fact.native_object_id == before_fact.native_object_id &&
      remaining_data_global_id(data_after, &after_id) &&
      cr_remaining_runtime::exact_transform_transition(
          data_before, data_after, expected_character, expected_projectile);
  if (!exact_transition) {
    remaining_reject_frame(frame, 1798);
    return;
  }
  TelemetryRemainingEvent record =
      remaining_native_base_record(frame, RemainingRawKind::Transform,
                                   cr_remaining_runtime::kChangeGameObjectDataExecuteOffset);
  record.entity = after_fact;
  std::uint8_t reset_target = 0;
  (void)read_u8(reinterpret_cast<std::uint64_t>(action_data) +
                    cr_remaining_runtime::kChangeResetTargetOffset,
                &reset_target);
  record.reset_target = reset_target != 0;
  record.data_before_global_id = before_id;
  record.data_after_global_id = after_id;
  record.expected_character_data_global_id = expected_character_id;
  record.expected_projectile_data_global_id = expected_projectile_id;
  if (data_after == expected_character) {
    record.transform_kind = RemainingTransformKind::Character;
    record.configured_data_global_id = expected_character_id;
  } else {
    record.transform_kind = RemainingTransformKind::Projectile;
    record.configured_data_global_id = expected_projectile_id;
  }
  record.complete_context = true;
  publish_remaining_record(record);
}

// Android 389-394 (full five-field context), not the observation-ring
// shortcut. The original compares game_manager, object_manager, generation,
// state_epoch and tick against a freshly-read live context.
bool remaining_native_context_still_current(const RemainingNativeFrame &expected) {
  CombatTelemetryEpoch live{};
  if (!telemetry_combat_epoch_snapshot(&live)) return false;
  return live.game_manager == expected.game_manager && live.object_manager == expected.object_manager &&
         live.generation == expected.generation && live.state_epoch == expected.state_epoch &&
         live.tick == expected.tick;
}

// Android 1826-1946 over the exact native frame and ObjectManager.
bool remaining_area_damage_eligible_native(void *subject, void *source_or_area, std::int32_t option) {
  // Android's installed trampoline calls the original predicate first; the
  // hook body takes its live context afterwards (Android :1827 -> :1857).
  const bool result = g_original_remaining_area_damage_eligible(subject, source_or_area, option);
  const std::uintptr_t subject_pointer = reinterpret_cast<std::uintptr_t>(subject);
  const std::uintptr_t source_pointer = reinterpret_cast<std::uintptr_t>(source_or_area);
  std::uint64_t character_vtable = 0, area_vtable = 0;
  if (!telemetry_anchor_value("kCharacterVtableOffset", &character_vtable) ||
      !telemetry_anchor_value("kAreaEffectObjectVtableOffset", &area_vtable)) {
    return result;
  }

  // Android 1831-1855: exact hook plus both attested lifecycle providers.
  // The fast proof reads only the epoch and the raw native ids; it does not
  // materialize a context (Android reads no context before :1857).
  std::uint64_t fast_generation = 0, fast_state_epoch = 0;
  const bool fast_epoch_valid = remaining_area_eligibility_fast_epoch(&fast_generation, &fast_state_epoch);
  remaining_lock(g_remaining_area_eligibility_cache_lock);
  if (fast_epoch_valid && remaining_area_eligibility_fast_epoch_matches(fast_generation, fast_state_epoch)) {
    remaining_area_eligibility_cache_refresh_locked(fast_generation, fast_state_epoch);
    RemainingAreaEligibilityCacheEntry *const fast_entry = remaining_area_eligibility_cache_find_locked(
        fast_generation, fast_state_epoch, subject_pointer, source_pointer, option);
    if (fast_entry != nullptr && fast_entry->result == result) {
      const std::uint32_t subject_native_object_id = remaining_attested_native_object_id(subject);
      const std::uint32_t source_native_object_id = remaining_attested_native_object_id(source_or_area);
      if (subject_native_object_id != 0 && (source_or_area == nullptr || source_native_object_id != 0) &&
          fast_entry->subject_native_object_id == subject_native_object_id &&
          fast_entry->source_native_object_id == source_native_object_id &&
          remaining_area_eligibility_fast_epoch_matches(fast_generation, fast_state_epoch)) {
        remaining_unlock(g_remaining_area_eligibility_cache_lock);
        return result;
      }
    }
  }

  // Android 1857-1861: take the live context at this point, inside the
  // cache lock.  There is no earlier still-current gate in Android.
  RemainingNativeFrame frame;
  if (!remaining_native_frame(&frame)) {
    remaining_unlock(g_remaining_area_eligibility_cache_lock);
    return result;
  }
  // Android 1862-1869: refresh from the live context and require the exact
  // Character/AreaEffect pair; every other predicate returns without
  // publishing or rejecting.
  remaining_area_eligibility_cache_refresh_locked(frame.generation, frame.state_epoch);
  if (remaining_vtable_offset(subject_pointer) != character_vtable ||
      remaining_vtable_offset(source_pointer) != area_vtable) {
    remaining_unlock(g_remaining_area_eligibility_cache_lock);
    return result;
  }

  // Android 1870-1879.
  ObjectView subject_view, source_view;
  const bool subject_view_ok = remaining_native_object_view(subject, &subject_view);
  const bool source_view_ok =
      source_or_area == nullptr || remaining_native_object_view(source_or_area, &source_view);
  std::uint32_t subject_native_object_id = 0, source_native_object_id = 0;
  const bool fast_identity_valid =
      subject_view_ok && source_view_ok &&
      remaining_fast_native_object_id(telemetry_make_fact(subject_view), false, &subject_native_object_id) &&
      remaining_fast_native_object_id(telemetry_make_fact(source_view), source_or_area == nullptr,
                                     &source_native_object_id) &&
      remaining_vtable_offset(subject_pointer) == character_vtable;
  if (!fast_identity_valid) {
    remaining_unlock(g_remaining_area_eligibility_cache_lock);
    remaining_reject_frame(frame, 1877);
    return result;
  }

  // Android 1881-1893.
  if (!remaining_native_context_still_current(frame)) {
    remaining_unlock(g_remaining_area_eligibility_cache_lock);
    remaining_reject_live_context(1820);
    return result;
  }
  RemainingAreaEligibilityCacheEntry *entry = remaining_area_eligibility_cache_find_locked(
      frame.generation, frame.state_epoch, subject_pointer, source_pointer, option);
  if (entry != nullptr && entry->subject_native_object_id == subject_native_object_id &&
      entry->source_native_object_id == source_native_object_id && entry->subject_pointer == subject_pointer &&
      entry->source_pointer == source_pointer && entry->result == result) {
    remaining_unlock(g_remaining_area_eligibility_cache_lock);
    return result;
  }

  // Android 1895-1921.
  TelemetryFact subject_fact, source_fact;
  (void)remaining_native_fact(subject, frame.object_manager, &subject_fact);
  if (source_or_area != nullptr) {
    (void)remaining_native_fact(source_or_area, frame.object_manager, &source_fact);
  }
  TelemetryRemainingEvent record = remaining_native_base_record(
      frame, RemainingRawKind::AreaDamageEligibility, cr_remaining_runtime::kAreaDamageEligibleOffset);
  record.entity = subject_fact;
  record.source = source_fact;
  const bool source_valid = source_fact.validated && (source_or_area == nullptr || source_fact.present) &&
                            source_fact.native_object_id == source_native_object_id;
  if (!subject_fact.validated || !subject_fact.present ||
      subject_fact.native_object_id != subject_native_object_id ||
      remaining_vtable_offset(subject_pointer) != character_vtable || !source_valid) {
    remaining_unlock(g_remaining_area_eligibility_cache_lock);
    bool subject_vector_valid = false, source_vector_valid = false;
    const bool subject_committed = telemetry_combat_object_is_committed_in_manager(
        subject, frame.object_manager, &subject_vector_valid);
    const bool source_committed =
        source_or_area != nullptr &&
        telemetry_combat_object_is_committed_in_manager(source_or_area, frame.object_manager,
                                                        &source_vector_valid);
    // The eligibility provider can run while Drill children/areas are
    // between construction and ObjectManager commit. A readable manager
    // vector proves an out-of-stream transient; committed failures reject.
    if (subject_vector_valid && source_vector_valid && (!subject_committed || !source_committed)) {
      return result;
    }
    remaining_reject_live_context(1820);
    return result;
  }
  if (!remaining_native_context_still_current(frame)) {
    remaining_unlock(g_remaining_area_eligibility_cache_lock);
    remaining_reject_live_context(1820);
    return result;
  }
  record.option = option != 0;
  record.result = result;
  record.complete_context = true;
  publish_remaining_record(record);
  if (entry == nullptr) {
    entry = remaining_area_eligibility_cache_store_slot_locked(subject_pointer, source_pointer, option);
  }
  *entry = RemainingAreaEligibilityCacheEntry{};
  entry->valid = true;
  entry->generation = frame.generation;
  entry->state_epoch = frame.state_epoch;
  entry->subject_native_object_id = subject_native_object_id;
  entry->source_native_object_id = source_native_object_id;
  entry->option = option;
  entry->result = result;
  entry->subject_pointer = subject_pointer;
  entry->source_pointer = source_pointer;
  remaining_unlock(g_remaining_area_eligibility_cache_lock);
  return result;
}
// ---------------------------------------------------------------------------
// B05/C01 entry carriers. The five build-time leaves (patch_remaining_carrier.py)
// publish these callbacks. The two resource bridges preserve the native caller
// LR/x19 contract through their assembly shim; the transform and eligibility
// callbacks are direct native-ABI functions.
// ---------------------------------------------------------------------------
void remaining_resource_whole_native_bridge(void *resource, std::int32_t amount_argument,
                                            std::int32_t accounting, const void *caller_address,
                                            const void *source) {
  if (g_original_remaining_resource_whole == nullptr) return;
  EngineImage image{};
  engine_image(&image);
  const std::uintptr_t caller_rva = static_cast<std::uintptr_t>(
      remaining_caller_offset(reinterpret_cast<std::uint64_t>(caller_address), image.base));
  remaining_resource_delta_native(g_original_remaining_resource_whole,
                                  cr_remaining_runtime::kResourceWholeDeltaOffset, caller_rva, resource,
                                  amount_argument, accounting, source);
}

void remaining_resource_fixed_native_bridge(void *resource, std::int32_t amount_argument,
                                            std::int32_t accounting, const void *caller_address,
                                            const void *source) {
  if (g_original_remaining_resource_fixed == nullptr) return;
  EngineImage image{};
  engine_image(&image);
  const std::uintptr_t caller_rva = static_cast<std::uintptr_t>(
      remaining_caller_offset(reinterpret_cast<std::uint64_t>(caller_address), image.base));
  remaining_resource_delta_native(g_original_remaining_resource_fixed,
                                  cr_remaining_runtime::kResourceFixedDeltaOffset, caller_rva, resource,
                                  amount_argument, accounting, source);
}

void remaining_transform_execute_carrier(void *action_data, void *action_context, void *target,
                                         void *auxiliary) {
  if (g_original_remaining_transform_execute == nullptr) return;
  remaining_transform_execute_native(action_data, action_context, target, auxiliary);
}

bool remaining_area_damage_eligible_carrier(void *subject, void *source_or_area, std::int32_t option) {
  if (g_original_remaining_area_damage_eligible == nullptr) return false;
  return remaining_area_damage_eligible_native(subject, source_or_area, option);
}

// A carrier row is attested when its entry branches into the granted leaf, the
// leaf replays the exact displaced stock word and continues at entry+4 (the
// existing T3 recorder).  This is the installed-form equivalent of Android's
// 16-byte prologue compare for the six CarrierSpan original items, so the raw
// attested bit covers them.
bool remaining_carrier_row_attested(std::uint32_t index) {
  if (index >= sizeof(remaining_carrier::kRows) / sizeof(remaining_carrier::kRows[0])) return false;
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  const remaining_carrier::Row &row = remaining_carrier::kRows[index];
  std::uint32_t entry_word = 0, cave0 = 0, cave1 = 0, cave2 = 0, cave3 = 0, cave4 = 0, replay = 0, cont = 0;
  if (!read_u32(image.base + row.entry, &entry_word)) return false;
  const auto delta = static_cast<std::int64_t>(row.cave) - static_cast<std::int64_t>(row.entry);
  const std::uint32_t expected_entry = 0x14000000u | (static_cast<std::uint32_t>(delta >> 2) & 0x3ffffffu);
  if (entry_word != expected_entry) return false;
  const std::int64_t page_delta =
      (static_cast<std::int64_t>(row.slot & ~0xfffull) - static_cast<std::int64_t>(row.cave & ~0xfffull)) >> 12;
  const std::uint32_t expected_cave0 =
      0x90000010u | (static_cast<std::uint32_t>(page_delta & 3) << 29) |
      ((static_cast<std::uint32_t>((page_delta >> 2) & 0x7ffff)) << 5);
  const std::uint32_t expected_cave1 = 0x91000210u | ((row.slot & 0xfffull) << 10);
  if (!read_u32(image.base + row.cave, &cave0) || cave0 != expected_cave0) return false;
  if (!read_u32(image.base + row.cave + 4, &cave1) || cave1 != expected_cave1) return false;
  if (!read_u32(image.base + row.cave + 8, &cave2) || cave2 != 0xc8dffe10u) return false;
  if (!read_u32(image.base + row.cave + 12, &cave3) || cave3 != 0xb40000b0u) return false;
  if (!read_u32(image.base + row.cave + 16, &cave4) || cave4 != 0xd61f0200u) return false;
  if (!read_u32(image.base + row.cave + 32, &replay) || replay != row.original) return false;
  if (!read_u32(image.base + row.cave + 36, &cont)) return false;
  const auto cont_delta = static_cast<std::int64_t>(row.entry + 4) -
                          static_cast<std::int64_t>(row.cave + 36);
  const std::uint32_t expected_cont = 0x14000000u | (static_cast<std::uint32_t>(cont_delta >> 2) & 0x3ffffffu);
  return cont == expected_cont;
}

// A carrier row is installed when it is attested and its granted slot is a
// writable data word.  Slot writability is an install prerequisite, not part
// of the original prologue attestation, so it stays out of the attested bit.
bool remaining_carrier_row_installed(std::uint32_t index) {
  if (!remaining_carrier_row_attested(index)) return false;
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  const remaining_carrier::Row &row = remaining_carrier::kRows[index];
  bool mapped = false, readable = false, writable = false, executable = false;
  if (!address_region_facts(image.base + row.slot, &mapped, &readable, &writable, &executable)) return false;
  return mapped && readable && writable && !executable;
}

// The four remaining bodies that share combat-owned carriers (AEO tick,
// action spawn execute, pending add, mode-1 child create). Verified exactly
// like the shared combat provider: branch + replayed stock word.
bool remaining_combat_carrier_row_installed(std::uint32_t index) {
  if (index >= sizeof(combat_carrier::kRows) / sizeof(combat_carrier::kRows[0])) return false;
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  const combat_carrier::Row &row = combat_carrier::kRows[index];
  std::uint32_t entry_word = 0, replay = 0;
  if (!read_u32(image.base + row.entry, &entry_word)) return false;
  const auto delta = static_cast<std::int64_t>(row.cave) - static_cast<std::int64_t>(row.entry);
  const std::uint32_t expected = 0x14000000u | (static_cast<std::uint32_t>(delta >> 2) & 0x3ffffffu);
  if (entry_word != expected) return false;
  if (!read_u32(image.base + row.cave + 32, &replay)) return false;
  const std::uint32_t expected_replay = row.entry == 0x616e4c ? 0xb5000041u : row.original;
  return replay == expected_replay;
}

// Publish one callback into its granted writable slot; a re-read proves it.
bool remaining_arm_callback_slot(std::uint32_t index, std::uint64_t callback) {
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0 || callback == 0) return false;
  const remaining_carrier::Row &row = remaining_carrier::kRows[index];
  std::memcpy(reinterpret_cast<void *>(image.base + row.slot), &callback, sizeof(callback));
  std::uint64_t read_back = 0;
  return read_u64(image.base + row.slot, &read_back) && read_back == callback;
}

// Android 2267-2338: the independent remaining hook set. On iOS the nine
// Android inline hooks are the five B05 full-entry carriers plus four
// combat-owned carriers; the ActionWait body is B04-owned and its readiness
// is the phase provider (the tower-activation dependency), recorded in the
// ledger rather than double-owned here.
bool install_remaining_entry_carriers() {
  for (std::uint32_t index = 0; index < 4; ++index) {
    if (!remaining_carrier_row_installed(index)) return false;
  }
  for (std::uint32_t index = 9; index <= 12; ++index) {
    if (!remaining_combat_carrier_row_installed(index)) return false;
  }
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  // Exact originals are the leaf replay words (cave+32), never fabricated.
  g_original_remaining_resource_fixed =
      reinterpret_cast<RemainingResourceDeltaFn>(image.base + remaining_carrier::kRows[0].cave + 32);
  g_original_remaining_resource_whole =
      reinterpret_cast<RemainingResourceDeltaFn>(image.base + remaining_carrier::kRows[1].cave + 32);
  g_remaining_spawn_helper_original = image.base + remaining_carrier::kRows[2].cave + 32;
  g_original_remaining_transform_execute =
      reinterpret_cast<RemainingTransformFn>(image.base + remaining_carrier::kRows[3].cave + 32);
  g_remaining_resource_fixed_bridge =
      reinterpret_cast<std::uint64_t>(&remaining_resource_fixed_native_bridge);
  g_remaining_resource_whole_bridge =
      reinterpret_cast<std::uint64_t>(&remaining_resource_whole_native_bridge);
  g_remaining_spawn_helper_bridge =
      reinterpret_cast<std::uint64_t>(&remaining_spawn_helper_begin_native);
  return remaining_arm_callback_slot(0, reinterpret_cast<std::uint64_t>(&remaining_resource_fixed_carrier)) &&
         remaining_arm_callback_slot(1, reinterpret_cast<std::uint64_t>(&remaining_resource_whole_carrier)) &&
         remaining_arm_callback_slot(2, reinterpret_cast<std::uint64_t>(&remaining_spawn_helper_carrier)) &&
         remaining_arm_callback_slot(3, reinterpret_cast<std::uint64_t>(&remaining_transform_execute_carrier));
}

// Android 2205-2247: the eligibility body is installed, not a recorder stamp.
bool remaining_install_eligibility_carrier() {
  if (!remaining_carrier_row_installed(4)) return false;
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  g_original_remaining_area_damage_eligible =
      reinterpret_cast<RemainingAreaEligibleFn>(image.base + remaining_carrier::kRows[4].cave + 32);
  return remaining_arm_callback_slot(4, reinterpret_cast<std::uint64_t>(&remaining_area_damage_eligible_carrier));
}

// Android 2108-2135 (shared dependency gate). Android evaluates it inside the
// fingerprint verifier at startup; iOS evaluates the same three rows at the
// same install stage over the *installed* provider contract
// (eta_carrier_provider_state: physical carriers, not this generation's
// owned-load commit; phase_provider_state is the startup install).
bool verify_remaining_runtime_shared_hook_dependencies() {
  EtaProviderState combat{};
  bool phase_attested = false;
  bool phase_installed = false;
  const bool combat_read = eta_carrier_provider_state(&combat);
  const bool phase_read = phase_provider_state(&phase_attested, &phase_installed);
  struct SharedDependency {
    const char *label;
    const char *provider;
    bool attested;
    bool installed;
  };
  const SharedDependency values[] = {
      {"shared committed spawn", "combat-event", combat.attested, combat.installed},
      {"shared confirmed remove", "combat-event", combat.attested, combat.installed},
      {"shared action dispatch", "phase-runtime", phase_attested, phase_installed},
  };
  bool verified = combat_read && phase_read;
  for (const SharedDependency &value : values) {
    if (value.attested && value.installed) continue;
    CRPROBE_LOGE("remaining-runtime shared hook prerequisite failed "
                 "label=%s provider=%s attested=%d installed=%d",
                 value.label, value.provider, value.attested ? 1 : 0, value.installed ? 1 : 0);
    verified = false;
  }
  return verified;
}
