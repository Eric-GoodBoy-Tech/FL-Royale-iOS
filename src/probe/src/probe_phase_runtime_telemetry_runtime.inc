// Includes code adapted from FL Royale and FirstLight CR (Apache-2.0).
// Modified for the FL Royale iOS port.

// iOS port of Android native_runner/probe/phase_runtime_telemetry.inc (192-1100).
//
// Platform contract: the pinned iOS image exposes no callback-slot ABI at
// these code points (the entries are split prologues, and the porting rules
// forbid runtime __TEXT patching / RWX / JIT). The identical phase semantics
// are produced at the observation boundary: every edge below is decided from
// two consecutive measurements of the SAME native object identity, and the
// Android hook offsets are the attested anchors named on the wire.
//
// Included inside probe_observe_telemetry.inc's anonymous namespace after the
// TelemetryRing/TelemetryFact helpers and before telemetry_observe_capture().
// Units: phase_caller_offset, reset_phase_runtime_cache_payload,
// commit_phase_runtime_epoch_locked, begin_phase_runtime_epoch,
// phase_base_record, publish_phase_record, phase_cache_hash,
// update_phase_cache, reserve_phase_cache, copy_phase_cache,
// phase_component_at, read_native_phase_snapshot, the per-edge hook units,
// append_native_phase_snapshot_json, append_phase_record,
// verify_phase_runtime_hook_fingerprints, install_phase_action_dispatch_hook.

constexpr std::uint32_t kPhaseRuntimeCacheCapacity = 512;
constexpr std::int32_t kPhaseRuntimeUnset = (-2147483647 - 1);

// Android 22-33. PhaseRawKind is the wire-visible event identity.
enum class PhaseRawKind : std::uint8_t {
  AttackStart = 0,
  AttackRelease = 1,
  EffectApply = 2,
  AttackScale = 3,
  MovementScale = 4,
  EffectiveMovementSpeed = 5,
  MovementDelta = 6,
  TargetReset = 7,
  ClassicChargeReady = 8,
  DeployScale = 9,
};

const char *phase_raw_kind_label(PhaseRawKind kind) {
  switch (kind) {
    case PhaseRawKind::AttackStart: return "attack_start";
    case PhaseRawKind::AttackRelease: return "attack_release";
    case PhaseRawKind::EffectApply: return "effect_apply";
    case PhaseRawKind::AttackScale: return "attack_scale";
    case PhaseRawKind::MovementScale: return "movement_scale";
    case PhaseRawKind::EffectiveMovementSpeed: return "effective_movement_speed";
    case PhaseRawKind::MovementDelta: return "movement_delta";
    case PhaseRawKind::TargetReset: return "target_reset";
    case PhaseRawKind::ClassicChargeReady: return "classic_charge_ready";
    case PhaseRawKind::DeployScale: return "deploy_scale";
  }
  return "unknown";
}

// Android 192-195. On iOS the caller identity is the annotated caller anchor
// (a libg-relative address), never a live return address, but the arithmetic
// guard is identical: a null/outside-image value maps to 0.
std::uintptr_t phase_caller_offset(const void *address, std::uintptr_t image_base) {
  const std::uintptr_t raw = reinterpret_cast<std::uintptr_t>(address);
  return address == nullptr || image_base == 0 || raw < image_base ? 0 : raw - image_base;
}

// Resolve an annotated caller anchor and reduce it to its libg-relative offset.
[[maybe_unused]] bool phase_caller_offset_for_anchor(const char *anchor, std::uint64_t *out) {
  if (anchor == nullptr || out == nullptr) return false;
  std::uint64_t offset = 0;
  if (!telemetry_anchor_value(anchor, &offset) || offset == 0) return false;
  EngineImage image;
  std::memset(&image, 0, sizeof(image));
  engine_image(&image);
  if (!image.located) return false;
  *out = phase_caller_offset(reinterpret_cast<const void *>(image.base + offset), image.base);
  return *out == offset;
}

// Android 64-83 (PhaseRuntimeCachePayload). The cache holds only measured
// step values: no pointer is serialized.
struct PhaseRuntimeCachePayload {
  bool used = false;
  std::uintptr_t object = 0;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int32_t last_attack_scale_input = kPhaseRuntimeUnset;
  std::int32_t last_attack_scale_output = kPhaseRuntimeUnset;
  std::int32_t last_attack_scale_tick = -1;
  std::int32_t last_movement_scale_input = kPhaseRuntimeUnset;
  std::int32_t last_movement_scale_output = kPhaseRuntimeUnset;
  std::int32_t last_movement_scale_tick = -1;
  std::int32_t last_deploy_scale_input = kPhaseRuntimeUnset;
  std::int32_t last_deploy_scale_output = kPhaseRuntimeUnset;
  std::int32_t last_deploy_scale_tick = -1;
  std::int32_t last_effective_speed = kPhaseRuntimeUnset;
  std::int32_t last_effective_speed_tick = -1;
  std::int32_t last_movement_delta = kPhaseRuntimeUnset;
  std::int32_t last_movement_tick = -1;
  std::int32_t last_moving_state = -1;
};

// Android 64-83 makes the cache a payload base plus a lock. The payload is
// reset without touching the lock, exactly like Android's static_cast of the
// base subobject in reset_phase_runtime_cache_payload().
struct PhaseRuntimeCache : PhaseRuntimeCachePayload {
  std::atomic_flag lock = ATOMIC_FLAG_INIT;
};

::crprobe::replay::WorldLocal<PhaseRuntimeCache[kPhaseRuntimeCacheCapacity]> g_phase_runtime_cache;
std::atomic_flag g_phase_runtime_epoch_lock = ATOMIC_FLAG_INIT;
std::atomic<bool> g_phase_runtime_resetting{false};
std::atomic<std::uint32_t> g_phase_runtime_publishers{0};

// Android 89-125 (NativePhaseSnapshot).
struct NativePhaseSnapshot {
  bool attack_validated = false;
  bool movement_validated = false;
  bool buffs_validated = false;
  std::int32_t attack_sequence_stage = kPhaseRuntimeUnset;
  std::int32_t attack_timeline_ms = kPhaseRuntimeUnset;
  std::int32_t load_remaining_ms = kPhaseRuntimeUnset;
  std::int32_t deploy_remaining_ms = kPhaseRuntimeUnset;
  std::int32_t deploy_previous_ms = kPhaseRuntimeUnset;
  std::int32_t configured_deploy_time_ms = kPhaseRuntimeUnset;
  std::int32_t hit_speed_ms = kPhaseRuntimeUnset;
  std::int32_t attack_dash_time_ms = kPhaseRuntimeUnset;
  std::int32_t base_movement_speed = kPhaseRuntimeUnset;
  std::int32_t charge_speed_multiplier = kPhaseRuntimeUnset;
  std::int32_t classic_charge_progress = kPhaseRuntimeUnset;
  std::int32_t speed_positive_percent = kPhaseRuntimeUnset;
  std::int32_t speed_negative_magnitude = kPhaseRuntimeUnset;
  std::int32_t hit_speed_positive_percent = kPhaseRuntimeUnset;
  std::int32_t hit_speed_negative_magnitude = kPhaseRuntimeUnset;
  std::int32_t attack_step_input = kPhaseRuntimeUnset;
  std::int32_t attack_step_output = kPhaseRuntimeUnset;
  std::int32_t attack_step_tick = -1;
  std::int32_t movement_step_input = kPhaseRuntimeUnset;
  std::int32_t movement_step_output = kPhaseRuntimeUnset;
  std::int32_t movement_step_tick = -1;
  std::int32_t deploy_step_input = kPhaseRuntimeUnset;
  std::int32_t deploy_step_output = kPhaseRuntimeUnset;
  std::int32_t deploy_step_tick = -1;
  std::int32_t effective_movement_speed = kPhaseRuntimeUnset;
  std::int32_t effective_movement_speed_tick = -1;
  std::int32_t movement_delta = kPhaseRuntimeUnset;
  std::int32_t movement_delta_tick = -1;
  std::int32_t attack_sequence_progress_raw = kPhaseRuntimeUnset;
  std::int32_t attack_sequence_progress_limit = kPhaseRuntimeUnset;
  std::int32_t attack_sequence_decay_remaining_ms = kPhaseRuntimeUnset;
  std::int32_t attack_sequence_decay_duration_ms = kPhaseRuntimeUnset;
};

// Forward declaration: the effective-speed predicate is defined below and is
// read by the snapshot builder.
bool phase_effective_speed_hook(const ObjectView &object);

// Android 197-202.
void reset_phase_runtime_cache_payload(PhaseRuntimeCache *slot) {
  if (slot == nullptr) return;
  // Android 197-202: reset only the payload base, never the lock.
  static_cast<PhaseRuntimeCachePayload &>(*slot) = PhaseRuntimeCachePayload{};
}

// Android 204-228. The ring identity is invalidated while the retained
// boundary/counters change, so no observation can see a partial epoch.
// The canonical iOS epoch begin (TelemetryRing::begin, aggregator :156-165)
// rewrites BOTH epoch_first and oldest_retained; the phase envelope iterates
// oldest_retained (aggregator :1317), so commit must move it to the same
// first-sequence value or a second epoch re-emits the prior epoch's slots.
void commit_phase_runtime_epoch_locked(std::uint64_t generation, std::uint64_t state_epoch, bool clear_cache) {
  observationEvents().phase_ring.generation.store(0, std::memory_order_release);
  observationEvents().phase_ring.state_epoch.store(0, std::memory_order_release);
  const std::uint64_t first = observationEvents().phase_ring.next_sequence.load(std::memory_order_acquire);
  observationEvents().phase_ring.epoch_first.store(first, std::memory_order_release);
  observationEvents().phase_ring.oldest_retained.store(first, std::memory_order_release);
  observationEvents().phase_ring.overflow.store(0, std::memory_order_release);
  observationEvents().phase_ring.rejected.store(0, std::memory_order_release);
  if (clear_cache) {
    for (PhaseRuntimeCache &cache : g_phase_runtime_cache.get()) {
      while (cache.lock.test_and_set(std::memory_order_acquire)) {
        // Cold lifecycle boundary: a pre-existing producer may finish.
      }
      reset_phase_runtime_cache_payload(&cache);
      cache.lock.clear(std::memory_order_release);
    }
  }
  observationEvents().phase_ring.state_epoch.store(state_epoch, std::memory_order_release);
  observationEvents().phase_ring.generation.store(generation, std::memory_order_release);
}

// Android 230-243. The explicit begin boundary (drain -> lock -> commit).
// iOS adaptations (not present in Android 230-243): the identity guard below
// avoids re-clearing the cache on every collect, and `active` is the iOS
// identity gate used by TelemetryRing::identity(); neither changes the
// drain/lock/commit/reset ordering.
void begin_phase_runtime_epoch(std::uint64_t generation, std::uint64_t state_epoch) {
  if (observationEvents().phase_ring.identity(generation, state_epoch)) return;
  g_phase_runtime_resetting.store(true, std::memory_order_release);
  while (g_phase_runtime_publishers.load(std::memory_order_acquire) != 0) {
    // Drain records that passed the reset gate before capture was inactive.
  }
  while (g_phase_runtime_epoch_lock.test_and_set(std::memory_order_acquire)) {
    // Cold lifecycle boundary, not a hot callback.
  }
  commit_phase_runtime_epoch_locked(generation, state_epoch, true);
  g_phase_runtime_epoch_lock.clear(std::memory_order_release);
  g_phase_runtime_resetting.store(false, std::memory_order_release);
  observationEvents().phase_ring.active.store(true, std::memory_order_release);
}

// Android 246-255.
TelemetryPhaseEvent phase_base_record(const Capture &capture, PhaseRawKind kind, std::uint64_t hook_offset,
                                      std::uint64_t caller_offset) {
  TelemetryPhaseEvent record;
  record.generation = static_cast<std::uint64_t>(capture.generation);
  record.state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  record.tick = capture.tick;
  record.kind = static_cast<std::int32_t>(kind);
  record.hook_offset = hook_offset;
  record.caller_offset = caller_offset;
  return record;
}

// Android 257-281. Identity is re-checked at the publish gate.
std::uint64_t publish_phase_record(std::uint64_t generation, std::uint64_t state_epoch,
                                   TelemetryPhaseEvent record) {
  if (g_phase_runtime_resetting.load(std::memory_order_acquire)) return 0;
  g_phase_runtime_publishers.fetch_add(1, std::memory_order_acq_rel);
  if (g_phase_runtime_resetting.load(std::memory_order_acquire) ||
      !observationEvents().phase_ring.identity(generation, state_epoch)) {
    g_phase_runtime_publishers.fetch_sub(1, std::memory_order_acq_rel);
    return 0;
  }
  record.generation = generation;
  record.state_epoch = state_epoch;
  const std::uint64_t sequence = observationEvents().phase_ring.next_sequence.fetch_add(1, std::memory_order_acq_rel);
  record.sequence = sequence;
  const std::uint64_t first = observationEvents().phase_ring.epoch_first.load(std::memory_order_acquire);
  if (sequence >= first + kPhaseRingCapacity) observationEvents().phase_ring.overflow.fetch_add(1, std::memory_order_relaxed);
  const std::uint32_t index = static_cast<std::uint32_t>((sequence - 1) % kPhaseRingCapacity);
  observationEvents().phase_ring.published_sequence[index].store(0, std::memory_order_relaxed);
  observationEvents().phase_ring.records[index] = record;
  observationEvents().phase_ring.published_sequence[index].store(sequence, std::memory_order_release);
  g_phase_runtime_publishers.fetch_sub(1, std::memory_order_acq_rel);
  return sequence;
}

// Android 283-288.
std::size_t phase_cache_hash(const void *object) {
  std::uintptr_t value = reinterpret_cast<std::uintptr_t>(object);
  value ^= value >> 17;
  value ^= value >> 31;
  return static_cast<std::size_t>(value) % kPhaseRuntimeCacheCapacity;
}

// Android 291-322. Canonical open-addressed cache update. A slot belonging
// to another epoch is reusable, a live slot for another object is skipped.
// The identity overload exists because the observation-time effective-speed
// update (Android 779-783) has a generation/state_epoch pair but no Capture;
// it is the same body, reached from a live snapshot, never a callerless
// generic stand-in for the unit.
template <typename Callback>
bool update_phase_cache(std::uint64_t generation, std::uint64_t state_epoch, const void *object,
                        Callback callback) {
  if (object == nullptr) return false;
  const std::size_t start = phase_cache_hash(object);
  for (std::size_t probe = 0; probe < kPhaseRuntimeCacheCapacity; ++probe) {
    PhaseRuntimeCache &slot = g_phase_runtime_cache.get()[(start + probe) % kPhaseRuntimeCacheCapacity];
    if (slot.lock.test_and_set(std::memory_order_acquire)) continue;
    const bool match = slot.used && slot.object == reinterpret_cast<std::uintptr_t>(object) &&
                       slot.generation == generation && slot.state_epoch == state_epoch;
    const bool reusable = !slot.used || slot.generation != generation || slot.state_epoch != state_epoch;
    if (!match && !reusable) {
      slot.lock.clear(std::memory_order_release);
      continue;
    }
    if (!match) {
      reset_phase_runtime_cache_payload(&slot);
      slot.used = true;
      slot.object = reinterpret_cast<std::uintptr_t>(object);
      slot.generation = generation;
      slot.state_epoch = state_epoch;
    }
    callback(slot);
    slot.lock.clear(std::memory_order_release);
    return true;
  }
  observationEvents().phase_ring.rejected.fetch_add(1, std::memory_order_relaxed);
  return false;
}

// Android 291-322, Capture-typed entry used by the phase producers.
template <typename Callback>
bool update_phase_cache(const Capture &capture, const void *object, Callback callback) {
  return update_phase_cache(static_cast<std::uint64_t>(capture.generation),
                            static_cast<std::uint64_t>(capture.state_epoch), object, callback);
}

// Android 326-328.
void reserve_phase_cache(const Capture &capture, const void *object) {
  (void)update_phase_cache(capture, object, [](PhaseRuntimeCache &) {});
}

// Android 326-328 from the native pre/post carrier: the caller already has
// the exact combat identity pair, not a Capture.  Same body, same slot key.
void reserve_phase_cache(std::uint64_t generation, std::uint64_t state_epoch, const void *object) {
  (void)update_phase_cache(generation, state_epoch, object, [](PhaseRuntimeCache &) {});
}

// Android 330-352. Copy the payload base under the slot lock; the lock itself
// is never copied or exposed.
bool copy_phase_cache(std::uint64_t generation, std::uint64_t state_epoch, const void *object,
                      PhaseRuntimeCache *result) {
  if (object == nullptr || result == nullptr) return false;
  const std::size_t start = phase_cache_hash(object);
  for (std::size_t probe = 0; probe < kPhaseRuntimeCacheCapacity; ++probe) {
    PhaseRuntimeCache &slot = g_phase_runtime_cache.get()[(start + probe) % kPhaseRuntimeCacheCapacity];
    if (slot.lock.test_and_set(std::memory_order_acquire)) continue;
    const bool match = slot.used && slot.object == reinterpret_cast<std::uintptr_t>(object) &&
                       slot.generation == generation && slot.state_epoch == state_epoch;
    if (!match) {
      slot.lock.clear(std::memory_order_release);
      continue;
    }
    static_cast<PhaseRuntimeCachePayload &>(*result) = slot;
    slot.lock.clear(std::memory_order_release);
    return true;
  }
  return false;
}

// Android 708-713 (attack-scale cache lambda). This is the ledger-named
// update_phase_cache unit, not the generic open-addressed cache: compare the
// last input/output pair, then store both plus the capture tick.
bool phase_attack_scale_cache_update(std::uint64_t generation, std::uint64_t state_epoch,
                                     const void *object, std::int32_t input, std::int32_t result,
                                     std::int32_t tick, bool *updated = nullptr) {
  bool changed = false;
  const bool wrote = update_phase_cache(generation, state_epoch, object, [&](PhaseRuntimeCache &cache) {
    changed = cache.last_attack_scale_input != input || cache.last_attack_scale_output != result;
    cache.last_attack_scale_input = input;
    cache.last_attack_scale_output = result;
    cache.last_attack_scale_tick = tick;
  });
  if (updated != nullptr) *updated = wrote;
  return changed;
}

// Android 747-759 (movement/deploy scale cache lambda). The Android hook
// selects the kind from the caller-return pair before entering the lambda;
// the selection is passed in because the iOS caller anchor is an input.
[[maybe_unused]] bool phase_movement_scale_cache_update(std::uint64_t generation, std::uint64_t state_epoch,
                                       const void *object, PhaseRawKind kind, std::int32_t input,
                                       std::int32_t result, std::int32_t tick) {
  bool changed = false;
  (void)update_phase_cache(generation, state_epoch, object, [&](PhaseRuntimeCache &cache) {
    if (kind == PhaseRawKind::DeployScale) {
      changed = cache.last_deploy_scale_input != input || cache.last_deploy_scale_output != result;
      cache.last_deploy_scale_input = input;
      cache.last_deploy_scale_output = result;
      cache.last_deploy_scale_tick = tick;
    } else {
      changed = cache.last_movement_scale_input != input || cache.last_movement_scale_output != result;
      cache.last_movement_scale_input = input;
      cache.last_movement_scale_output = result;
      cache.last_movement_scale_tick = tick;
    }
  });
  return changed;
}

// Android 779-783 (effective-speed cache lambda). Live: read_native_phase_snapshot()
// calls this at the same observation boundary that measures the getter.
bool phase_effective_speed_cache_update(std::uint64_t generation, std::uint64_t state_epoch,
                                        const void *object, std::int32_t result, std::int32_t tick) {
  bool changed = false;
  (void)update_phase_cache(generation, state_epoch, object, [&](PhaseRuntimeCache &cache) {
    changed = cache.last_effective_speed != result;
    cache.last_effective_speed = result;
    cache.last_effective_speed_tick = tick;
  });
  return changed;
}

// Android 813-819 (movement-delta cache lambda). accepted_delta is the
// native call argument; the observation lane cannot derive it from x/y
// (a different quantity), so this body is exercised only by the future
// native install.
[[maybe_unused]] bool phase_movement_delta_cache_update(std::uint64_t generation, std::uint64_t state_epoch,
                                       const void *object, std::int32_t accepted_delta, std::int32_t tick) {
  bool changed = false;
  (void)update_phase_cache(generation, state_epoch, object, [&](PhaseRuntimeCache &cache) {
    const std::int32_t moving = accepted_delta > 0 ? 1 : 0;
    changed = cache.last_moving_state != moving;
    cache.last_moving_state = moving;
    cache.last_movement_delta = accepted_delta;
    cache.last_movement_tick = tick;
  });
  return changed;
}

// Android 354-372 (also remaining_runtime_layout.h:124-126 for the identity
// predicate). The Android reader accepts any engine slot: it indexes the
// component vector by engine_type and then re-checks the component's own
// engine type. The iOS projection keeps that general contract; slot identity
// is enforced by `component.engine_type == engine_type`.
bool exact_area_effect_object(std::int32_t object_kind, std::uint64_t vtable_offset) {
  std::uint64_t area_vtable = 0;
  return object_kind == 3 && telemetry_anchor_value("kAreaEffectObjectVtableOffset", &area_vtable) &&
         area_vtable != 0 && vtable_offset == area_vtable;
}

bool phase_component_at(const ObjectView &object, std::int32_t engine_type, const ComponentView **result) {
  if (result == nullptr || engine_type < 0) return false;
  if (!object.components_valid || object.component_count <= static_cast<std::uint32_t>(engine_type) ||
      object.component_capacity < object.component_count || object.component_capacity > 64) {
    return false;
  }
  const ComponentView &component = object.components[engine_type];
  if (!component.present || !component.backlink_ok || !component.type_valid ||
      component.engine_type != engine_type) {
    return false;
  }
  *result = &component;
  return true;
}

// Android 504-548 (buff component scan inside read_native_phase_snapshot).
// The component/entry/asset offsets are the exact-build layout constants.
// Every read is bounded; a failed read leaves buffs_validated=false, matching
// the Android `valid=false` branch instead of publishing partial scales.
bool phase_buff_scale_scan(const ObjectView &object, NativePhaseSnapshot *result) {
  if (result == nullptr || object.address == 0) return false;
  const ComponentView *buff_component_view = nullptr;
  if (!phase_component_at(object, 3, &buff_component_view)) return false;
  std::uint64_t components = 0;
  if (!read_u64(object.address + cr_phase_runtime::kObjectComponentsOffset, &components) || components == 0) {
    return false;
  }
  std::uint64_t buff_component = 0;
  if (!read_u64(components + 3 * sizeof(std::uint64_t), &buff_component) || buff_component == 0) return false;
  std::uint64_t entries = 0;
  std::int32_t capacity = 0, count = 0;
  if (!read_u64(buff_component + cr_phase_runtime::kBuffEntriesOffset, &entries) ||
      !telemetry_read_i32(buff_component + cr_phase_runtime::kBuffEntryCapacityOffset, &capacity) ||
      !telemetry_read_i32(buff_component + cr_phase_runtime::kBuffEntryCountOffset, &count)) {
    return false;
  }
  if (count < 0 || capacity < count || capacity > 64 || (count > 0 && entries == 0)) return false;
  cr_phase_runtime::EffectScale speed{};
  cr_phase_runtime::EffectScale hit_speed{};
  for (std::int32_t index = 0; index < count; ++index) {
    std::uint64_t entry = 0;
    if (!read_u64(entries + static_cast<std::uint64_t>(index) * sizeof(std::uint64_t), &entry) || entry == 0) {
      return false;
    }
    std::uint64_t asset = 0;
    if (!read_u64(entry + cr_phase_runtime::kBuffEntryAssetOffset, &asset) || asset == 0) return false;
    std::int32_t speed_value = 0, hit_value = 0;
    if (!telemetry_read_i32(asset + cr_phase_runtime::kBuffAssetSpeedMultiplierOffset, &speed_value) ||
        !telemetry_read_i32(asset + cr_phase_runtime::kBuffAssetHitSpeedMultiplierOffset, &hit_value)) {
      return false;
    }
    cr_phase_runtime::accumulate_effect_multiplier(speed, speed_value);
    cr_phase_runtime::accumulate_effect_multiplier(hit_speed, hit_value);
  }
  result->buffs_validated = true;
  result->speed_positive_percent = speed.positive_percent;
  result->speed_negative_magnitude = speed.negative_magnitude;
  result->hit_speed_positive_percent = hit_speed.positive_percent;
  result->hit_speed_negative_magnitude = hit_speed.negative_magnitude;
  return true;
}

// Android 463-581. Every field is taken from the SAME collect() measurement
// (probe_phase_base_reader.h:14-37, probe_phase_movement_reader.h:9-26,
// probe_phase_decay_reader.h and phase_effective_observe_adapter.inc:1-48).
bool read_native_phase_snapshot(const ObjectView &object, std::uint64_t generation, std::uint64_t state_epoch,
                                std::int32_t observation_tick, NativePhaseSnapshot *result,
                                bool require_phase_ring_identity = true,
                                bool update_effective_speed_cache = true) {
  if (result == nullptr) return false;
  *result = NativePhaseSnapshot{};
  const ComponentView *attack = nullptr;
  if (!phase_component_at(object, 0, &attack) || !object.phase_base.valid) return false;
  const phase_base::Snapshot &base = object.phase_base;
  if (base.stage < -1 || base.stage > 255 || base.timeline < 0 || base.timeline > 3600000 || base.load < 0 ||
      base.load > 3600000 || base.deploy < 0 || base.deploy > 3600000 || base.previous < 0 ||
      base.previous > 3600000) {
    return false;
  }
  result->attack_validated = true;
  result->attack_sequence_stage = base.stage;
  result->attack_timeline_ms = base.timeline;
  result->load_remaining_ms = base.load;
  result->deploy_remaining_ms = base.deploy;
  result->deploy_previous_ms = base.previous;
  result->configured_deploy_time_ms = base.config.values[phase_config::DeployTime].raw;
  result->hit_speed_ms = base.config.values[phase_config::HitSpeed].raw;
  result->attack_dash_time_ms = base.config.values[phase_config::DashTime].raw;
  result->base_movement_speed = base.config.values[phase_config::BaseSpeed].raw;
  result->charge_speed_multiplier = base.config.values[phase_config::ChargeMultiplier].raw;
  if (object.phase_decay.status == phase_decay::Status::Invalid) return false;
  if (object.phase_decay.status == phase_decay::Status::Valid) {
    if (object.phase_decay.progress_known) {
      result->attack_sequence_progress_raw = object.phase_decay.progress;
      result->attack_sequence_progress_limit = phase_decay::kProgressLimit;
    }
    if (object.phase_decay.decay_known) {
      result->attack_sequence_decay_remaining_ms = object.phase_decay.decay;
      result->attack_sequence_decay_duration_ms = phase_decay::kDecayDuration;
    }
  }
  const ComponentView *movement = nullptr;
  if (phase_component_at(object, 1, &movement) && object.phase_movement.valid) {
    result->movement_validated = true;
    result->classic_charge_progress = object.phase_movement.progress;
  }
  // Android 504-548: aggregate buff-component multipliers. Failure keeps the
  // flag false; the field values stay kPhaseRuntimeUnset.
  (void)phase_buff_scale_scan(object, result);
  PhaseRuntimeCache cached;
  if (copy_phase_cache(generation, state_epoch, reinterpret_cast<const void *>(object.address), &cached)) {
    result->attack_step_input = cached.last_attack_scale_input;
    result->attack_step_output = cached.last_attack_scale_output;
    result->attack_step_tick = cached.last_attack_scale_tick;
    result->movement_step_input = cached.last_movement_scale_input;
    result->movement_step_output = cached.last_movement_scale_output;
    result->movement_step_tick = cached.last_movement_scale_tick;
    result->deploy_step_input = cached.last_deploy_scale_input;
    result->deploy_step_output = cached.last_deploy_scale_output;
    result->deploy_step_tick = cached.last_deploy_scale_tick;
    result->effective_movement_speed = cached.last_effective_speed;
    result->effective_movement_speed_tick = cached.last_effective_speed_tick;
    result->movement_delta = cached.last_movement_delta;
    result->movement_delta_tick = cached.last_movement_tick;
  }
  if (result->movement_validated && phase_effective_speed_hook(object) && observation_tick >= 0 &&
      (!require_phase_ring_identity || observationEvents().phase_ring.identity(generation, state_epoch))) {
    const std::int32_t effective = object.phase_effective.value;
    if (effective >= 0 && effective <= 100000) {
      // Android 779-783: dedupe and refresh the per-object effective-speed
      // cache at the same observation boundary that measures the getter.
      // B22/C02: the CU-000620 reader passes false here; its Android body
      // (resident_multimatch.inc:1113-1151) has no telemetry-ring identity
      // precondition and never updates the phase cache.
      if (update_effective_speed_cache) {
        (void)phase_effective_speed_cache_update(
            generation, state_epoch, reinterpret_cast<const void *>(object.address), effective,
            observation_tick);
      }
      result->effective_movement_speed = effective;
      result->effective_movement_speed_tick = observation_tick;
    }
  }
  return true;
}

// ---------------------------------------------------------------------------
// Per-edge hook units. Android installs an inline trampoline; iOS has no
// callback-slot ABI, so each unit is the exact edge predicate over the two
// measured observations. The producer in telemetry_observe_capture() calls
// them in the Android order and publishes the same record.
// ---------------------------------------------------------------------------
bool phase_action_dispatch_hook(const ObjectView &object, const TelemetryPreviousObject &previous,
                                bool *classic_charge) {
  if (classic_charge != nullptr) *classic_charge = false;
  if (!object.phase_base.valid || !previous.attack_ok) return false;
  if (object.phase_base.stage > previous.attack_stage) return true;
  if (object.phase_movement.valid && previous.charge_ok && object.phase_movement.progress >= 10000 &&
      previous.classic_charge < 10000) {
    if (classic_charge != nullptr) *classic_charge = true;
    return true;
  }
  return false;
}

bool phase_attack_execute_hook(const ObjectView &object, const TelemetryPreviousObject &previous) {
  return object.phase_base.valid && previous.attack_ok && object.phase_base.stage < previous.attack_stage;
}

bool phase_buff_added_hook(const ObjectView &object, const TelemetryPreviousObject &previous, std::uint32_t *buff_gid) {
  if (buff_gid == nullptr || !object.effects_valid || !previous.effects_ok ||
      object.effects_count == previous.effect_count) {
    return false;
  }
  return telemetry_find_new_effect_gid(object, previous, buff_gid);
}

bool phase_target_set_hook(const ObjectView &object, const TelemetryPreviousObject &previous) {
  return object.target_reference_resolved &&
         (!previous.target_ok || previous.target_owner != object.target_reference_owner ||
          previous.target_native_id != object.target_reference_native_id);
}

bool phase_movement_delta_hook(const ObjectView &object, const TelemetryPreviousObject &previous) {
  return object.x != previous.x || object.y != previous.y;
}

bool phase_movement_scale_hook(const ObjectView &object, const TelemetryPreviousObject &previous, bool *deploy_scale) {
  if (deploy_scale != nullptr) *deploy_scale = false;
  if (!object.phase_base.valid || !previous.attack_ok) return false;
  if (object.phase_base.deploy != previous.deploy_remaining) {
    if (deploy_scale != nullptr) *deploy_scale = true;
    return true;
  }
  return false;
}

[[maybe_unused]] bool phase_effective_speed_hook(const ObjectView &object) { return object.phase_movement.valid && object.phase_effective.valid; }

// Android 708-713 is the attack-scale cache lambda. The narrow helper keeps
// the ledger-named unit available with the Capture-typed entry while the
// canonical lambda body lives in phase_attack_scale_cache_update().
[[maybe_unused]] bool phase_attack_scale_hook(const Capture &capture, const void *object,
                                             std::int32_t input, std::int32_t result, bool *changed) {
  if (changed == nullptr) return false;
  bool updated = false;
  *changed = phase_attack_scale_cache_update(
      static_cast<std::uint64_t>(capture.generation),
      static_cast<std::uint64_t>(capture.state_epoch), object, input, result,
      static_cast<std::int32_t>(capture.tick), &updated);
  return updated;
}

// Android 694-725 (attack-scale hook), post-original half. The native
// trampoline owns the g_original_phase_attack_scale() call, the live
// __builtin_return_address() identity and the ambient combat context; those
// three inputs are explicit here because no legal iOS install site exists.
// Everything after the caller-return filter is canonical: owner read, cache
// dedupe, AttackScale record build and the validated/present publish gate.
// The two step fields the Android record carries (input_step/output_step)
// have no member on the read-only TelemetryPhaseEvent carrier, so they are
// the row's remaining exact blocker.
[[maybe_unused]] std::int32_t phase_attack_scale_hook_body(const Capture &capture,
                                                          std::uint64_t caller_offset,
                                                          const void *owner,
                                                          const TelemetryFact &owner_fact,
                                                          std::int32_t input, std::int32_t result) {
  // iOS domain: both constants come from the attested anchor table. The
  // cr_phase_runtime caller/hook values are Android addresses and can never
  // equal the iOS image-relative caller_offset handed to this body.
  std::uint64_t caller_anchor = 0;
  std::uint64_t hook_anchor = 0;
  if (!telemetry_anchor_value("kAttackScaleReturnOffset", &caller_anchor) || caller_anchor == 0 ||
      !telemetry_anchor_value("kAttackScaleOffset", &hook_anchor) || hook_anchor == 0) {
    return result;
  }
  if (caller_offset != caller_anchor) return result;
  const bool changed = phase_attack_scale_cache_update(
      static_cast<std::uint64_t>(capture.generation),
      static_cast<std::uint64_t>(capture.state_epoch), owner, input, result,
      static_cast<std::int32_t>(capture.tick));
  if (!changed) return result;
  TelemetryPhaseEvent record =
      phase_base_record(capture, PhaseRawKind::AttackScale, hook_anchor, caller_offset);
  // Android 716-718 also stores input_step/output_step. The read-only
  // TelemetryPhaseEvent carrier (T1/T2 owns probe_observe_telemetry.inc) has
  // no members for them; append_phase_record() therefore writes both null.
  // This is CU-000377's remaining exact blocker.
  record.entity = owner_fact;
  if (record.entity.validated && record.entity.present) {
    publish_phase_record(static_cast<std::uint64_t>(capture.generation),
                         static_cast<std::uint64_t>(capture.state_epoch), record);
  }
  return result;
}

// ---------------------------------------------------------------------------
// JSON: Android 878-952.
// ---------------------------------------------------------------------------
bool append_native_phase_snapshot_json(JsonWriter &json, const char *name, const NativePhaseSnapshot &value) {
  json.begin_object(name);
  json.field("schema", "native-phase-object.v1");
  json.field("attackValidated", value.attack_validated);
  json.field("movementValidated", value.movement_validated);
  json.field("buffsValidated", value.buffs_validated);
  // Android phase_runtime_telemetry.inc:886 uses the shared nullable_ints
  // helper for the same 32-field batch; same order and same kPhaseRuntimeUnset.
  json.nullable_ints(
      {
          {"attackSequenceStage", value.attack_sequence_stage},
          {"attackTimelineMs", value.attack_timeline_ms},
          {"loadRemainingMs", value.load_remaining_ms},
          {"deployRemainingMs", value.deploy_remaining_ms},
          {"deployPreviousMs", value.deploy_previous_ms},
          {"configuredDeployTimeMs", value.configured_deploy_time_ms},
          {"hitSpeedMs", value.hit_speed_ms},
          {"attackDashTimeMs", value.attack_dash_time_ms},
          {"baseMovementSpeed", value.base_movement_speed},
          {"chargeSpeedMultiplier", value.charge_speed_multiplier},
          {"classicChargeProgress", value.classic_charge_progress},
          {"speedPositivePercent", value.speed_positive_percent},
          {"speedNegativeMagnitude", value.speed_negative_magnitude},
          {"hitSpeedPositivePercent", value.hit_speed_positive_percent},
          {"hitSpeedNegativeMagnitude", value.hit_speed_negative_magnitude},
          {"attackStepInput", value.attack_step_input},
          {"attackStepOutput", value.attack_step_output},
          {"attackStepTick", value.attack_step_tick},
          {"movementStepInput", value.movement_step_input},
          {"movementStepOutput", value.movement_step_output},
          {"movementStepTick", value.movement_step_tick},
          {"deployStepInput", value.deploy_step_input},
          {"deployStepOutput", value.deploy_step_output},
          {"deployStepTick", value.deploy_step_tick},
          {"effectiveMovementSpeed", value.effective_movement_speed},
          {"effectiveMovementSpeedTick", value.effective_movement_speed_tick},
          {"movementDelta", value.movement_delta},
          {"movementDeltaTick", value.movement_delta_tick},
          {"attackSequenceProgressRaw", value.attack_sequence_progress_raw},
          {"attackSequenceProgressLimit", value.attack_sequence_progress_limit},
          {"attackSequenceDecayRemainingMs", value.attack_sequence_decay_remaining_ms},
          {"attackSequenceDecayDurationMs", value.attack_sequence_decay_duration_ms},
      },
      kPhaseRuntimeUnset);
  json.end_object();
  return json.good();
}

bool append_phase_record(JsonWriter &json, const TelemetryPhaseEvent &record) {
  json.begin_object();
  json.field("sequence", record.sequence);
  json.field("tick", record.tick);
  json.field("kind", phase_raw_kind_label(static_cast<PhaseRawKind>(record.kind)));
  json.field("hookOffset", record.hook_offset);
  json.nullable("callerOffset", record.caller_offset, record.caller_offset != 0);  // Android 930-931
  write_telemetry_fact(json, "entity", record.entity);
  write_telemetry_fact(json, "targetBefore", record.target_before);
  write_telemetry_fact(json, "targetAfter", record.target_after);
  if (record.has_buff_global_id) json.field("buffGlobalId", record.buff_global_id);
  else json.field("buffGlobalId", nullptr);
  // Android 937-949: every 32-bit field is emitted through the same unset
  // sentinel.  The B04 native carrier fills them from the real call; the
  // observation fallback keeps the unset value and therefore writes null.
  json.nullable_ints(
      {
          {"buffRemainingMs", record.buff_remaining_ms},
          {"speedMultiplier", record.speed_multiplier},
          {"hitSpeedMultiplier", record.hit_speed_multiplier},
          {"inputStep", record.input_step},
          {"outputStep", record.output_step},
          {"timelineBefore", record.timeline_before},
          {"timelineAfter", record.timeline_after},
      },
      kPhaseRuntimeUnset);
  if (record.has_classic_before) json.field("classicChargeBefore", record.classic_before);
  else json.field("classicChargeBefore", nullptr);
  if (record.has_classic_after) json.field("classicChargeAfter", record.classic_after);
  else json.field("classicChargeAfter", nullptr);
  json.field("success", record.success);
  json.end_object();
  return json.good();
}

// Android 1031-1035: verify_native_binary(libg SHA-256 + build-id) AND
// verify_native_hook_table(16-byte prologues). iOS has no libg image -- the
// engine is the main executable -- so the same two layers are built from the
// ETA-canonical iOS evidence instead:
//   * build identity: the main executable LC_UUID (the pinned approved image,
//     the same authority used by verify_tower_troop_runtime_hook_fingerprints
//     at probe_tower_troop_runtime_telemetry_runtime.inc:518-524);
//   * hook table: every anchored entry resolves to its recorded iOS RVA and
//     its first 16 bytes equal the recorded nativeBytes
//     (evidence/eta-canonical/action-wait, movement-attack, scale-callers,
//     delta-callers, buff-entries, speed-fields *-canonical-proof.json).
// Regions are queried at image.base + offset; a raw RVA is not a task address,
// so the previous offset-as-address call could never validate a real entry.
struct PhaseRuntimeHookFingerprint {
  const char *anchor;
  std::uint64_t offset;
  std::uint8_t bytes[16];
};

bool verify_phase_runtime_hook_fingerprints() {
  EngineImage image;
  std::memset(&image, 0, sizeof(image));
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  if (std::strcmp(image.uuid, "106634aaa96e4e05946af30a92b1ef84") != 0) return false;
  static const PhaseRuntimeHookFingerprint kEntries[] = {
      {"kActionDispatchOffset", 0x614fbc,
       {0xe2, 0x01, 0x00, 0xb4, 0xf4, 0x4f, 0xbe, 0xa9, 0xfd, 0x7b, 0x01, 0xa9, 0xfd, 0x43, 0x00, 0x91}},
      {"kAttackExecuteOffset", 0x6486e8,
       {0xff, 0x83, 0x04, 0xd1, 0xfc, 0x6f, 0x0c, 0xa9, 0xfa, 0x67, 0x0d, 0xa9, 0xf8, 0x5f, 0x0e, 0xa9}},
      {"kTargetSetOffset", 0x64676c,
       {0xfa, 0x67, 0xbb, 0xa9, 0xf8, 0x5f, 0x01, 0xa9, 0xf6, 0x57, 0x02, 0xa9, 0xf4, 0x4f, 0x03, 0xa9}},
      {"kBuffAddedOffset", 0x644748,
       {0xf8, 0x5f, 0xbc, 0xa9, 0xf6, 0x57, 0x01, 0xa9, 0xf4, 0x4f, 0x02, 0xa9, 0xfd, 0x7b, 0x03, 0xa9}},
      {"kMovementScaleOffset", 0x6455a4,
       {0xf8, 0x5f, 0xbc, 0xa9, 0xf6, 0x57, 0x01, 0xa9, 0xf4, 0x4f, 0x02, 0xa9, 0xfd, 0x7b, 0x03, 0xa9}},
      {"kAttackScaleOffset", 0x645684,
       {0xf8, 0x5f, 0xbc, 0xa9, 0xf6, 0x57, 0x01, 0xa9, 0xf4, 0x4f, 0x02, 0xa9, 0xfd, 0x7b, 0x03, 0xa9}},
      {"kEffectiveMovementSpeedOffset", 0x60fe28,
       {0xf6, 0x57, 0xbd, 0xa9, 0xf4, 0x4f, 0x01, 0xa9, 0xfd, 0x7b, 0x02, 0xa9, 0xfd, 0x83, 0x00, 0x91}},
      {"kMovementDeltaOffset", 0x6510c0,
       {0xf8, 0x5f, 0xbc, 0xa9, 0xf6, 0x57, 0x01, 0xa9, 0xf4, 0x4f, 0x02, 0xa9, 0xfd, 0x7b, 0x03, 0xa9}},
      {"kAttackStartReturnOffset", 0x64ae70,
       {0xe8, 0x2b, 0x40, 0xb9, 0x18, 0x01, 0x18, 0x0b, 0xa8, 0xda, 0x43, 0xb9, 0x08, 0x79, 0x1f, 0x12}},
      {"kClassicChargeActionReturnOffset", 0x6511c4,
       {0x88, 0xe2, 0x41, 0xb9, 0x09, 0xe2, 0x84, 0x52, 0x1f, 0x01, 0x09, 0x6b, 0xeb, 0x00, 0x00, 0x54}},
  };
  for (const PhaseRuntimeHookFingerprint &entry : kEntries) {
    std::uint64_t offset = 0;
    if (!telemetry_anchor_value(entry.anchor, &offset) || offset != entry.offset) return false;
    bool mapped = false, readable = false, executable = false;
    if (!address_region_facts(image.base + offset, &mapped, &readable, nullptr, &executable) || !mapped ||
        !readable || !executable) {
      return false;
    }
    std::uint8_t bytes[16] = {};
    if (!read_bytes(image.base + offset, bytes, sizeof(bytes))) return false;
    // telemetry-3 rewrites [4,8) into the build-time `b cave` for every
    // patched event entry (including kAttackScale, which has no ledger row).
    // The two return-site entries are not patched and stay full 16 bytes.
    const bool branch_displaced = std::strcmp(entry.anchor, "kAttackStartReturnOffset") != 0 &&
                                  std::strcmp(entry.anchor, "kClassicChargeActionReturnOffset") != 0;
    for (std::size_t index = 0; index < sizeof(bytes); ++index) {
      if (branch_displaced && index >= 4 && index < 8) continue;
      if (bytes[index] != entry.bytes[index]) return false;
    }
  }
  return true;
}
struct PhaseRecorderSite {
  std::uint64_t entry_offset;
  std::uint32_t stub_word;
  std::uint64_t cave_offset;
};

static const PhaseRecorderSite kPhaseRecorderSites[] = {
    {0x64676c, 0x14347f24u, 0x1366400},  // SITES[8]  kTargetSet
    {0x644748, 0x1434874du, 0x1366480},  // SITES[9]  kBuffAdded
    {0x6455a4, 0x143483d6u, 0x1366500},  // SITES[10] kMovementScale
    {0x645684, 0x143483beu, 0x1366580},  // SITES[11] kAttackScale (no T1 row)
    {0x6510c0, 0x1434554fu, 0x1366600},  // SITES[12] kMovementDelta
    {0x614fbc, 0x143545b0u, 0x1366680},  // SITES[13] kActionDispatch
    {0x6486e8, 0x14347805u, 0x1366700},  // SITES[14] kAttackExecute
    {0x60fe28, 0x14355a55u, 0x1366780},  // SITES[15] kEffectiveMovementSpeed
};

// One SITES[n] recorder is present when entry+4 is the pinned `b` word and
// the decoded target is that site's frozen cave. Reads __TEXT only.
bool phase_recorder_site_installed(const EngineImage &image, const PhaseRecorderSite &site) {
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

bool phase_recorder_sites_installed(std::uint32_t first, std::uint32_t last) {
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  if (first > last || last >= sizeof(kPhaseRecorderSites) / sizeof(kPhaseRecorderSites[0])) return false;
  for (std::uint32_t index = first; index <= last; ++index) {
    if (!phase_recorder_site_installed(image, kPhaseRecorderSites[index])) return false;
  }
  return true;
}

[[maybe_unused]] bool install_phase_action_dispatch_hook() {
  // CU-000389: the installed bit is the SITES[13] build-time recorder stamp,
  // not attestation alone.  Android relocates target+4..+16 behind a 16-byte
  // entry patch; iOS forbids the runtime write, so the build-time site is the
  // legal carrier.
  return verify_phase_runtime_hook_fingerprints() && phase_recorder_sites_installed(5, 5);
}

bool install_phase_runtime_hooks_leg() {
  // CU-000390: all eight SITES[8..15] stamps must be present (s11 has no T1
  // body row but is still patched by telemetry-3).
  return verify_phase_runtime_hook_fingerprints() && phase_recorder_sites_installed(0, 7);
}
