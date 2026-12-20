// Included inside probe_observe_atomic.cpp's anonymous namespace.
//
// ===========================================================================
// runtime telemetry rings: real producer state + exact v1 envelopes
//
// Android counterpart (authority):
//   phase_runtime_telemetry.inc:954/1068        native-phase-runtime.v1
//   special_movement_runtime_telemetry.inc:146 native-special-movement-runtime.v1
//   action_movement_runtime_telemetry.inc:322  native-action-movement-runtime.v1
//   character_state_runtime_telemetry.inc:165  native-character-state-runtime.v1
//   visibility_runtime_telemetry.inc:360       native-visibility-runtime.v1
//   remaining_runtime_telemetry.inc:2011       native-remaining-runtime.v1
//   tower_troop_runtime_telemetry.inc:403/428  native-tower-troop-runtime.v1
//
// Producer boundary
//   The pinned iOS image has no callback-slot ABI for these code points. Every
//   function entry used below is a split prologue (stack adjustment followed by
//   a branch into the image's instrumentation block), so a callback-safe
//   16-byte entry trampoline cannot be proved from the entry alone. The
//   producers therefore run on the SAME observation/step boundary that already
//   reads the exact fields (probe_observe.cpp collect()):
//     * phase/character/visibility edges are measured between two consecutive
//       observations of the same native object identity;
//     * tower-troop objects are decoded from the exact runtime vtable and the
//       field offsets pinned in probe_offsets_generated.h.
//   No event is synthesized: an edge that cannot be completed from measured
//   fields increments rejectedCount and is never written.
// ===========================================================================
//
// C19-B D-11.2: probe_observe_atomic.cpp (the TU that includes this fragment)
// includes probe_combat_eta.h before the fragment, so EtaProviderState and
// eta_provider_state are visible at both the epoch-begin re-read and
// install_remaining_runtime_hooks(). phase_provider_state() is defined below.

struct TelemetryFact {
  bool validated = false;
  bool present = false;
  std::uint64_t native_object_id = 0;
  std::int32_t owner = 0, object_index = 0, secondary_index = 0, card_id = 0, object_kind = 0;
  std::int32_t x = 0, y = 0;
  bool visibility_validated = false;
  std::int32_t invisible_count = 0;
};

struct TelemetryPhaseEvent {
  std::uint64_t sequence = 0;
  std::uint64_t generation = 0, state_epoch = 0;
  std::int64_t tick = 0;
  std::int32_t kind = 0;
  std::uint64_t hook_offset = 0;
  std::uint64_t caller_offset = 0;  // Android 246-255: 0 => null on the wire
  TelemetryFact entity, target_before, target_after;
  std::uint32_t buff_global_id = 0;
  bool has_buff_global_id = false;
  std::int32_t classic_before = 0, classic_after = 0;
  bool has_classic_before = false, has_classic_after = false;
  // Android PhaseRawRecord fields that the original writer emits.  The
  // observed edge left them unset; the B04 native carrier fills the same
  // members from the real pre/post call.  (-2147483647-1) is the original
  // kPhaseRuntimeUnset sentinel and is written as null.
  std::int32_t buff_remaining_ms = (-2147483647 - 1);
  std::int32_t speed_multiplier = (-2147483647 - 1);
  std::int32_t hit_speed_multiplier = (-2147483647 - 1);
  std::int32_t input_step = (-2147483647 - 1);
  std::int32_t output_step = (-2147483647 - 1);
  std::int32_t timeline_before = (-2147483647 - 1);
  std::int32_t timeline_after = (-2147483647 - 1);
  bool success = false;
};

struct TelemetryVisibilityEvent {
  std::uint64_t sequence = 0;
  std::uint64_t generation = 0, state_epoch = 0;
  std::int64_t tick = 0;
  std::int32_t kind = 0;  // 1 became_invisible, 2 became_visible
  std::uint64_t hook_offset = 0, caller_offset = 0;
  TelemetryFact subject;
  std::uint32_t buff_global_id = 0;
  std::int32_t before = 0, after = 0;
};

struct TelemetryCharacterEvent {
  std::uint64_t sequence = 0;
  std::uint64_t generation = 0, state_epoch = 0;
  std::int64_t tick = 0;
  std::uint64_t hook_offset = 0, caller_offset = 0;
  std::int32_t previous_state = 0, requested_state = 0, committed_state = 0;
  TelemetryFact before, after;
  bool position_changed = false;
};

struct TelemetrySpecialEvent {
  std::uint64_t sequence = 0;
  std::uint64_t generation = 0, state_epoch = 0;
  std::int64_t tick = 0;
  std::uint64_t hook_offset = 0, caller_offset = 0;
  TelemetryFact before, after, target;
  std::int32_t requested_x = 0, requested_y = 0;
  std::int32_t target_radius = 0, operation_flag = 1;
  std::int32_t cooldown_before_ms = 0, cooldown_after_ms = 0;
  bool position_changed = false;
};

struct TelemetryActionEvent {
  std::uint64_t sequence = 0;
  std::uint64_t generation = 0, state_epoch = 0;
  std::int64_t tick = 0;
  std::int32_t kind = 0;  // 0 golden knight, 1 boss bandit, 2 elite archer
  std::uint64_t hook_offset = 0, caller_offset = 0;
  std::uint32_t action_data_global_id = 0;
  std::int64_t action_class_vtable_offset = 0;
  bool has_runtime_class = false;
  std::int64_t runtime_class_vtable_offset = 0;
  char action_name[129] = {};
  // Android ActionMovementRawRecord.action_name_size: the wire length the
  // serializer gates on and passes to append_json_utf8_string. Written
  // through copy_action_movement_identity by the observation producer below.
  std::size_t action_name_size = 0;
  TelemetryFact before, after, target;
  std::int32_t chain_index = 0;
  bool has_chain_index = false;
  bool position_changed = false;
};

// Android remaining_runtime_telemetry.inc:22-23/35-58 sentinels and the
// original raw-kind/transform enums. They must be visible before the record
// carrier so the wire fields use the Android type and default values verbatim.
constexpr std::int32_t kRemainingRuntimeUnset = (-2147483647 - 1);
constexpr std::int32_t kRemainingRuntimeGlobalIdUnset = 0;
// The single remaining numbering every producer and the envelope writer use.
enum class RemainingRawKind : std::uint8_t {
  AreaCreate = 1,
  AreaExpire = 2,
  ResourceDelta = 3,
  TowerAggroAcquire = 4,
  TowerAggroChange = 5,
  TowerAggroLose = 6,
  TowerActivate = 7,
  LifetimeSpawn = 8,
  LifetimeDespawn = 9,
  Transform = 10,
  SpawnAttach = 11,
  AreaDamageEligibility = 12,
  AreaRelationParent = 13,
  AreaRelationFollow = 14,
  AreaRelationRelated = 15,
  AreaActionSpawn = 16,
};
enum class RemainingTransformKind : std::uint8_t { None = 0, Character = 1, Projectile = 2 };
struct TelemetryRemainingEvent {
  std::uint64_t sequence = 0;
  std::uint64_t generation = 0, state_epoch = 0;
  std::int64_t tick = 0;
  // Android remaining_runtime_telemetry.inc:65: the record carries the
  // original raw kind; there is no second wire numbering family.
  RemainingRawKind kind = RemainingRawKind::LifetimeSpawn;
  std::uint64_t hook_offset = 0;
  std::uint64_t caller_offset = 0;
  // caller_offset == 0 is the wire "no caller" value (Android 1962);
  // RemainingRawRecord carries no separate presence flag.
  TelemetryFact entity, source, target, target_before, target_after;
  std::int32_t object_kind = -1;
  std::int64_t runtime_vtable_offset = 0;
  // Android :80-85: every resource value defaults to the "not set" sentinel,
  // so a real zero is distinguishable from unset on the wire.
  std::int32_t resource_pre = kRemainingRuntimeUnset, resource_post = kRemainingRuntimeUnset;
  std::int32_t resource_delta = kRemainingRuntimeUnset;
  std::int32_t amount = kRemainingRuntimeUnset, configured_amount = kRemainingRuntimeUnset;
  std::int32_t resource_owner = kRemainingRuntimeUnset;
  const char *resource_cause = "none";
  bool result = false, option = false, committed = false, reset_target = false;
  // C09-B/CU-000521: the 8 members Android's RemainingRawRecord already
  // carries; the writer emits every one of them as an existing JSON key.
  // Integer defaults are the Android sentinels, so unset -> null on the wire.
  std::int32_t data_before_global_id = kRemainingRuntimeGlobalIdUnset;
  std::int32_t data_after_global_id = kRemainingRuntimeGlobalIdUnset;
  std::int32_t expected_character_data_global_id = kRemainingRuntimeGlobalIdUnset;
  std::int32_t expected_projectile_data_global_id = kRemainingRuntimeGlobalIdUnset;
  std::int32_t configured_data_global_id = kRemainingRuntimeGlobalIdUnset;
  std::int32_t area_remaining_life_ms = kRemainingRuntimeUnset;
  RemainingTransformKind transform_kind = RemainingTransformKind::None;
  bool complete_context = false;
};

// Fixed storage for pointer-free telemetry records. The epoch surface is the
// iOS port of Android epoch_ring.h:15-89: a lifecycle reset drains
// publishers, invalidates the identity, rewrites the retained boundary and
// counters, then publishes the new identity. iOS collect() is serialized on
// the observation thread, so the drain is a structural guard (no producer
// can be mid-copy) rather than a contended hot path.
template <typename Record, std::uint32_t Capacity>
struct TelemetryRing {
  Record records[Capacity] = {};
  std::atomic<std::uint64_t> published_sequence[Capacity] = {};
  std::atomic<std::uint64_t> generation{0}, state_epoch{0};
  std::atomic<std::uint64_t> next_sequence{1}, epoch_first{1}, oldest_retained{1}, overflow{0}, rejected{0};
  std::atomic<bool> active{false}, resetting{false};
  std::atomic<std::uint32_t> publishers{0};
  std::atomic_flag epoch_lock = ATOMIC_FLAG_INIT;

  bool matches(std::uint64_t next_generation, std::uint64_t next_state_epoch) const {
    return generation.load(std::memory_order_acquire) == next_generation &&
           state_epoch.load(std::memory_order_acquire) == next_state_epoch;
  }
  bool enter(std::uint64_t next_generation, std::uint64_t next_state_epoch) {
    if (resetting.load(std::memory_order_acquire)) return false;
    publishers.fetch_add(1, std::memory_order_acq_rel);
    if (!resetting.load(std::memory_order_acquire) && matches(next_generation, next_state_epoch)) return true;
    leave();
    return false;
  }
  void leave() { publishers.fetch_sub(1, std::memory_order_acq_rel); }

  void begin(std::uint64_t next_generation, std::uint64_t next_state_epoch) {
    // Android epoch_ring.h:25-40 resets on every call; the call sites guard on
    // identity, so no fast path is kept here (exact Android block).
    resetting.store(true, std::memory_order_release);
    while (publishers.load(std::memory_order_acquire) != 0) {
      // Drain a producer that passed the reset gate before it was raised.
    }
    while (epoch_lock.test_and_set(std::memory_order_acquire)) {
      // Cold lifecycle boundary, never a hot callback.
    }
    generation.store(0, std::memory_order_release);
    state_epoch.store(0, std::memory_order_release);
    const std::uint64_t first = next_sequence.load(std::memory_order_acquire);
    epoch_first.store(first, std::memory_order_release);
    oldest_retained.store(first, std::memory_order_release);
    overflow.store(0, std::memory_order_release);
    rejected.store(0, std::memory_order_release);
    state_epoch.store(next_state_epoch, std::memory_order_release);
    generation.store(next_generation, std::memory_order_release);
    active.store(true, std::memory_order_release);
    epoch_lock.clear(std::memory_order_release);
    resetting.store(false, std::memory_order_release);
  }
  bool identity(std::uint64_t next_generation, std::uint64_t next_state_epoch) const {
    return active.load(std::memory_order_acquire) && matches(next_generation, next_state_epoch);
  }
  void reject(std::uint64_t next_generation, std::uint64_t next_state_epoch) {
    if (enter(next_generation, next_state_epoch)) {
      rejected.fetch_add(1, std::memory_order_relaxed);
      leave();
    }
  }
  // Android epoch_ring.h:49-64 (publish) has a single by-value entry: the
  // sequence is assigned first, the complete record is copied, and only then
  // is the release marker stored. No API hands out a published slot, so a
  // producer can never be observed between admission and its field writes.
  // The identity comes from the record's own input context, never from the
  // ring container (a reset may already hold a newer pair).
  std::uint64_t publish(Record record) {
    if (!enter(record.generation, record.state_epoch)) return 0;
    const std::uint64_t sequence = next_sequence.fetch_add(1, std::memory_order_acq_rel);
    record.sequence = sequence;
    if (sequence - oldest_retained.load(std::memory_order_acquire) >= Capacity) {
      oldest_retained.fetch_add(1, std::memory_order_acq_rel);
      overflow.fetch_add(1, std::memory_order_relaxed);
    }
    const std::uint32_t index = static_cast<std::uint32_t>((sequence - 1) % Capacity);
    published_sequence[index].store(0, std::memory_order_relaxed);
    records[index] = record;
    published_sequence[index].store(sequence, std::memory_order_release);
    leave();
    return sequence;
  }
};

constexpr std::uint32_t kPhaseRingCapacity = 4096;
constexpr std::uint32_t kSpecialMovementRingCapacity = 1024;
constexpr std::uint32_t kActionMovementRingCapacity = 1024;
constexpr std::uint32_t kCharacterStateRingCapacity = 2048;
constexpr std::uint32_t kVisibilityRingCapacity = 4096;
constexpr std::uint32_t kRemainingRingCapacity = 4096;
constexpr std::uint32_t kTowerTroopRingCapacity = 256;

struct ObservationEvents {
  TelemetryRing<TelemetryPhaseEvent, kPhaseRingCapacity> phase_ring;
  TelemetryRing<TelemetryVisibilityEvent, kVisibilityRingCapacity> visibility_ring;
  TelemetryRing<TelemetryCharacterEvent, kCharacterStateRingCapacity> character_ring;
  TelemetryRing<TelemetrySpecialEvent, kSpecialMovementRingCapacity> special_ring;
  TelemetryRing<TelemetryActionEvent, kActionMovementRingCapacity> action_ring;
  TelemetryRing<TelemetryRemainingEvent, kRemainingRingCapacity> remaining_ring;
};
ObservationEvents &observationEvents() {
  static ::crprobe::replay::WorldLocal<ObservationEvents> worlds;
  return worlds.get();
}

std::atomic<bool> g_ring_installed[7] = {};
std::atomic<bool> g_ring_attested[7] = {};

// C19-B D-3.7/D-8.2: phase provider readiness is the ring-5 install state set
// by install_phase_runtime_hooks(). The accessor only reads; it never writes.
bool phase_provider_state(bool *attested, bool *installed) {
  if (attested == nullptr || installed == nullptr) return false;
  *attested = g_ring_attested[5];
  *installed = g_ring_installed[5];
  return true;
}

// ---------------------------------------------------------------------------
// Event-hook identities. These are the Android authority code points the v1
// wire contract names; the iOS producer above maps a measured observation edge
// onto the same semantic edge. They are read from the generated anchored table,
// never hardcoded here.
// ---------------------------------------------------------------------------
const char *const kPhaseHookAnchors[] = {
    "kCanonicalPhaseAttackStartHook",   "kCanonicalPhaseAttackReleaseHook",
    "kCanonicalPhaseEffectApplyHook",   "kCanonicalPhaseAttackScaleHook",
    "kCanonicalPhaseMovementScaleHook", "kCanonicalPhaseEffectiveSpeedHook",
    "kCanonicalPhaseMovementDeltaHook", "kCanonicalPhaseTargetResetHook",
    "kCanonicalPhaseClassicChargeHook", "kCanonicalPhaseDeployScaleHook",
};
const char *const kPhaseKindNames[] = {
    "attack_start", "attack_release", "effect_apply", "attack_scale", "movement_scale",
    "effective_movement_speed", "movement_delta", "target_reset", "classic_charge_ready", "deploy_scale",
};

bool telemetry_anchor_value(const char *name, std::uint64_t *value) {
  const char *gap = "";
  return offset_lookup(name, value, &gap);
}

bool telemetry_read_i32(std::uint64_t address, std::int32_t *out) {
  std::uint32_t value = 0;
  if (!read_u32(address, &value)) return false;
  *out = static_cast<std::int32_t>(value);
  return true;
}

TelemetryFact telemetry_make_fact(const ObjectView &object) {
  TelemetryFact fact;
  fact.validated = true;
  fact.present = true;
  fact.native_object_id = static_cast<std::uint64_t>(object.native_object_id);
  fact.owner = object.owner;
  fact.object_index = object.object_index;
  fact.secondary_index = object.secondary_index;
  fact.card_id = object.card_id;
  fact.object_kind = object.object_kind_known ? object.object_kind : 0;
  fact.x = object.x;
  fact.y = object.y;
  fact.visibility_validated = object.invisible_count_ok;
  fact.invisible_count = object.invisible_count;
  return fact;
}

bool telemetry_find_fact(const Capture &capture, std::int32_t owner, std::int32_t native_id, TelemetryFact *out) {
  if (out == nullptr) return false;
  for (std::uint32_t index = 0; index < capture.count; ++index) {
    const ObjectView &object = capture.objects[index];
    if (object.owner == owner && object.native_object_id == native_id) {
      *out = telemetry_make_fact(object);
      return true;
    }
  }
  return false;
}

void write_telemetry_fact(JsonWriter &json, const char *name, const TelemetryFact &fact) {
  json.begin_object(name);
  json.field("validated", fact.validated);
  json.field("present", fact.present);
  if (!fact.present) {
    json.field("nativeObjectId", nullptr);
    json.field("entityKey", nullptr);
    json.field("owner", nullptr);
    json.field("objectIndex", nullptr);
    json.field("secondaryIndex", nullptr);
    json.field("cardId", nullptr);
    json.field("objectKind", nullptr);
    json.field("position", nullptr);
    json.field("visibilityValidated", false);
    json.field("invisibleCount", nullptr);
    json.end_object();
    return;
  }
  json.field("nativeObjectId", fact.native_object_id);
  json.begin_array("entityKey");
  json.element(fact.owner);
  json.element(-2);
  json.element(fact.native_object_id);
  json.end_array();
  json.field("owner", fact.owner);
  json.field("objectIndex", fact.object_index);
  json.field("secondaryIndex", fact.secondary_index);
  json.field("cardId", fact.card_id);
  json.field("objectKind", fact.object_kind);
  json.begin_array("position");
  json.element(fact.x);
  json.element(fact.y);
  json.end_array();
  json.field("visibilityValidated", fact.visibility_validated);
  if (fact.visibility_validated) json.field("invisibleCount", fact.invisible_count);
  else json.field("invisibleCount", nullptr);
  json.end_object();
}

// ---------------------------------------------------------------------------
// Object sampling: static class identity, LogicCharacter state, tower troops.
// ---------------------------------------------------------------------------
void telemetry_sample_object(ObjectView *object) {
  if (object == nullptr || object->address == 0) return;
  std::uint64_t vptr = 0;
  std::int64_t vptr_offset = 0;
  if (!read_u64(object->address, &vptr) || vptr == 0 || !image_offset(vptr, &vptr_offset)) return;
  object->object_vptr_ok = true;
  object->object_vptr_offset = vptr_offset;

  std::uint64_t character_vtable = 0;
  if (telemetry_anchor_value("kCharacterVtableOffset", &character_vtable) &&
      static_cast<std::uint64_t>(vptr_offset) == character_vtable) {
    object->object_kind_known = true;
    object->object_kind = 5;
    std::uint64_t state_offset = 0;
    if (telemetry_anchor_value("kCharacterStateFieldOffset", &state_offset)) {
      std::int32_t state = 0;
      if (telemetry_read_i32(object->address + state_offset, &state) && state >= 0 && state <= 16) {
        object->character_state_known = true;
        object->character_state = state;
      }
    }
  }

  std::uint64_t area_vtable = 0, tower_vtable = 0;
  if (telemetry_anchor_value("kAreaEffectObjectVtableOffset", &area_vtable) &&
      static_cast<std::uint64_t>(vptr_offset) == area_vtable) {
    object->object_kind_known = true;
    object->object_kind = 3;
  } else if (telemetry_anchor_value("kTowerObjectVtableOffset", &tower_vtable) &&
             static_cast<std::uint64_t>(vptr_offset) == tower_vtable) {
    object->object_kind_known = true;
    object->object_kind = 4;
  }

  if (object->special_component_ok && object->special_component_address != 0) {
    std::uint64_t cooldown_offset = 0;
    if (telemetry_anchor_value("kSpecialComponentDashCooldownFieldOffset", &cooldown_offset)) {
      std::int32_t cooldown = 0;
      if (telemetry_read_i32(object->special_component_address + cooldown_offset, &cooldown) && cooldown >= 0) {
        object->special_cooldown_ok = true;
        object->special_cooldown_ms = cooldown;
      }
    }
  }

  // Tower state comes only from validated Action records projected after
  // the complete entity vector is owned. An Entity vptr is not an Action.
}

// ---------------------------------------------------------------------------
// Measured-edge producers. The previous observation is keyed by native object
// identity, so an event can only be emitted for the SAME object.
// ---------------------------------------------------------------------------
struct TelemetryPreviousObject {
  bool used = false;
  std::int32_t native_object_id = 0;
  std::int64_t tick = -1;
  std::int32_t x = 0, y = 0;
  bool attack_ok = false;
  std::int32_t attack_stage = 0, deploy_remaining = 0;
  bool target_ok = false;
  std::int32_t target_owner = -1, target_native_id = 0;
  bool invisible_ok = false;
  std::int32_t invisible_count = 0;
  bool state_ok = false;
  std::int32_t character_state = 0;
  bool charge_ok = false;
  std::int32_t classic_charge = 0;
  bool effects_ok = false;
  std::uint32_t effect_count = 0;
  std::uint32_t effect_gids[kObservedMaxEffects] = {};
  TelemetryFact last_fact = {};
  TelemetryFact last_target = {};
  // Pre-remove capture snapshot (Android 995-1034): the last observation in
  // which the object was still present carries the measured address, vtable,
  // data global id and exact-area remaining life the remove lane freezes.
  std::uint64_t last_address = 0;
  std::uint64_t last_vtable_offset = 0;
  std::int32_t last_data_global_id = 0;
  std::int32_t last_area_remaining_life_ms = (-2147483647 - 1);
  bool special_component_ok = false, special_cooldown_ok = false;
  std::int32_t special_cooldown_ms = 0;
  bool action_present = false;
  std::int64_t action_runtime_vptr = 0, action_data_vptr = 0;
  std::uint32_t action_gid = 0;
  std::int32_t action_state = 0, action_chain = -1;
  bool action_state_known = false, action_chain_known = false;
  char action_name[129] = {};
  bool object_kind_known = false;
  std::int32_t object_kind = 0;
  bool hp_ok = false;
  std::int32_t hp = 0, max_hp = 0;
  bool area_expire_emitted = false;
};

struct PreviousObservation {
  TelemetryPreviousObject previous_objects[kMaxAtomicObjects];
  std::uint32_t previous_object_count = 0;
  // N-7: the observation thread writes these, the build-time entry caves read
  // them on engine threads.  Plain uint64_t was a data race (UB); atomics make
  // the read/write ordered without changing the first-frame semantics.
  std::atomic<std::uint64_t> previous_generation{0};
  std::atomic<std::uint64_t> previous_state_epoch{0};
  std::int32_t previous_elixir[2] = {0, 0};
  bool previous_elixir_ok[2] = {false, false};
};
PreviousObservation &previousObservation() {
  static ::crprobe::replay::WorldLocal<PreviousObservation> worlds;
  return worlds.get();
}

TelemetryPreviousObject *telemetry_previous_for(std::int32_t native_id) {
  for (std::uint32_t index = 0; index < previousObservation().previous_object_count; ++index) {
    if (previousObservation().previous_objects[index].used && previousObservation().previous_objects[index].native_object_id == native_id) {
      return &previousObservation().previous_objects[index];
    }
  }
  if (previousObservation().previous_object_count >= kMaxAtomicObjects) return nullptr;
  TelemetryPreviousObject *entry = &previousObservation().previous_objects[previousObservation().previous_object_count++];
  *entry = TelemetryPreviousObject{};
  entry->used = true;
  entry->native_object_id = native_id;
  return entry;
}

bool telemetry_effect_gid(const ObjectView &object, std::uint32_t index, std::uint32_t *out) {
  if (!object.effects_valid || index >= object.effects_count || index >= kObservedMaxEffects) return false;
  const std::uint32_t gid = object.effects[index].buff_global_id;
  if (gid == 0) return false;
  *out = gid;
  return true;
}

bool telemetry_find_new_effect_gid(const ObjectView &object, const TelemetryPreviousObject &previous,
                                   std::uint32_t *out) {
  for (std::uint32_t index = 0; index < object.effects_count && index < kObservedMaxEffects; ++index) {
    std::uint32_t gid = 0;
    if (!telemetry_effect_gid(object, index, &gid)) continue;
    bool seen = false;
    for (std::uint32_t prior = 0; prior < previous.effect_count; ++prior) {
      if (previous.effect_gids[prior] == gid) {
        seen = true;
        break;
      }
    }
    if (!seen) {
      *out = gid;
      return true;
    }
  }
  return false;
}

bool telemetry_find_removed_effect_gid(const ObjectView &object, const TelemetryPreviousObject &previous,
                                       std::uint32_t *out) {
  for (std::uint32_t index = 0; index < previous.effect_count; ++index) {
    const std::uint32_t gid = previous.effect_gids[index];
    bool still_present = false;
    for (std::uint32_t current = 0; current < object.effects_count && current < kObservedMaxEffects; ++current) {
      std::uint32_t current_gid = 0;
      if (telemetry_effect_gid(object, current, &current_gid) && current_gid == gid) {
        still_present = true;
        break;
      }
    }
    if (!still_present) {
      *out = gid;
      return true;
    }
  }
  return false;
}

bool telemetry_character_card(std::int32_t card_id) {
  switch (card_id) {
    case 26000046:
    case 26000055:
    case 26000062:
    case 203000062:
    case 26000074:
    case 26000081:
    case 26000093:
    case 26000103:
    case 26000115:
      return true;
    default:
      return false;
  }
}

// ---------------------------------------------------------------------------
// Code-unit parity modules (see each file's header for the Android lines).
// They are included here, after the measured-observation helpers they use and
// before telemetry_observe_capture()/the envelope writers.
// ---------------------------------------------------------------------------
#include "probe_epoch_ring_runtime.inc"
#include "probe_phase_runtime_telemetry_runtime.inc"
#include "probe_tower_troop_runtime_telemetry_runtime.inc"
#include "probe_visibility_runtime_telemetry_runtime.inc"
#include "probe_action_movement_runtime_telemetry_runtime.inc"
#include "probe_character_state_runtime_telemetry_runtime.inc"
#include "probe_special_movement_runtime_telemetry_runtime.inc"
#include "probe_remaining_runtime_telemetry_runtime.inc"
#include "probe_telemetry_entry_carrier_runtime.inc"
#include "probe_b04_call_carrier_runtime.inc"

// CU-000359: resolve the measured caller offset for a phase edge from the
// return address the build-time entry cave saved (x30) and staged for that
// row.  A missing stage returns 0, which the wire writes as null; no anchor is
// ever promoted to a caller identity.
std::uint64_t phase_entry_caller_offset(TelemetryEntryRow row, const Capture &capture) {
  std::uint64_t lr = 0;
  if (!telemetry_entry_take_caller(row, static_cast<std::uint64_t>(capture.generation),
                                   static_cast<std::uint64_t>(capture.state_epoch), &lr)) {
    return 0;
  }
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return 0;
  return phase_caller_offset(reinterpret_cast<const void *>(lr), image.base);
}

void telemetry_append_phase(const Capture &capture, const ObjectView &object, std::int32_t kind,
                            std::uint64_t hook_offset, const TelemetryPreviousObject &previous,
                            std::uint32_t buff_gid, bool has_buff, TelemetryEntryRow caller_row) {
  const std::uint64_t caller_offset = phase_entry_caller_offset(caller_row, capture);
  TelemetryPhaseEvent record =
      phase_base_record(capture, static_cast<PhaseRawKind>(kind), hook_offset, caller_offset);
  record.entity = telemetry_make_fact(object);
  record.target_before.present = false;
  record.target_after.present = false;
  if (previous.target_ok) {
    (void)telemetry_find_fact(capture, previous.target_owner, previous.target_native_id, &record.target_before);
  }
  if (object.target_reference_resolved) {
    (void)telemetry_find_fact(capture, object.target_reference_owner, object.target_reference_native_id,
                              &record.target_after);
  }
  record.buff_global_id = buff_gid;
  record.has_buff_global_id = has_buff;
  record.success = true;
  (void)publish_phase_record(record.generation, record.state_epoch, record);
}




void telemetry_observe_capture(const Capture &capture) {
  const std::uint64_t generation = static_cast<std::uint64_t>(capture.generation);
  const std::uint64_t state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  // Suppress each observed lane only when its native producer is ready.
  // Both visibility transitions share the remove row's visibility gate.
  // The shared Buff-add row can run for visibility alone, so use dispatch
  // for phase readiness. Both action movement rows share one install gate.
  const bool native_visibility = b04_row_ready(kB04BuffRemove);
  const bool native_phase = b04_row_ready(kB04ActionDispatch);
  const bool native_character = b04_row_ready(kB04StateSetter);
  const bool native_special = b04_row_ready(kB04SpecialExecute);
  const bool native_action = b04_row_ready(kB04GoldenKnight);
  const bool native_tower_aggro = b04_row_ready(kB04TargetSet) &&
      g_phase_remaining_tower_aggro_observer.load(std::memory_order_acquire) != nullptr;
  const bool native_tower_activation = native_phase &&
      g_phase_remaining_action_observer.load(std::memory_order_acquire) != nullptr;
  // Cold lifecycle boundary: each module owns its epoch begin (Android
  // commit/begin rows). The tower snapshot cache is cleared only on a real
  // epoch change so a mid-epoch observation never erases measured state.
  if (!observationEvents().phase_ring.identity(generation, state_epoch)) begin_phase_runtime_epoch(generation, state_epoch);
  if (!observationEvents().visibility_ring.identity(generation, state_epoch)) visibility_refresh_epoch(generation, state_epoch);
  if (!observationEvents().character_ring.identity(generation, state_epoch)) begin_character_state_runtime_epoch(generation, state_epoch);
  if (!observationEvents().special_ring.identity(generation, state_epoch)) begin_special_movement_runtime_epoch(generation, state_epoch);
  if (!observationEvents().action_ring.identity(generation, state_epoch)) begin_action_movement_runtime_epoch(generation, state_epoch);
  remaining_refresh_epoch(generation, state_epoch);
  if (previousObservation().previous_generation.load(std::memory_order_acquire) != generation ||
      previousObservation().previous_state_epoch.load(std::memory_order_acquire) != state_epoch) {
    // Tower epoch is initialized by the actual pre-load/promote producer.
    previousObservation().previous_generation.store(generation, std::memory_order_release);
    previousObservation().previous_state_epoch.store(state_epoch, std::memory_order_release);
    previousObservation().previous_object_count = 0;
    previousObservation().previous_elixir_ok[0] = false;
    previousObservation().previous_elixir_ok[1] = false;
  }
  for (std::uint32_t index = 0; index < capture.count; ++index) {
    const ObjectView &object = capture.objects[index];
    TelemetryPreviousObject *previous = telemetry_previous_for(object.native_object_id);
    if (previous == nullptr) continue;
    const bool had_previous = previous->tick >= 0;
    // Tower init/tick belongs after native Action execution, never collect.
    // Phase cache membership (Android reserve_phase_cache).
    if (object.phase_base.valid || object.phase_movement.valid) {
      reserve_phase_cache(capture, reinterpret_cast<const void *>(object.address));
    }
    // Remaining lifetime spawn edge (first committed observation). The native
    // shared-spawn observer owns the record while it is bound (B05/E16); this
    // measured edge is the fallback for an image without the carriers.
    if (!had_previous && !remaining_native_lifecycle_bound()) {
      remaining_runtime_note_observed_spawn(capture, object);
    }
    // Area eligibility cache membership (Android 442-457 store slot).
    if (object.object_kind == 3 && object.address != 0) {
      remaining_lock(g_remaining_area_eligibility_cache_lock);
      remaining_area_eligibility_cache_refresh_locked(generation, state_epoch);
      RemainingAreaEligibilityCacheEntry *entry = remaining_area_eligibility_cache_store_slot_locked(
          static_cast<std::uintptr_t>(object.address), 0, 0);
      if (entry != nullptr) {
        *entry = RemainingAreaEligibilityCacheEntry{};
        entry->valid = true;
        entry->generation = generation;
        entry->state_epoch = state_epoch;
        entry->subject_native_object_id = static_cast<std::uint32_t>(object.native_object_id);
        entry->option = 0;
        entry->result = true;
        entry->subject_pointer = static_cast<std::uintptr_t>(object.address);
      }
      remaining_unlock(g_remaining_area_eligibility_cache_lock);
    }

    if (!native_visibility && had_previous && object.invisible_count_ok && previous->invisible_ok) {
      const std::int32_t before = previous->invisible_count;
      const std::int32_t after = object.invisible_count;
      const bool became_invisible = before == 0 && after > 0;
      const bool became_visible = before > 0 && after == 0;
      if (became_invisible || became_visible) {
        std::uint32_t buff_gid = 0;
        const bool found = became_invisible ? telemetry_find_new_effect_gid(object, *previous, &buff_gid)
                                            : telemetry_find_removed_effect_gid(object, *previous, &buff_gid);
        std::uint64_t hook = 0;
        const char *hook_name = became_invisible ? "kCanonicalVisibilityInvisibleHook"
                                                 : "kCanonicalVisibilityVisibleHook";
        // Live transition lane: prefer the native entry pre-context staged by
        // the build-time visibility cave (exact Buff component/entry pointers
        // -> visibility_prepare_buff_transition, CU-000410); fall back to the
        // measured pre/post pair when no entry frame exists.  The commit unit
        // owns finish/publish (CU-000411).
        VisibilityMutationContext visibility_prepared;
        bool prepared = false;
        VisibilityMutationContext entry_prepared;
        // N-6: pass the observed buff global id so a same-subject sibling buff
        // cannot be paired with this edge; gid 0 (finder miss) uses the fallback.
        if (buff_gid != 0 &&
            visibility_entry_take_context(object.address, buff_gid, generation, state_epoch, &entry_prepared)) {
          const bool kind_matches =
              (became_invisible && entry_prepared.kind == VisibilityMutationKind::Apply) ||
              (became_visible && entry_prepared.kind == VisibilityMutationKind::Remove);
          if (kind_matches) {
            entry_prepared.invisible_count_after = after;
            visibility_prepared = entry_prepared;
            prepared = true;
          }
        }
        if (!prepared) {
          prepared = found && visibility_prepare_observed(before, after, buff_gid, &visibility_prepared);
        }
        const std::uint64_t expected_caller = visibility_expected_caller_offset(
            became_invisible ? VisibilityMutationKind::Apply : VisibilityMutationKind::Remove);
        // CU-000413/CU-000414: the only legal caller identity is the x30 the
        // build-time entry cave saved and staged with the mutation context.
        // A context without a measured return address has no caller; the
        // commit below is rejected (fail-closed) instead of promoting the
        // canonical anchor table entry to a fake caller.  On an image without
        // the C08 carriers this necessarily shrinks visibility from
        // anchor-published to zero-publish/all-reject; that is a recorded
        // residual, deliberately fail-closed.
        std::uint64_t measured_caller = 0;
        if (prepared && visibility_prepared.caller_lr != 0) {
          EngineImage vis_image{};
          engine_image(&vis_image);
          if (vis_image.located && vis_image.base != 0) {
            measured_caller = visibility_caller_offset(visibility_prepared.caller_lr, vis_image.base);
          }
        }
        bool subject_vector_valid = false;
        const bool subject_committed =
            prepared && visibility_subject_is_committed(capture, object.native_object_id, &subject_vector_valid);
        // CU-000414: expected is the iOS only-call return site; the gate now
        // compares it with the measured return address, not with a second
        // static table entry.
        if (subject_committed && telemetry_anchor_value(hook_name, &hook) &&
            hook == (became_invisible ? kBuffApplyOffset : kBuffRemoveOffset) &&
            measured_caller != 0 && measured_caller == expected_caller) {
          visibility_commit_buff_transition(capture, visibility_prepared, telemetry_make_fact(object), after,
                                            measured_caller);
        } else {
          visibility_reject_capture(generation, state_epoch);
        }
      } else if (before != after) {
        visibility_reject_capture(generation, state_epoch);
      }
    }

    if (!native_phase && had_previous && object.phase_base.valid && previous->attack_ok) {
      const std::int32_t stage = object.phase_base.stage;
      bool emitted = false;
      if (phase_target_set_hook(object, *previous)) {
        std::uint64_t hook = 0;
        if (telemetry_anchor_value("kCanonicalPhaseTargetResetHook", &hook)) {
          telemetry_append_phase(capture, object, 7, hook, *previous, 0, false,
                                 kEntryPhaseTargetSet);
          emitted = true;
        } else observationEvents().phase_ring.reject(generation, state_epoch);
      }
      if (!emitted && stage != previous->attack_stage &&
          (phase_attack_execute_hook(object, *previous) ||
           phase_action_dispatch_hook(object, *previous, nullptr))) {
        const std::int32_t kind = stage < previous->attack_stage ? 1 : 0;
        // CU-000359: the stage decrease is kAttackExecute's entry; the
        // increase is kActionDispatch's.
        const TelemetryEntryRow caller_row =
            kind == 1 ? kEntryPhaseAttackExecute : kEntryPhaseActionDispatch;
        std::uint64_t hook = 0;
        if (telemetry_anchor_value(kPhaseHookAnchors[kind], &hook)) {
          telemetry_append_phase(capture, object, kind, hook, *previous, 0, false, caller_row);
          emitted = true;
        } else observationEvents().phase_ring.reject(generation, state_epoch);
      }
      if (!emitted) {
        std::uint32_t buff_gid = 0;
        const bool found = phase_buff_added_hook(object, *previous, &buff_gid);
        std::uint64_t hook = 0;
        if (found && telemetry_anchor_value("kCanonicalPhaseEffectApplyHook", &hook)) {
          telemetry_append_phase(capture, object, 2, hook, *previous, buff_gid, true,
                                 kEntryPhaseBuffAdded);
          emitted = true;
        } else observationEvents().phase_ring.reject(generation, state_epoch);
      }
      if (!emitted && phase_movement_delta_hook(object, *previous)) {
        std::uint64_t hook = 0;
        if (telemetry_anchor_value("kCanonicalPhaseMovementDeltaHook", &hook)) {
          telemetry_append_phase(capture, object, 6, hook, *previous, 0, false,
                                 kEntryPhaseMovementDelta);
          emitted = true;
        } else observationEvents().phase_ring.reject(generation, state_epoch);
      }
      bool classic_charge_ready = false;
      const bool classic_candidate = phase_action_dispatch_hook(object, *previous, &classic_charge_ready);
      if (!emitted && classic_candidate && classic_charge_ready) {
        std::uint64_t hook = 0;
        if (telemetry_anchor_value("kCanonicalPhaseClassicChargeHook", &hook)) {
          // CU-000454/D05: build the complete record from this capture's own
          // identity, then publish it by value (Android epoch_ring.h:49-64).
          TelemetryPhaseEvent record =
              phase_base_record(capture, PhaseRawKind::ClassicChargeReady, hook,
                                phase_entry_caller_offset(kEntryPhaseActionDispatch, capture));
          record.entity = telemetry_make_fact(object);
          record.has_classic_before = true;
          record.classic_before = previous->classic_charge;
          record.has_classic_after = true;
          record.classic_after = object.phase_movement.progress;
          record.success = true;
          (void)publish_phase_record(record.generation, record.state_epoch, record);
          emitted = true;
        } else observationEvents().phase_ring.reject(generation, state_epoch);
      }
      if (!emitted && phase_movement_scale_hook(object, *previous, nullptr)) {
        std::uint64_t hook = 0;
        if (telemetry_anchor_value("kCanonicalPhaseDeployScaleHook", &hook)) {
          telemetry_append_phase(capture, object, 9, hook, *previous, 0, false,
                                 kEntryPhaseMovementScale);
        } else observationEvents().phase_ring.reject(generation, state_epoch);
      }
    }


    // ---- character state edge (LogicCharacter 0x11c) ---------------------
    // The Android setter is shared by all LogicCharacters; the capability is
    // scoped to allowlisted card ids on kind-5 objects, so an object outside
    // that scope is not a rejection (Android :98-103 returns without reject).
    if (!native_character && had_previous && object.object_kind == 5 && telemetry_character_card(object.card_id)) {
      if (character_state_setter_hook(object, *previous, object.character_state)) {
        std::uint64_t hook = 0, caller = 0;
        if (telemetry_anchor_value("kCanonicalCharacterStateHook", &hook) &&
            telemetry_anchor_value("kStateSetterOffset", &caller)) {
          EngineImage character_image{};
          engine_image(&character_image);
          const std::uint64_t measured_caller =
              character_state_caller_offset(character_image.located ? character_image.base + caller : 0,
                                            character_image.base);
          TelemetryCharacterEvent record;
          record.generation = generation;
          record.state_epoch = state_epoch;
          record.tick = capture.tick;
          record.hook_offset = hook;
          record.caller_offset = measured_caller;
          record.previous_state = previous->character_state;
          record.requested_state = object.character_state;
          record.committed_state = object.character_state;
          record.before = telemetry_make_fact(object);
          record.before.x = previous->x;
          record.before.y = previous->y;
          record.after = telemetry_make_fact(object);
          record.position_changed = record.before.x != record.after.x || record.before.y != record.after.y;
          (void)publish_character_state_record(record);
        } else {
          reject_character_state_record(generation, state_epoch);
        }
      } else if (object.character_state_known && previous->state_ok &&
                 !character_state_is_no_transition(object, *previous)) {
        // Android :125-127 rejects every failed exact admission inside the
        // setter callback. Android :135-139 does not reject a no-op request
        // (previous == committed after a successful admission); that case is
        // the character_state_is_no_transition() term above.
        reject_character_state_record(generation, state_epoch);
      }
    }

    // ---- special movement edge (type-0 dash position commit) --------------
    if (!native_special) {
      // CU-000534: cave 35 pre-snapshots the native entry. Consume the snapshot
      // on the next observation of the same object, whether or not that
      // observation already sees the commit: this bounds the snapshot to one
      // observation and prevents a stale pre from surviving into later moves.
      TelemetryPreviousObject pending_previous{};
      std::int32_t pending_requested_x = 0, pending_requested_y = 0;
      std::int32_t pending_target_radius = 0, pending_operation_flag = kSpecialExpectedOperationFlag;
      const bool has_pending =
          had_previous &&
          special_movement_pending_take(object.native_object_id, generation, state_epoch, &pending_previous,
                                        &pending_requested_x, &pending_requested_y, &pending_target_radius,
                                        &pending_operation_flag);
      const TelemetryPreviousObject *special_previous = has_pending ? &pending_previous : previous;
      const std::int32_t special_operation_flag =
          has_pending ? pending_operation_flag : kSpecialExpectedOperationFlag;
      const bool position_changed =
          object.x != special_previous->x || object.y != special_previous->y;
      if (had_previous && position_changed &&
          special_movement_execute_hook(object, *special_previous, special_operation_flag)) {
        std::uint64_t hook = 0, caller = 0;
        if (object.target_reference_resolved && telemetry_anchor_value("kCanonicalSpecialExecuteHook", &hook) &&
            telemetry_anchor_value("kCanonicalSpecialCaller", &caller)) {
          EngineImage special_image{};
          engine_image(&special_image);
          const std::uint64_t measured_caller =
              special_movement_caller_offset(special_image.located ? special_image.base + caller : 0,
                                             special_image.base);
          TelemetrySpecialEvent record;
          record.generation = generation;
          record.state_epoch = state_epoch;
          record.tick = capture.tick;
          record.hook_offset = hook;
          record.caller_offset = measured_caller;
          record.before = has_pending ? pending_previous.last_fact : telemetry_make_fact(object);
          record.before.x = special_previous->x;
          record.before.y = special_previous->y;
          record.after = telemetry_make_fact(object);
          (void)telemetry_find_fact(capture, object.target_reference_owner, object.target_reference_native_id,
                                    &record.target);
          record.requested_x = has_pending ? pending_requested_x : object.x;
          record.requested_y = has_pending ? pending_requested_y : object.y;
          record.target_radius = has_pending ? pending_target_radius : 0;
          record.operation_flag = special_operation_flag;
          record.cooldown_before_ms = special_previous->special_cooldown_ms;
          record.cooldown_after_ms = object.special_cooldown_ms;
          record.position_changed = true;
          (void)publish_special_movement_record(record);
        } else {
          reject_special_movement_record(generation, state_epoch);
        }
      }
    }

    // ---- action movement edge (action runtime identity/state/index) ------
    if (!native_action && had_previous && object.action_runtime.present) {
      char action_name[129] = {};
      std::snprintf(action_name, sizeof(action_name), "%s", object.action_runtime.name);
      const bool golden =
          object.action_runtime.runtime_vptr_offset == 0x189ECA0 &&
          object.action_runtime.data_vptr_offset == 0x188DAF8 &&
          std::strcmp(action_name, "GoldenKnight_Execute_Charge") == 0 &&
          object.action_runtime.data_global_id != 0 && object.action_runtime.state_known &&
          object.action_runtime.state == 1 && object.action_runtime.chain_index_known &&
          object.action_runtime.chain_index >= 0 && object.card_id == 26000074 &&
          object.target_reference_resolved && object.target_reference_native_id != object.native_object_id;
      const bool boss = object.action_runtime.data_vptr_offset == 0x1895120 &&
                        std::strcmp(action_name, "BossBandit_ability_warp") == 0 &&
                        object.action_runtime.data_global_id != 0 && object.card_id == 26000103;
      const bool elite = object.action_runtime.data_vptr_offset == 0x1895120 &&
                         (std::strcmp(action_name, "EliteArcherHero_Ability_Warp") == 0) &&
                         object.action_runtime.data_global_id != 0 &&
                         (object.card_id == 26000062 || object.card_id == 203000062);
      const bool position_changed = object.x != previous->x || object.y != previous->y;
      if (golden && (!previous->action_present || previous->action_gid != object.action_runtime.data_global_id ||
                     previous->action_chain != object.action_runtime.chain_index ||
                     previous->action_state != object.action_runtime.state)) {
        std::uint64_t hook = 0, caller = 0, data_vtable = 0, runtime_vtable = 0;
        if (telemetry_anchor_value("kCanonicalActionGoldenKnightHook", &hook) &&
            action_movement_caller_anchor(&caller) &&
            telemetry_anchor_value("kCanonicalActionGoldenKnightDataVtable", &data_vtable) &&
            telemetry_anchor_value("kCanonicalActionGoldenKnightRuntimeVtable", &runtime_vtable)) {
          TelemetryActionEvent record;
          record.generation = generation;
          record.state_epoch = state_epoch;
          record.tick = capture.tick;
          record.kind = 0;
          record.hook_offset = hook;
          record.caller_offset = caller;
          // Android 130-220 builds ActionMovementIdentity from the measured
          // runtime and copies it with copy_action_movement_identity (:212).
          TelemetryActionMovementIdentity identity;
          identity.action_data_global_id = object.action_runtime.data_global_id;
          identity.action_class_vtable_offset = data_vtable;
          identity.action_name_size = std::strlen(action_name);
          std::memcpy(identity.action_name, action_name, identity.action_name_size + 1);
          copy_action_movement_identity(identity, &record);
          record.has_runtime_class = true;
          record.runtime_class_vtable_offset = static_cast<std::int64_t>(runtime_vtable);
          record.before = telemetry_make_fact(object);
          record.before.x = previous->x;
          record.before.y = previous->y;
          record.after = telemetry_make_fact(object);
          (void)telemetry_find_fact(capture, object.target_reference_owner, object.target_reference_native_id,
                                    &record.target);
          record.chain_index = object.action_runtime.chain_index;
          record.has_chain_index = true;
          record.position_changed = position_changed;
          (void)publish_action_movement_record(record);
        } else {
          reject_action_movement_record(generation, state_epoch);
        }
      } else if ((boss || elite) && position_changed) {
        std::uint64_t hook = 0, caller = 0, data_vtable = 0;
        if (telemetry_anchor_value("kCanonicalActionWarpHook", &hook) &&
            action_movement_caller_anchor(&caller) &&
            telemetry_anchor_value("kCanonicalActionWarpDataVtable", &data_vtable)) {
          TelemetryActionEvent record;
          record.generation = generation;
          record.state_epoch = state_epoch;
          record.tick = capture.tick;
          record.kind = boss ? 1 : 2;
          record.hook_offset = hook;
          record.caller_offset = caller;
          // Android 222-300 copies the measured identity into the record (:290).
          TelemetryActionMovementIdentity identity;
          identity.action_data_global_id = object.action_runtime.data_global_id;
          identity.action_class_vtable_offset = data_vtable;
          identity.action_name_size = std::strlen(action_name);
          std::memcpy(identity.action_name, action_name, identity.action_name_size + 1);
          copy_action_movement_identity(identity, &record);
          record.before = telemetry_make_fact(object);
          record.before.x = previous->x;
          record.before.y = previous->y;
          record.after = telemetry_make_fact(object);
          record.position_changed = true;
          (void)publish_action_movement_record(record);
        } else {
          reject_action_movement_record(generation, state_epoch);
        }
      }
    }

    // ---- remaining runtime edges -----------------------------------------
    if (had_previous && remaining_exact_area_effect(object, nullptr) &&
        (!previous->object_kind_known || previous->object_kind != 3)) {
      std::uint64_t hook = 0, vtable = 0;
      if (telemetry_anchor_value("kCanonicalRemainingAreaCreateHook", &hook) &&
          telemetry_anchor_value("kCanonicalRemainingAreaRuntimeVtable", &vtable)) {
        // CU-000487/D05: the Android publish entry (remaining :647-664) is the
        // only writer; the record is complete before its marker is visible and
        // its identity is this capture's own pair.
        TelemetryRemainingEvent record =
            remaining_base_record(capture, RemainingRawKind::AreaCreate, hook);
        record.entity = telemetry_make_fact(object);
        record.object_kind = 3;
        record.runtime_vtable_offset = static_cast<std::int64_t>(vtable);
        record.committed = true;
        record.complete_context = true;
        publish_remaining_record(record);
      } else remaining_reject_current_context(generation, state_epoch, capture.tick);
    }
    // Each bound observer owns only its own native tower edge.
    if ((!native_tower_aggro || !native_tower_activation) && remaining_exact_tower_fact(object, nullptr)) {
      RemainingRawKind aggro_kind = RemainingRawKind::TowerAggroChange;
      const bool changed = !native_tower_aggro && had_previous &&
                           remaining_runtime_observe_tower_aggro_edge(object, *previous, &aggro_kind);
      if (changed) {
        // Android 1309: the observer hands the measured transition to the note
        // body, which owns both validation gates and the reject paths. The
        // type-0 attack component proof is the measured special component
        // (Android phase hook: combat_component_type_is(component, owner, 0)).
        (void)remaining_runtime_note_tower_aggro_edge(capture, object, *previous, aggro_kind,
                                                 object.special_component_ok, true);
      }
      if (!native_tower_activation && had_previous && remaining_runtime_observe_tower_activation(object, *previous)) {
        std::uint64_t hook = 0, caller = 0;
        if (telemetry_anchor_value("kCanonicalRemainingTowerActivateHook", &hook) &&
            telemetry_anchor_value("kCanonicalRemainingTowerActivateCaller", &caller)) {
          // CU-000487/D05: complete record first, then the by-value publish.
          TelemetryRemainingEvent record = remaining_base_record(
              capture, RemainingRawKind::TowerActivate, hook, caller);
          record.entity = telemetry_make_fact(object);
          record.result = true;
          record.complete_context = true;
          publish_remaining_record(record);
        } else remaining_reject_current_context(generation, state_epoch, capture.tick);
      }
    }

    previous->tick = capture.tick;
    previous->x = object.x;
    previous->y = object.y;
    previous->attack_ok = object.phase_base.valid;
    if (object.phase_base.valid) {
      previous->attack_stage = object.phase_base.stage;
      previous->deploy_remaining = object.phase_base.deploy;
    }
    previous->target_ok = object.target_reference_resolved;
    previous->target_owner = object.target_reference_owner;
    previous->target_native_id = object.target_reference_native_id;
    previous->invisible_ok = object.invisible_count_ok;
    previous->invisible_count = object.invisible_count;
    previous->state_ok = object.character_state_known;
    previous->character_state = object.character_state;
    previous->charge_ok = object.phase_movement.valid;
    previous->classic_charge = object.phase_movement.progress;
    previous->effects_ok = object.effects_valid;
    previous->effect_count = 0;
    if (object.effects_valid) {
      for (std::uint32_t effect = 0; effect < object.effects_count && effect < kObservedMaxEffects; ++effect) {
        std::uint32_t gid = 0;
        if (telemetry_effect_gid(object, effect, &gid)) previous->effect_gids[previous->effect_count++] = gid;
      }
    }
    previous->last_fact = telemetry_make_fact(object);
    previous->last_address = object.address;
    previous->last_vtable_offset =
        object.object_vptr_ok ? static_cast<std::uint64_t>(object.object_vptr_offset) : 0;
    previous->last_data_global_id = kRemainingRuntimeGlobalIdUnset;
    if (object.has_global_id && object.data_global_id > 0 && object.data_global_id <= 0x7fffffff) {
      previous->last_data_global_id = static_cast<std::int32_t>(object.data_global_id);
    }
    previous->last_area_remaining_life_ms = kRemainingRuntimeUnset;
    if (object.object_kind_known && object.object_kind == cr_remaining_runtime::kAreaEffectObjectKind &&
        object.address != 0) {
      std::uint32_t area_life = 0;
      if (read_u32(object.address + cr_remaining_runtime::kAreaEffectObjectRemainingLifeOffset, &area_life)) {
        previous->last_area_remaining_life_ms =
            area_life <= 0x7fffffffu ? static_cast<std::int32_t>(area_life) : 0;
      }
    }
    previous->last_target = {};
    if (object.target_reference_resolved) {
      (void)telemetry_find_fact(capture, object.target_reference_owner, object.target_reference_native_id,
                                &previous->last_target);
    }
    previous->special_component_ok = object.special_component_ok;
    previous->special_cooldown_ok = object.special_cooldown_ok;
    previous->special_cooldown_ms = object.special_cooldown_ms;
    previous->action_present = object.action_runtime.present;
    previous->action_runtime_vptr = object.action_runtime.runtime_vptr_offset;
    previous->action_data_vptr = object.action_runtime.data_vptr_offset;
    previous->action_gid = object.action_runtime.data_global_id;
    previous->action_state = object.action_runtime.state;
    previous->action_chain = object.action_runtime.chain_index;
    previous->action_state_known = object.action_runtime.state_known;
    previous->action_chain_known = object.action_runtime.chain_index_known;
    std::snprintf(previous->action_name, sizeof(previous->action_name), "%s", object.action_runtime.name);
    previous->object_kind_known = object.object_kind_known;
    previous->object_kind = object.object_kind;
    previous->hp_ok = object.hp_known;
    previous->hp = object.hp;
    previous->max_hp = object.max_hp;
    previous->area_expire_emitted = false;
  }
  // Resource edges are player-level, measured on the same capture boundary.
  for (int owner = 0; owner < 2; ++owner) {
    if (previousObservation().previous_elixir_ok[owner]) {
      const std::int32_t before = previousObservation().previous_elixir[owner];
      const std::int32_t after = capture.player_elixir_raw[owner];
      const std::int32_t delta = after - before;
      if (delta > 0 && delta % 10000 == 0) {
        const std::int32_t amount_argument = delta / 10000;
        // CU-000513: Android validates the exact mana source before the bridge
        // accepts the delta. The measured lane can aggregate native calls, so a
        // source that does not prove the configured amount keeps the pre-batch
        // owner-only record instead of dropping a measured edge.
        const ObjectView *fallback_source = nullptr;
        const ObjectView *validated_source = nullptr;
        bool found = false;
        for (std::uint32_t index = 0; index < capture.count; ++index) {
          const ObjectView &candidate = capture.objects[index];
          if (candidate.owner != owner) continue;
          found = true;
          if (fallback_source == nullptr) fallback_source = &candidate;
          if (validated_source == nullptr) {
            TelemetryFact candidate_fact;
            std::int32_t configured_amount = kRemainingRuntimeUnset;
            std::int32_t resource_owner = kRemainingRuntimeUnset;
            if (remaining_validate_resource_source(capture, candidate,
                                                   cr_remaining_runtime::ResourceDeltaCause::Periodic,
                                                   amount_argument, &candidate_fact, &configured_amount,
                                                   &resource_owner)) {
              validated_source = &candidate;
            }
          }
        }
        std::uint64_t hook = 0, caller = 0;
        if (found && telemetry_anchor_value("kCanonicalRemainingPeriodicHook", &hook) &&
            telemetry_anchor_value("kCanonicalRemainingPeriodicCaller", &caller)) {
          // Android 1614-1668 via the whole-delta entry (CU-000515): the
          // measured periodic edge passes the periodic caller-return identity.
          const RemainingResourceDeltaOutcome outcome =
              remaining_resource_whole_bridge(capture, validated_source, caller, amount_argument, before, after);
          if (outcome.publish) {
            publish_remaining_record(outcome.record);
          } else {
            TelemetryRemainingEvent record =
                remaining_base_record(capture, RemainingRawKind::ResourceDelta, hook, caller);
            record.source = telemetry_make_fact(*fallback_source);
            record.resource_pre = before;
            record.resource_post = after;
            record.resource_delta = delta;
            record.amount = amount_argument;
            // The aggregated fallback keeps the pre-batch wire identity: the
            // measured amount is also the configured amount on this lane.
            record.configured_amount = amount_argument;
            record.resource_owner = owner;
            record.resource_cause = "periodic";
            record.committed = true;
            record.complete_context = true;
            publish_remaining_record(record);
          }
        } else {
          remaining_reject_current_context(generation, state_epoch, capture.tick);
        }
      }
    }
    previousObservation().previous_elixir[owner] = capture.player_elixir_raw[owner];
    previousObservation().previous_elixir_ok[owner] = true;
  }
  // Areas that disappeared between the two captures are a measured expire
  // edge. The native shared-remove observer owns despawn/expire while it is
  // bound (B05/E16); these two lanes are the fallback.
  const bool remaining_native_lifecycle = remaining_native_lifecycle_bound();
  for (std::uint32_t index = 0; !remaining_native_lifecycle && index < previousObservation().previous_object_count; ++index) {
    const TelemetryPreviousObject &previous = previousObservation().previous_objects[index];
    if (!previous.used || !previous.object_kind_known || previous.object_kind != 3 ||
        previous.area_expire_emitted) continue;
    bool still_present = false;
    for (std::uint32_t current = 0; current < capture.count; ++current) {
      if (capture.objects[current].native_object_id == previous.native_object_id) {
        still_present = true;
        break;
      }
    }
    if (still_present) continue;
    previousObservation().previous_objects[index].area_expire_emitted = true;
    remaining_area_eligibility_cache_invalidate(generation, state_epoch,
                                               static_cast<std::uint32_t>(previous.native_object_id));
    std::uint64_t hook = 0, vtable = 0;
    if (telemetry_anchor_value("kCanonicalRemainingAreaExpireHook", &hook) &&
        telemetry_anchor_value("kCanonicalRemainingAreaRuntimeVtable", &vtable)) {
      // CU-000487/D05: complete record first, then the by-value publish.
      TelemetryRemainingEvent record =
          remaining_base_record(capture, RemainingRawKind::AreaExpire, hook);
      record.entity = previous.last_fact;
      record.object_kind = 3;
      record.runtime_vtable_offset = static_cast<std::int64_t>(vtable);
      // Android 1077: the AreaExpire copy inherits the despawn dataBefore id.
      record.data_before_global_id = previous.last_data_global_id;
      record.complete_context = true;
      publish_remaining_record(record);
    } else remaining_reject_current_context(generation, state_epoch, capture.tick);
  }
  // Non-area committed lifetimes: a previous object absent from this capture
  // is the measured despawn edge (Android remaining_runtime_note_confirmed_remove).
  for (std::uint32_t index = 0; !remaining_native_lifecycle && index < previousObservation().previous_object_count; ++index) {
    TelemetryPreviousObject &previous = previousObservation().previous_objects[index];
    if (!previous.used || !previous.object_kind_known || previous.object_kind == 3 || previous.area_expire_emitted) {
      continue;
    }
    bool still_present = false;
    for (std::uint32_t current = 0; current < capture.count; ++current) {
      if (capture.objects[current].native_object_id == previous.native_object_id) {
        still_present = true;
        break;
      }
    }
    if (still_present) continue;
    previous.area_expire_emitted = true;
    // Android 1212-1243: the remove bracket. This fallback opens and closes it
    // around the measured despawn edge; the absence proof in the same measured
    // vector confirms the deferred despawn.
    RemainingRemovalCapture removal;
    if (!remaining_runtime_begin_observed_remove(capture, previous, &removal)) continue;
    remaining_runtime_end_observed_remove(false);
    remaining_runtime_reconcile_pending_removals(remaining_observation_context(capture));
  }
}

// ---------------------------------------------------------------------------
// Envelope writers.
// ---------------------------------------------------------------------------
struct TelemetryRingSpec {
  const char *name;
  const char *schema;
  long long capacity;
  const char *capability_source;
  const char *capability_validation;
  bool owner_relative_visibility;
  bool split_install_flags;
  bool shared_runtime_schema;
  const char *const *anchors;
  std::uint32_t anchor_count;
  bool emitted;
  const char *note;
};

const char *const kPhaseRuntimeAnchors[] = {
    "kAttackStartReturnOffset",     "kAttackScaleReturnOffset",
    "kMovementScaleOffset",         "kMovementTickScaleReturnOffset",
    "kEffectiveMovementSpeedOffset", "kMovementDeltaOffset",
    "kTargetSetOffset",             "kBuffApplyOnlyCallOffset",
    "kBuffRemoveOnlyCallOffset",
};
const char *const kSpecialMovementAnchors[] = {
    "kExecuteOffset", "kExecuteCallerReturnOffset",
};
const char *const kActionMovementAnchors[] = {
    "kGoldenKnightHopOffset",         "kWarpPositionCommitOffset",
    "kWarpCharacterDataVtableOffset", "kDashingAttackChainRuntimeVtableOffset",
    "kDashingAttackChainDataVtableOffset",
};
const char *const kCharacterStateAnchors[] = {
    "kStateSetterOffset",
    "kChangeGameObjectDataExecuteOffset",
    "kChangeGameObjectDataVtableOffset",
    "kCharacterStateFieldOffset",
};
const char *const kVisibilityAnchors[] = {
    "kBuffAddedOffset",       "kBuffApplyOffset",     "kBuffApplyOnlyCallOffset",
    "kBuffRemoveOffset",      "kBuffRemoveOnlyCallOffset",
};
const char *const kRemainingAnchors[] = {
    "kPeriodicResourceCallOffset",     "kPeriodicResourceReturnOffset",
    "kDeathOwnerResourceCallOffset",   "kDeathOwnerResourceReturnOffset",
    "kDeathOpponentResourceCallOffset", "kDeathOpponentResourceReturnOffset",
    "kResourceWholeDeltaOffset",       "kResourceFixedDeltaOffset",
    "kAreaEffectObjectTickOffset",     "kAreaEffectObjectFactoryOffset",
};
const char *const kTowerTroopAnchors[] = {
    "kDaggerInitOffset", "kDaggerTickOffset", "kDaggerRuntimeVtableOffset", "kDaggerStaticVtableOffset",
    "kChefInitOffset", "kChefTickOffset", "kChefRuntimeVtableOffset", "kChefStaticVtableOffset",
    "kDaggerChargeCountFieldOffset", "kDaggerRechargeElapsedFieldOffset",
    "kDaggerMaxChargeFieldOffset", "kDaggerRechargeDurationFieldOffset",
    "kChefStartDelayRemainingFieldOffset", "kChefStartDelayDurationFieldOffset",
    "kChefCookingContributionFieldOffset", "kChefContributionNeededFieldOffset",
    "kChefThrowDelayRemainingFieldOffset", "kChefTargetObjectFieldOffset",
};

const TelemetryRingSpec kTelemetryRings[] = {
    {"specialMovementRuntime", "native-special-movement-runtime.v1", 1024,
     "caller-filtered-native-special-movement-hook-ring",
     "sha-build-id-prologue-abi-type0-owner-target-identity", false, false, true, kSpecialMovementAnchors,
     sizeof(kSpecialMovementAnchors) / sizeof(kSpecialMovementAnchors[0]), true,
     "observation-edge producer: the exact execute/caller anchors are static, but the entry is a split prologue; "
     "no event is emitted until a measured dash edge can be completed"},
    {"actionMovementRuntime", "native-action-movement-runtime.v1", 1024,
     "allowlisted-native-action-movement-hook-ring",
     "sha-build-id-prologue-abi-action-name-global-id-class-vtable-source-identity", false, false, true,
     kActionMovementAnchors, sizeof(kActionMovementAnchors) / sizeof(kActionMovementAnchors[0]), true,
     "observation-edge producer bound to the exact action/vtable anchors; empty until an allowlisted action edge is "
     "measured"},
    {"characterStateRuntime", "native-character-state-runtime.v1", 2048,
     "allowlisted-native-character-state-hook-ring",
     "sha-build-id-prologue-abi-kind5-card-identity-committed-state", false, false, true, kCharacterStateAnchors,
     sizeof(kCharacterStateAnchors) / sizeof(kCharacterStateAnchors[0]), true,
     "object+0x11c is read only after the object vptr proves the LogicCharacter vtable; events are measured "
     "state changes on allowlisted cards"},
    {"visibilityRuntime", "native-visibility-runtime.v1", 4096,
     "caller-filtered-native-visibility-transition-hook-ring",
     "sha-build-id-prologue-abi-type3-invisible-count-edge", true, true, false, kVisibilityAnchors,
     sizeof(kVisibilityAnchors) / sizeof(kVisibilityAnchors[0]), true,
     "edge producer: 0<->>0 invisible-count transitions between consecutive observations; the added/removed Buff "
     "global id is read from the same effect vector"},
    {"remainingRuntime", "native-remaining-runtime.v1", 4096,
     "exact-native-resource-area-tower-transform-hook-ring",
     "sha-build-id-prologue-abi-resource-fixed-point-entity-identity", true, false, false, kRemainingAnchors,
     sizeof(kRemainingAnchors) / sizeof(kRemainingAnchors[0]), true,
     "observation-edge producer bound to the exact resource/area/tower anchors; empty until a complete resource "
     "edge is measured"},
    {"phaseRuntime", "native-phase-runtime.v1", 4096,
     "caller-filtered-native-phase-hook-ring",
     "sha-build-id-prologue-abi-type0-type1-buff-consumer-snapshot", false, false, false, kPhaseRuntimeAnchors,
     sizeof(kPhaseRuntimeAnchors) / sizeof(kPhaseRuntimeAnchors[0]), true,
     "phase/step producer: objects[].phaseRuntime is decoded from the same collect() snapshot; events are measured "
     "attack/target/effect/movement/charge/deploy edges"},
    {"towerTroopRuntime", "native-tower-troop-runtime.v1", 256,
     "exact-tower-troop-action-runtime-hooks",
     "sha-build-id-four-prologues-runtime-and-static-vtables-bounded-object-identities", false, false, false,
     kTowerTroopAnchors, sizeof(kTowerTroopAnchors) / sizeof(kTowerTroopAnchors[0]), true,
     "per-object runtime decode by exact Dagger/Chef runtime vtable; all emitted values are bounded reads"},
};
constexpr std::uint32_t kTelemetryRingCount = sizeof(kTelemetryRings) / sizeof(kTelemetryRings[0]);

const char *const kTelemetryHookUnavailableReason =
    "no ios callback-slot ABI: entries are split prologues; observation/step producers are used instead";

struct TelemetryRingAudit {
  std::uint32_t located = 0;
  const char *first_missing = nullptr;
};

TelemetryRingAudit telemetry_ring_audit(const TelemetryRingSpec &spec) {
  TelemetryRingAudit audit;
  for (std::uint32_t index = 0; index < spec.anchor_count; ++index) {
    std::uint64_t value = 0;
    const char *gap = "";
    if (spec.anchors[index] != nullptr && offset_lookup(spec.anchors[index], &value, &gap)) {
      ++audit.located;
    } else if (audit.first_missing == nullptr) {
      audit.first_missing = spec.anchors[index];
    }
  }
  return audit;
}

bool telemetry_ring_installed(const TelemetryRingSpec &spec) {
  const std::ptrdiff_t index = &spec - kTelemetryRings;
  if (index < 0 || index >= static_cast<std::ptrdiff_t>(kTelemetryRingCount)) return false;
  if (index == 6) return g_tower_troop_runtime_hooks_installed.load(std::memory_order_acquire);
  return g_ring_installed[index];
}

bool telemetry_ring_attested(const TelemetryRingSpec &spec) {
  const std::ptrdiff_t index = &spec - kTelemetryRings;
  if (index < 0 || index >= static_cast<std::ptrdiff_t>(kTelemetryRingCount)) return false;
  if (index == 6) return g_tower_troop_runtime_hooks_attested.load(std::memory_order_acquire);
  return g_ring_attested[index];
}

bool telemetry_ring_hooks_installed() {
  for (const auto &ring : kTelemetryRings) {
    if (!telemetry_ring_installed(ring)) return false;
  }
  return true;
}
bool telemetry_ring_hooks_attested() {
  for (const auto &ring : kTelemetryRings) {
    if (!telemetry_ring_attested(ring)) return false;
  }
  return true;
}

void write_telemetry_capability(JsonWriter &json, const char *name, const char *status, const char *source,
                                const char *validation, const char *confidence, bool fail_closed) {
  json.begin_object(name);
  json.field("status", status);
  json.field("source", source);
  json.field("validation", validation);
  json.field("confidence", confidence);
  json.field("failClosed", fail_closed);
  json.end_object();
}

void write_telemetry_owner_relative_visibility(JsonWriter &json) {
  json.begin_object("ownerRelativeVisibility");
  const char *const names[] = {"publicByOwner", "targetableByOwner"};
  for (const char *name : names) {
    json.begin_object(name);
    json.field("status", "unavailable");
    json.field("reason", "no-exact-owner-conditioned-native-producer");
    json.end_object();
  }
  json.end_object();
}

// Android phase_runtime_telemetry.inc:956-1029. The envelope is written from
// the ring state of the same capture that produced the events; every field
// below reproduces the Android block, including the transmit window.
bool write_phase_envelope(JsonWriter &json, const TelemetryRingSpec &spec, const Capture &capture) {
  const bool installed = telemetry_ring_installed(spec);
  const bool attested = telemetry_ring_attested(spec);
  const std::uint64_t generation = static_cast<std::uint64_t>(capture.generation);
  const std::uint64_t state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  const std::int32_t observation_tick = static_cast<std::int32_t>(capture.tick);
  const bool identity = observationEvents().phase_ring.identity(generation, state_epoch);
  const std::uint64_t next = observationEvents().phase_ring.next_sequence.load(std::memory_order_acquire);
  const std::uint64_t epoch_first =
      identity ? observationEvents().phase_ring.epoch_first.load(std::memory_order_acquire) : next;
  const std::uint64_t retained_oldest =
      next > epoch_first + kPhaseRingCapacity ? next - kPhaseRingCapacity : epoch_first;
  // Android :968-973 / local_event_delta.inc:10-18. Ring 1 of the one LocalSession
  // delta; with no installed scope the helper returns the retained oldest (the
  // Android #else body), with a scope it advances generation/epoch/next once.
  const std::uint64_t transmit_from = localstate::session_event_transmit_from(
      localstate::session_event_delta_capture(), 1, generation, state_epoch, retained_oldest, next);
  const std::uint64_t overflow = identity ? observationEvents().phase_ring.overflow.load(std::memory_order_acquire) : 0;
  const std::uint64_t rejected = identity ? observationEvents().phase_ring.rejected.load(std::memory_order_acquire) : 0;
  const bool complete = installed && identity && rejected == 0;
  // Android :1006-1017 aborts the whole append (returns false) when a slot no
  // longer carries the published sequence/identity/tick. The caller turns that
  // into the original section/stage failure; no in-band ok:false is emitted.
  bool window_valid = true;
  if (identity) {
    for (std::uint64_t sequence = transmit_from; sequence < next; ++sequence) {
      TelemetryPhaseEvent probe;
      if (!telemetry_ring_read(observationEvents().phase_ring, sequence, generation, state_epoch, observation_tick, &probe)) {
        window_valid = false;
        break;
      }
    }
  }
  json.begin_object();
  json.field("ok", true);
  json.field("schema", spec.schema);
  json.field("generation", static_cast<long long>(capture.generation));
  json.field("stateEpoch", static_cast<long long>(capture.state_epoch));
  json.field("observationTick", static_cast<long long>(capture.tick));
  json.field("capacity", spec.capacity);
  json.field("hookSetAttested", attested);
  json.field("hookSetInstalled", installed);
  write_telemetry_capability(json, "capability", (installed && identity) ? kDerived : kUnavailable,
                             spec.capability_source, spec.capability_validation,
                             "high", true);
  json.field("epochFirstSequence", epoch_first);
  json.field("oldestRetainedSequence", retained_oldest);
  json.field("transmitFromSequence", transmit_from);
  json.field("nextSequence", next);
  json.field("overflowCount", overflow);
  json.field("rejectedCount", rejected);
  json.field("sequenceGapBeforeOldest", retained_oldest > epoch_first);
  json.field("complete", complete);
  json.begin_array("events");
  bool truncated_event = false;
  if (window_valid && identity) {
    for (std::uint64_t sequence = transmit_from; sequence < next; ++sequence) {
      TelemetryPhaseEvent record;
      if (!telemetry_ring_read(observationEvents().phase_ring, sequence, generation, state_epoch, observation_tick, &record) ||
          (sequence != transmit_from && !json.append(",")) ||
          !append_phase_record(json, record)) {
        truncated_event = true;
        break;
      }
    }
  }
  json.end_array();
  json.end_object();
  return window_valid && json.good() && !truncated_event;
}

void write_visibility_event(JsonWriter &json, const TelemetryVisibilityEvent &record) {
  json.element_object();
  json.field("sequence", record.sequence);
  json.field("tick", record.tick);
  json.field("kind", visibility_phase_edge_label(record.kind));
  json.field("hookOffset", record.hook_offset);
  json.field("callerOffset", record.caller_offset);
  write_telemetry_fact(json, "subject", record.subject);
  json.field("buffGlobalId", record.buff_global_id);
  json.field("invisibleCountBefore", record.before);
  json.field("invisibleCountAfter", record.after);
  json.field("scope", "native_invisibility_phase");
  json.field("completeContext", true);
  json.end_object();
}

void write_character_event(JsonWriter &json, const TelemetryCharacterEvent &record) {
  json.element_object();
  json.field("sequence", record.sequence);
  json.field("tick", record.tick);
  json.field("kind", "native_character_state_transition");
  json.field("hookOffset", record.hook_offset);
  json.field("callerOffset", record.caller_offset);
  json.field("previousState", record.previous_state);
  json.field("requestedState", record.requested_state);
  json.field("committedState", record.committed_state);
  write_telemetry_fact(json, "sourceBefore", record.before);
  write_telemetry_fact(json, "sourceAfter", record.after);
  json.field("positionChanged", record.position_changed);
  json.field("completeContext", true);
  json.end_object();
}

// Android 362-462. The installed flag records the published native add/remove
// callbacks. The observation fallback can still produce eligible records.
bool write_visibility_envelope(JsonWriter &json, const TelemetryRingSpec &spec, const Capture &capture) {
  const std::uint64_t generation = static_cast<std::uint64_t>(capture.generation);
  const std::uint64_t state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  // Android :370-373 refreshes the epoch before reading the cursor.
  visibility_refresh_epoch(generation, state_epoch);
  const bool installed = telemetry_ring_installed(spec);
  const bool attested = telemetry_ring_attested(spec);
  const bool identity = observationEvents().visibility_ring.identity(generation, state_epoch);
  const std::uint64_t next = observationEvents().visibility_ring.next_sequence.load(std::memory_order_acquire);
  // Android :374-376: a mismatched observation reports the current cursor as
  // both the epoch first and the retained boundary.
  const std::uint64_t epoch_first =
      identity ? observationEvents().visibility_ring.epoch_first.load(std::memory_order_acquire) : next;
  const std::uint64_t retained_oldest =
      next > epoch_first + kVisibilityRingCapacity ? next - kVisibilityRingCapacity : epoch_first;
  // Android :377-383 / local_event_delta.inc:10-18. Ring 2 of the one LocalSession
  // delta; the retained oldest when no capture scope is installed.
  const std::uint64_t transmit_from = localstate::session_event_transmit_from(
      localstate::session_event_delta_capture(), 2, generation, state_epoch, retained_oldest, next);
  const std::uint64_t overflow = identity ? observationEvents().visibility_ring.overflow.load(std::memory_order_acquire) : 0;
  const std::uint64_t rejected = identity ? observationEvents().visibility_ring.rejected.load(std::memory_order_acquire) : 0;
  // Android :427/:432 re-checks slot.published_sequence on both sides of the
  // slot copy and rejects any record whose sequence/generation/state_epoch/tick
  // does not match the requested observation. collect() is the only publisher
  // and this writer runs on the same serialized boundary, so the guard is a
  // structural torn-read check. A failed guard aborts the envelope (ok=false,
  // no events) instead of emitting an inconsistent record; Android returns
  // false from the append, which replaces the whole response.
  bool window_valid = true;
  if (identity) {
    for (std::uint64_t sequence = transmit_from; sequence < next && window_valid; ++sequence) {
      const std::uint32_t index = static_cast<std::uint32_t>((sequence - 1) % kVisibilityRingCapacity);
      const std::atomic<std::uint64_t> &published = observationEvents().visibility_ring.published_sequence[index];
      const TelemetryVisibilityEvent &record = observationEvents().visibility_ring.records[index];
      window_valid = published.load(std::memory_order_acquire) == sequence && record.sequence == sequence &&
                     record.generation == generation && record.state_epoch == state_epoch &&
                     record.tick <= capture.tick && published.load(std::memory_order_acquire) == sequence;
    }
  }
  const char *status = (installed && identity) ? kDerived : kUnavailable;
  json.begin_object();
  json.field("ok", true);
  json.field("schema", spec.schema);
  json.field("generation", static_cast<long long>(capture.generation));
  json.field("stateEpoch", static_cast<long long>(capture.state_epoch));
  json.field("observationTick", static_cast<long long>(capture.tick));
  json.field("capacity", spec.capacity);
  json.field("hookSetAttested", attested);
  json.field("transitionHookSetInstalled", installed);
  json.field("contextualGateHookSetInstalled", false);
  write_telemetry_capability(json, "capability", status, spec.capability_source, spec.capability_validation,
                             "high", true);
  write_telemetry_capability(json, "contextualGateCapability", kUnavailable,
                             "no-owner-conditioned-visibility-gate-producer",
                             "the v1 validator requires contextualGateCapability=unavailable", "none", true);
  write_telemetry_owner_relative_visibility(json);
  json.field("epochFirstSequence", epoch_first);
  json.field("oldestRetainedSequence", retained_oldest);
  json.field("transmitFromSequence", transmit_from);
  json.field("nextSequence", next);
  json.field("overflowCount", overflow);
  json.field("rejectedCount", rejected);
  json.field("sequenceGapBeforeOldest", retained_oldest > epoch_first);
  json.field("complete", installed && identity && rejected == 0);
  json.begin_array("events");
  if (identity && window_valid) {
    for (std::uint64_t sequence = transmit_from; sequence < next; ++sequence) {
      const TelemetryVisibilityEvent &record = observationEvents().visibility_ring.records[(sequence - 1) % kVisibilityRingCapacity];
      write_visibility_event(json, record);
    }
  }
  json.end_array();
  json.end_object();
  return window_valid && json.good();
}

bool write_character_envelope(JsonWriter &json, const TelemetryRingSpec &spec, const Capture &capture) {
  const bool installed = telemetry_ring_installed(spec);
  const bool attested = telemetry_ring_attested(spec);
  const std::uint64_t generation = static_cast<std::uint64_t>(capture.generation);
  const std::uint64_t state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  const std::int32_t observation_tick = static_cast<std::int32_t>(capture.tick);
  const TelemetryRingSnapshot state = telemetry_ring_snapshot(observationEvents().character_ring, generation, state_epoch);
  // Android event_ring_json.h:43-62 aborts the whole append when a slot no
  // longer carries the published sequence/identity/tick or a record violates
  // the reportable-transition invariants. Return false so the caller replaces
  // the response with the original section/stage failure.
  if (state.identity) {
    for (std::uint64_t sequence = state.oldest; sequence < state.next; ++sequence) {
      TelemetryCharacterEvent record;
      if (!telemetry_ring_read(observationEvents().character_ring, sequence, generation, state_epoch, observation_tick, &record) ||
          record.previous_state == record.committed_state || record.requested_state != record.committed_state ||
          !character_state_card_is_allowlisted(record.before.card_id)) {
        return false;
      }
    }
  }
  const EventRingDescriptor descriptor{spec.schema, spec.capability_source, spec.capability_validation};
  return append_epoch_ring_events(
             observationEvents().character_ring, descriptor, generation, state_epoch, capture.tick, attested, installed, json,
             [](JsonWriter &writer, const TelemetryCharacterEvent &record, bool) {
               write_character_event(writer, record);
               return writer.good();
             });
}

// CU-000406: the reference envelope reads the global tower state at write
// time (tower_troop_runtime_telemetry.inc:428-445). The owned object payload
// is frozen earlier, but these envelope facts are live here, from the same
// globals and in the same order as the reference.
void write_tower_envelope(JsonWriter &json, const TelemetryRingSpec &spec, const Capture &capture) {
  const std::uint64_t generation = towerEvents().generation.load(std::memory_order_acquire);
  const std::uint64_t state_epoch = towerEvents().state_epoch.load(std::memory_order_acquire);
  const bool identity = generation == static_cast<std::uint64_t>(capture.generation) &&
                        state_epoch == static_cast<std::uint64_t>(capture.state_epoch);
  const bool attested = g_tower_troop_runtime_hooks_attested.load(std::memory_order_acquire);
  const bool installed = g_tower_troop_runtime_hooks_installed.load(std::memory_order_acquire);
  const std::uint64_t rejected = identity
                                     ? towerEvents().rejected_count.load(std::memory_order_acquire)
                                     : 0;
  json.begin_object();
  json.field("ok", true);
  json.field("schema", spec.schema);
  json.field("generation", static_cast<long long>(capture.generation));
  json.field("stateEpoch", static_cast<long long>(capture.state_epoch));
  json.field("observationTick", static_cast<long long>(capture.tick));
  json.field("hookSetAttested", attested);
  json.field("hookSetInstalled", installed);
  json.field("rejectedCount", static_cast<long long>(rejected));
  // Fixed FirstLight v1 envelope has exactly nine keys. Snapshot inventory is
  // not a wire field, nor proof that the ObjectView payload came from the ring.
  json.field("complete", installed && identity && rejected == 0);
  json.end_object();
}

bool write_special_envelope(JsonWriter &json, const TelemetryRingSpec &spec, const Capture &capture) {
  // CU-000537: the envelope advertises installed only when the real body
  // owner (the B04 carrier) is live, not merely the recorder stub.
  const bool installed = telemetry_ring_installed(spec);
  const bool attested = telemetry_ring_attested(spec);
  const std::uint64_t generation = static_cast<std::uint64_t>(capture.generation);
  const std::uint64_t state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  // Android special_movement_runtime_telemetry.inc:146-177 delegates the whole
  // envelope to event_ring_json.h:12-62. append_epoch_ring_events is the iOS
  // mirror of that generic encoder, so the header, capability status,
  // complete=installed&&identity&&rejected==0, sequence window and
  // abort-on-slot-failure semantics are reproduced field for field. A sticky
  // writer failure becomes response-buffer-overflow at
  // probe_observe_atomic.cpp, exactly like the Android append returning false.
  const EventRingDescriptor descriptor{spec.schema, spec.capability_source, spec.capability_validation};
  const bool encoded = append_epoch_ring_events(
      observationEvents().special_ring, descriptor, generation, state_epoch, capture.tick, attested, installed, json,
      [](JsonWriter &writer, const TelemetrySpecialEvent &record, bool) {
        writer.element_object();
        writer.field("sequence", record.sequence);
        writer.field("tick", record.tick);
        writer.field("kind", "ordinary_dash_execute");
        writer.field("mode", "dash");
        writer.field("stage", "execute");
        writer.field("hookOffset", record.hook_offset);
        writer.field("callerOffset", record.caller_offset);
        write_telemetry_fact(writer, "sourceBefore", record.before);
        write_telemetry_fact(writer, "sourceAfter", record.after);
        write_telemetry_fact(writer, "target", record.target);
        writer.field("requestedX", record.requested_x);
        writer.field("requestedY", record.requested_y);
        writer.field("targetRadius", record.target_radius);
        writer.field("operationFlag", record.operation_flag);
        writer.field("cooldownBeforeMs", record.cooldown_before_ms);
        writer.field("cooldownAfterMs", record.cooldown_after_ms);
        writer.field("positionChanged", record.position_changed);
        writer.field("completeContext", true);
        return writer.end_object();
      });
  return encoded && json.good();
}

// Android action_movement_runtime_telemetry.inc:331-334 refused the whole
// append when the kind label or the measured name size is absent; the record
// gate below is that predicate over the ported record.
bool action_movement_record_reportable(const TelemetryActionEvent &record) {
  return action_movement_kind_label(static_cast<ActionMovementRawKind>(record.kind)) != nullptr &&
         record.action_name_size != 0;
}

// Android :331-355 record lambda, field for field. `actionName` is written by
// the bounded writer from the measured name (the producer NUL-terminates with
// snprintf, so size == strlen for every record the gate admits).
void write_action_event(JsonWriter &json, const TelemetryActionEvent &record) {
  const ActionMovementRawKind kind = static_cast<ActionMovementRawKind>(record.kind);
  json.element_object();
  json.field("sequence", record.sequence);
  json.field("tick", record.tick);
  json.field("kind", action_movement_kind_label(kind));
  json.field("mode", action_movement_mode_label(kind));
  json.field("stage", action_movement_stage_label(kind));
  json.field("hookOffset", record.hook_offset);
  json.field("callerOffset", record.caller_offset);
  json.field("actionDataGlobalId", record.action_data_global_id);
  json.field("actionName", record.action_name);
  json.field("actionClassVtableOffset", record.action_class_vtable_offset);
  if (record.has_runtime_class) json.field("runtimeClassVtableOffset", record.runtime_class_vtable_offset);
  else json.field("runtimeClassVtableOffset", nullptr);
  write_telemetry_fact(json, "sourceBefore", record.before);
  write_telemetry_fact(json, "sourceAfter", record.after);
  if (record.kind == 0) write_telemetry_fact(json, "target", record.target);
  else json.field("target", nullptr);
  if (record.has_chain_index) json.field("chainIndex", record.chain_index);
  else json.field("chainIndex", nullptr);
  json.field("positionChanged", record.position_changed);
  json.field("completeContext", true);
  json.end_object();
}

// Android :322-356 delegates the whole envelope to append_epoch_ring_events
// (event_ring_json.h:43-62). This port now uses the same generic encoder as
// write_character_envelope/write_special_envelope, so the header
// (event_ring_json.h:15-41), capability status = installed && identity,
// confidence "high", epochFirstSequence = state.first and
// complete = installed && identity && rejected == 0 are reproduced exactly
// instead of the former inline variants.
bool write_action_envelope(JsonWriter &json, const TelemetryRingSpec &spec, const Capture &capture) {
  const bool installed = telemetry_ring_installed(spec);
  const bool attested = telemetry_ring_attested(spec);
  const std::uint64_t generation = static_cast<std::uint64_t>(capture.generation);
  const std::uint64_t state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  const std::int32_t observation_tick = static_cast<std::int32_t>(capture.tick);
  const TelemetryRingSnapshot state = telemetry_ring_snapshot(observationEvents().action_ring, generation, state_epoch);
  // Android event_ring_json.h:54-58 aborts the whole append when a slot no
  // longer carries the published sequence/identity/tick or a record fails the
  // kind/name gate. Return false; the caller replaces the whole response.
  if (state.identity) {
    for (std::uint64_t sequence = state.oldest; sequence < state.next; ++sequence) {
      TelemetryActionEvent record;
      if (!telemetry_ring_read(observationEvents().action_ring, sequence, generation, state_epoch, observation_tick, &record) ||
          !action_movement_record_reportable(record)) {
        return false;
      }
    }
  }
  const EventRingDescriptor descriptor{spec.schema, spec.capability_source, spec.capability_validation};
  return append_epoch_ring_events(
             observationEvents().action_ring, descriptor, generation, state_epoch, capture.tick, attested, installed, json,
             [](JsonWriter &writer, const TelemetryActionEvent &record, bool) {
               write_action_event(writer, record);
               return writer.good();
             });
}

void write_remaining_event_fields(JsonWriter &json, const TelemetryRemainingEvent &record) {
  (void)append_remaining_record_json(json, record);
}

// Android 2013-2106. Same envelope contract as the phase encoder: the
// transmit window, the epoch boundary and the per-slot re-read are the
// Android body. A slot that no longer carries its published
// sequence/identity/tick aborts the whole append on Android; the streaming
// port validates the window first and reports ok=false with no events (the
// mapping already used by write_phase_envelope / write_action_envelope).
bool write_remaining_envelope_events(JsonWriter &json, const TelemetryRingSpec &spec, const Capture &capture) {
  const std::uint64_t generation = static_cast<std::uint64_t>(capture.generation);
  const std::uint64_t state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  const std::int32_t observation_tick = static_cast<std::int32_t>(capture.tick);
  // Android 2022-2031: refresh from the enclosing rich-observation identity.
  // Reconciliation uses the current native ObjectManager for that same owner.
  remaining_refresh_epoch(generation, state_epoch);
  const RemainingObservationContext observation = remaining_observation_context(capture);
  if (observation.object_manager != nullptr) {
    remaining_runtime_reconcile_pending_removals(observation);
    remaining_runtime_reconcile_tracked_lifetimes(observation);
    remaining_runtime_reconcile_pending_spawn_attaches(observation);
  }
  // Android 2032-2035. installed is the module install state (the iOS
  // analogue of g_remaining_runtime_independent_hooks_installed: attested AND
  // area-damage entry AND the four shared-provider flags); attested is the
  // fingerprint verifier result, read independently as on Android.
  const bool installed = telemetry_ring_installed(spec);
  const bool attested = g_remaining_attested;
  const bool identity = observationEvents().remaining_ring.identity(generation, state_epoch);
  const std::uint64_t next = observationEvents().remaining_ring.next_sequence.load(std::memory_order_acquire);
  const std::uint64_t epoch_first =
      identity ? observationEvents().remaining_ring.epoch_first.load(std::memory_order_acquire) : next;
  const std::uint64_t retained_oldest =
      next > epoch_first + kRemainingRingCapacity ? next - kRemainingRingCapacity : epoch_first;
  // Android 2037-2043 / local_event_delta.inc:10-18. Ring 3 of the one LocalSession
  // delta; the retained oldest when no capture scope is installed.
  const std::uint64_t transmit_from = localstate::session_event_transmit_from(
      localstate::session_event_delta_capture(), 3, generation, state_epoch, retained_oldest, next);
  const std::uint64_t overflow = identity ? observationEvents().remaining_ring.overflow.load(std::memory_order_acquire) : 0;
  const std::uint64_t rejected = identity ? observationEvents().remaining_ring.rejected.load(std::memory_order_acquire) : 0;
  const bool complete = installed && identity && rejected == 0;
  bool window_valid = true;
  if (identity) {
    for (std::uint64_t sequence = transmit_from; sequence < next; ++sequence) {
      TelemetryRemainingEvent probe;
      if (!telemetry_ring_read(observationEvents().remaining_ring, sequence, generation, state_epoch, observation_tick, &probe)) {
        window_valid = false;
        break;
      }
    }
  }
  json.begin_object();
  json.field("ok", true);
  json.field("schema", spec.schema);
  json.field("generation", static_cast<long long>(capture.generation));
  json.field("stateEpoch", static_cast<long long>(capture.state_epoch));
  json.field("observationTick", static_cast<long long>(capture.tick));
  json.field("capacity", spec.capacity);
  json.field("hookSetAttested", attested);
  json.field("hookSetInstalled", installed);
  write_telemetry_capability(json, "capability", (installed && identity) ? kDerived : kUnavailable,
                             spec.capability_source, spec.capability_validation,
                             "high", true);
  write_telemetry_owner_relative_visibility(json);
  json.field("epochFirstSequence", epoch_first);
  json.field("oldestRetainedSequence", retained_oldest);
  json.field("transmitFromSequence", transmit_from);
  json.field("nextSequence", next);
  json.field("overflowCount", overflow);
  json.field("rejectedCount", rejected);
  json.field("sequenceGapBeforeOldest", retained_oldest > epoch_first);
  json.field("complete", complete);
  json.begin_array("events");
  bool truncated_event = false;
  if (window_valid && identity) {
    for (std::uint64_t sequence = transmit_from; sequence < next; ++sequence) {
      TelemetryRemainingEvent record;
      if (!telemetry_ring_read(observationEvents().remaining_ring, sequence, generation, state_epoch, observation_tick, &record)) {
        truncated_event = true;
        break;
      }
      write_remaining_event_fields(json, record);
    }
  }
  json.end_array();
  json.end_object();
  return window_valid && !truncated_event && json.good();
}

// Exact producer names from the Android ledger rows. Each is the iOS
// observation/step equivalent of the corresponding Android ring function.
bool append_phase_runtime_events_json(JsonWriter &json, const TelemetryRingSpec &spec, const Capture &capture) {
  return write_phase_envelope(json, spec, capture);
}
bool append_special_movement_runtime_events_json(JsonWriter &json, const TelemetryRingSpec &spec,
                                                 const Capture &capture) {
  return write_special_envelope(json, spec, capture);
}
bool append_action_movement_runtime_events_json(JsonWriter &json, const TelemetryRingSpec &spec,
                                                const Capture &capture) {
  return write_action_envelope(json, spec, capture);
}
bool append_character_state_runtime_events_json(JsonWriter &json, const TelemetryRingSpec &spec,
                                                const Capture &capture) {
  return write_character_envelope(json, spec, capture);
}
bool append_visibility_runtime_events_json(JsonWriter &json, const TelemetryRingSpec &spec,
                                           const Capture &capture) {
  return write_visibility_envelope(json, spec, capture);
}
bool append_remaining_runtime_events_json(JsonWriter &json, const TelemetryRingSpec &spec,
                                          const Capture &capture) {
  return write_remaining_envelope_events(json, spec, capture);
}
bool append_tower_troop_runtime_envelope_json(JsonWriter &json, const TelemetryRingSpec &spec,
                                              const Capture &capture) {
  write_tower_envelope(json, spec, capture);
  return json.good();
}
bool write_telemetry_ring(JsonWriter &json, const TelemetryRingSpec &spec, const Capture &capture) {
  if (std::strcmp(spec.name, "phaseRuntime") == 0) {
    return append_phase_runtime_events_json(json, spec, capture);
  }
  if (std::strcmp(spec.name, "visibilityRuntime") == 0) {
    return append_visibility_runtime_events_json(json, spec, capture);
  }
  if (std::strcmp(spec.name, "characterStateRuntime") == 0) {
    return append_character_state_runtime_events_json(json, spec, capture);
  }
  if (std::strcmp(spec.name, "remainingRuntime") == 0) {
    return append_remaining_runtime_events_json(json, spec, capture);
  }
  if (std::strcmp(spec.name, "towerTroopRuntime") == 0) {
    return append_tower_troop_runtime_envelope_json(json, spec, capture);
  }
  if (std::strcmp(spec.name, "specialMovementRuntime") == 0) {
    return append_special_movement_runtime_events_json(json, spec, capture);
  }
  return append_action_movement_runtime_events_json(json, spec, capture);
}

// Android build_rich_observation_json emits the seven ring envelopes in this
// literal order (cr_replay_probe.cpp:5550-5595) and names the exact stage the
// section failed at. Any ring failure aborts the whole rich response.
bool write_runtime_telemetry_rings(JsonWriter &json, const Capture &capture, const char **stage) {
  struct RingWire { const char *name; const char *label_stage; const char *body_stage; };
  static const RingWire kOrder[] = {
      {"phaseRuntime", "phase-runtime-label", "phase-runtime"},
      {"specialMovementRuntime", "special-movement-runtime-label", "special-movement-runtime"},
      {"actionMovementRuntime", "action-movement-runtime-label", "action-movement-runtime"},
      {"characterStateRuntime", "character-state-runtime-label", "character-state-runtime"},
      {"visibilityRuntime", "visibility-runtime-label", "visibility-runtime"},
      {"remainingRuntime", "remaining-runtime-label", "remaining-runtime"},
      {"towerTroopRuntime", "tower-troop-runtime-label", "tower-troop-runtime"},
  };
  for (const RingWire &wire : kOrder) {
    if (!json.append(",\"%s\":", wire.name)) { *stage = wire.label_stage; return false; }
    bool found = false;
    for (std::uint32_t index = 0; index < kTelemetryRingCount; ++index) {
      if (std::strcmp(kTelemetryRings[index].name, wire.name) == 0) {
        found = true;
        if (!write_telemetry_ring(json, kTelemetryRings[index], capture)) { *stage = wire.body_stage; return false; }
        break;
      }
    }
    if (!found) { *stage = wire.body_stage; return false; }
  }
  return true;
}

void write_runtime_telemetry_audit(JsonWriter &json) {
  json.begin_object("runtimeTelemetry");
  json.field("hooksInstalled", telemetry_ring_hooks_installed());
  json.field("hooksAttested", telemetry_ring_hooks_attested());
  // M-3: carrier exactness is reported separately from ring honesty.
  json.field("entryCarrierInstalled",
             static_cast<long long>(g_telemetry_entry_installed.load(std::memory_order_acquire)));
  json.field("entryCarrierRows", static_cast<long long>(kTelemetryEntryRowCount));
  // B04: exact native pre/post carrier readiness.  It is reported separately
  // from the observed-edge producer bits; a failed carrier leaves the CU row
  // partial and the fallback producer active.
  json.field("b04CallCarrierInstalled", b04_native_carriers_ready());
  json.field("b04CallCarrierRows", static_cast<long long>(kB04CallRowCount));
  json.field("entryCarrierDegraded", telemetry_entry_carrier_degraded());
  json.field("reason", kTelemetryHookUnavailableReason);
  json.begin_array("rings");
  for (std::uint32_t index = 0; index < kTelemetryRingCount; ++index) {
    const TelemetryRingSpec &spec = kTelemetryRings[index];
    const TelemetryRingAudit audit = telemetry_ring_audit(spec);
    json.element_object();
    json.field("name", spec.name);
    json.field("schema", spec.schema);
    json.field("capacity", spec.capacity);
    json.field("emitted", spec.emitted);
    json.field("hookSetInstalled", telemetry_ring_installed(spec));
    json.field("hookSetAttested", telemetry_ring_attested(spec));
    json.field("anchorsLocated", static_cast<long long>(audit.located));
    json.field("anchorsTotal", static_cast<long long>(spec.anchor_count));
    json.field("firstMissingAnchor", audit.first_missing != nullptr ? audit.first_missing : nullptr);
    json.field("note", spec.note);
    json.end_object();
  }
  json.end_array();
  json.end_object();
}

void write_tower_troop_object(JsonWriter &json, const ObjectView &object, std::int64_t tick) {
  if (!object.tower_record_present || (!object.dagger_ok && !object.chef_ok) ||
      object.tower_record_tick < 0 || object.tower_record_tick > tick) {
    json.field("towerTroopRuntime", nullptr);
    return;
  }
  if (object.dagger_ok) {
    json.begin_object("towerTroopRuntime");
    json.field("schema", "native-tower-troop-runtime.v1");
    json.field("kind", "dagger_duchess");
    json.field("observedTick", object.tower_record_tick);
    json.field("chargeCount", object.dagger_charge_count);
    json.field("maxChargeCount", object.dagger_max_charge_count);
    json.field("rechargeElapsedMs", object.dagger_recharge_elapsed_ms);
    json.field("rechargeDurationMs", object.dagger_recharge_duration_ms);
    json.end_object();
    return;
  }
  if (object.chef_ok) {
    json.begin_object("towerTroopRuntime");
    json.field("schema", "native-tower-troop-runtime.v1");
    json.field("kind", "royal_chef");
    json.field("observedTick", object.tower_record_tick);
    json.field("startDelayRemainingMs", object.chef_start_delay_remaining_ms);
    json.field("startDelayDurationMs", object.chef_start_delay_duration_ms);
    json.field("cookingContribution", object.chef_cooking_contribution);
    json.field("contributionNeeded", object.chef_contribution_needed);
    // Only -1 means no throw. Preserve the original -50 targetless-release
    // sentinel and let the strict consumer reject other invalid negatives.
    if (object.chef_throw_delay_remaining_ms == kChefNoThrowDelay) json.field("throwDelayRemainingMs", nullptr);
    else json.field("throwDelayRemainingMs", object.chef_throw_delay_remaining_ms);
    // CU-000405: the original body serializes the target from
    // target_native_object_id != 0 alone. Do not add a throw-delay condition;
    // an inconsistent restored (throw<0, target!=0) record must surface as
    // output instead of being rewritten to null here.
    if (object.chef_target_known)
      json.field("targetNativeObjectId", object.chef_target_native_object_id);
    else json.field("targetNativeObjectId", nullptr);
    json.end_object();
  }
}

void append_tower_troop_runtime_object_json(JsonWriter &json, const ObjectView &object, std::int64_t tick) {
  write_tower_troop_object(json, object, tick);
}

// ---------------------------------------------------------------------------
// Producer binding. This is the install point: the static anchors are measured
// in the generated table, and each ring is bound to the observation producer
// above. The entry trampoline is intentionally NOT installed (see header).
// ---------------------------------------------------------------------------
}  // namespace

namespace {

bool telemetry_ring_anchors_located(std::uint32_t index) {
  if (index >= kTelemetryRingCount) return false;
  const TelemetryRingSpec &spec = kTelemetryRings[index];
  const TelemetryRingAudit audit = telemetry_ring_audit(spec);
  return spec.anchor_count > 0 && audit.located == spec.anchor_count;
}

bool telemetry_bind_ring(std::uint32_t index) {
  if (index >= kTelemetryRingCount) return false;
  const bool bound = telemetry_ring_anchors_located(index);
  g_ring_installed[index] = bound;
  g_ring_attested[index] = bound;
  return bound;
}

// The anchor and fingerprint audit attests the image. The installed state
// also requires B04's successful publication of its native pre/post pairs.
bool install_special_movement_runtime_hook() {
  const bool attested = telemetry_ring_anchors_located(0) && verify_special_movement_hook_fingerprint();
  const bool installed = attested && b04_native_carriers_ready() && install_special_movement_runtime_hook_leg();
  g_special_runtime_hook_installed.store(installed, std::memory_order_release);
  g_ring_attested[0] = attested;
  g_ring_installed[0] = installed;
  return installed;
}
bool install_action_movement_runtime_hooks() {
  const bool attested = telemetry_ring_anchors_located(1) && verify_action_movement_hook_fingerprints();
  const bool installed = install_action_movement_runtime_hook_leg(attested && b04_native_carriers_ready());
  g_ring_attested[1] = attested;
  g_ring_installed[1] = installed;
  return installed;
}
bool install_character_state_runtime_hook() {
  const bool attested = telemetry_ring_anchors_located(2) && verify_character_state_hook_fingerprint();
  const bool installed = attested && b04_native_carriers_ready() && install_character_state_runtime_hook_leg();
  g_ring_attested[2] = attested;
  g_ring_installed[2] = installed;
  return installed;
}
bool install_visibility_runtime_hooks() {
  const bool bound = telemetry_ring_anchors_located(3);
  g_visibility_observation_bound.store(bound, std::memory_order_release);
  // The reference consumes the individual phase Buff-add result, leaving the
  // visibility dependency intact when only another phase site fails.
  const bool shared_add_installed = g_ring_attested[5] && b04_native_carriers_ready() &&
                                    phase_recorder_sites_installed(1, 1);
  const bool installed = install_visibility_runtime_hooks(shared_add_installed, bound);
  const bool attested = g_visibility_runtime_hooks_attested.load(std::memory_order_acquire);
  g_ring_attested[3] = attested;
  g_ring_installed[3] = installed;
  return installed;
}
bool install_remaining_runtime_hooks() {
  const bool bound = telemetry_bind_ring(4);
  // Android 2267-2272: attestation is the precondition for every remaining
  // install. A false result returns before any entry slot is armed and before
  // any observer is bound, so the native entries keep their original path and
  // the observation lane stays the only producer.
  g_remaining_attested = verify_remaining_runtime_hook_fingerprints();
  if (!g_remaining_attested) {
    g_remaining_area_damage_hook_installed = false;
    remaining_bind_lifecycle_providers(false);
    remaining_bind_native_phase_observers(false);
    mark_remaining_runtime_shared_hooks_bound(false, false, false, false);
    remaining_refresh_installed_state();
    g_ring_installed[4] = false;
    g_ring_attested[4] = false;
    return false;
  }
  // Android 2279-2319 order: the independent hook set first (the five granted
  // B05 full-entry carriers plus the four combat-owned remaining bodies, with
  // the ten T3 entry+4 recorders as coexistence stamps), then the eligibility
  // body last, exactly like the original ``installed &= ...`` block.
  const bool entry_carriers = install_remaining_entry_carriers();
  const bool remaining_sites = remaining_recorder_sites_installed(0, 9);
  g_remaining_area_damage_hook_installed = install_remaining_area_damage_eligible_hook();
  const bool physical = g_remaining_attested && g_remaining_area_damage_hook_installed &&
                        entry_carriers && remaining_sites;
  // C19-B D-3.4/D-8.4: the four flags are provider-derived. The provider
  // contract used here is the installed set (combat physical carriers, phase
  // startup install); it is stable across matches and is not the per-match
  // owned-load commit (eta_provider_state).
  EtaProviderState combat{};
  bool phase_attested = false, phase_installed = false;
  const bool combat_read = eta_carrier_provider_state(&combat);
  const bool phase_read = phase_provider_state(&phase_attested, &phase_installed);
  const bool combat_ok = combat_read && probe_provider_ready(combat.attested, combat.installed);
  const bool phase_ok = phase_read && probe_provider_ready(phase_attested, phase_installed);
  const RemainingProviderBinding binding =
      probe_remaining_provider_binding(physical, combat_ok, phase_ok);
  // Android 2320-2332: bind the six observers first, then publish the
  // installed aggregate from the provider flags.
  remaining_bind_lifecycle_providers(bound && physical);
  remaining_bind_native_phase_observers(bound && physical);
  mark_remaining_runtime_shared_hooks_bound(binding.area_lifecycle, binding.tower_aggro,
                                            binding.tower_activation, binding.lifetime);
  remaining_refresh_installed_state();
  // Both bits follow the refreshed aggregate and must stay after
  // telemetry_bind_ring(4), which writes them from the anchor audit only.
  g_ring_installed[4] = g_remaining_installed_state;
  g_ring_attested[4] = g_remaining_attested;
  // D-3.5: the return describes the physical install only; provider readiness
  // lives in g_remaining_installed_state and the ring-4 bits.
  return bound && physical;
}
bool install_phase_runtime_hooks() {
  // CU-000389/390: the action-dispatch and other phase entries require both
  // their build-time chains and their published runtime callbacks.
  const bool attested = telemetry_ring_anchors_located(5) && verify_phase_runtime_hook_fingerprints();
  const bool installed = attested && b04_native_carriers_ready() && install_phase_runtime_hooks_leg();
  g_ring_attested[5] = attested;
  g_ring_installed[5] = installed;
  return installed;
}
bool install_tower_troop_runtime_hooks() {
  return telemetry_bind_ring(6) && install_tower_troop_runtime_installer_leg();
}

// Android begin_runtime_telemetry_epoch:4695-4700: the five sibling ring
// begins that run between end_combat_event_epoch and begin_combat_event_epoch
// live in this TU, so this owner registers the ordered begin exactly once
// (install_runtime_telemetry_hooks) for the combat half to call at the load
// and resident-reset boundaries.
void begin_runtime_telemetry_siblings(std::uint64_t generation, std::uint64_t state_epoch) {
  begin_phase_runtime_epoch(generation, state_epoch);
  begin_special_movement_runtime_epoch(generation, state_epoch);
  begin_action_movement_runtime_epoch(generation, state_epoch);
  begin_character_state_runtime_epoch(generation, state_epoch);
  begin_tower_troop_runtime_epoch(generation, state_epoch);
}

}  // namespace

bool install_runtime_telemetry_hooks(char *reason, std::size_t capacity) {
  std::uint32_t located_total = 0, declared_total = 0;
  char first_gap[64] = {};
  // CU-000114/E02: the sibling-ring begin is registered exactly once by the
  // owner of those rings. Unset stays the previous fail-closed order.
  eta_set_runtime_telemetry_sibling_begin(&begin_runtime_telemetry_siblings);
  for (std::uint32_t index = 0; index < kTelemetryRingCount; ++index) {
    const TelemetryRingSpec &spec = kTelemetryRings[index];
    const TelemetryRingAudit audit = telemetry_ring_audit(spec);
    located_total += audit.located;
    declared_total += spec.anchor_count;
    if (first_gap[0] == '\0' && audit.first_missing != nullptr) {
      std::snprintf(first_gap, sizeof(first_gap), "%s", audit.first_missing);
    }
  }
  (void)install_telemetry_entry_carrier();
  // B04 replaces the published observation-entry adapters. Finalize phase
  // before visibility and remaining consume its installation state.
  (void)install_b04_call_carriers();
  const bool phase = install_phase_runtime_hooks();
  const bool special = install_special_movement_runtime_hook();
  const bool action = install_action_movement_runtime_hooks();
  const bool character = install_character_state_runtime_hook();
  const bool visibility = install_visibility_runtime_hooks();
  const bool remaining = install_remaining_runtime_hooks();
  const bool tower = install_tower_troop_runtime_hooks();
  // M-3: the entry carrier is an exactness layer over the measured edges, not
  // a ring producer.  A single missing row (installed < 15) leaves that row's
  // slot zero and degrades exactness, but it MUST NOT turn every unrelated
  // honest ring dishonest.  It stays out of the cluster AND and is reported
  // through its own degraded flag (telemetry_entry_carrier_degraded()).
  // Bootstrap reports whether the entries were installed or staged. The wire
  // summary reads the actual provider/epoch-dependent installation state.
  const bool staged = special && action && character && visibility && remaining && phase && tower;
  if (reason != nullptr && capacity > 0) {
    const std::uint32_t entry_installed =
        g_telemetry_entry_installed.load(std::memory_order_acquire);
    std::snprintf(reason, capacity,
                  "%s (%u/%u ios anchors located; entry-carrier %u/%u%s%s%s)",
                  kTelemetryHookUnavailableReason, located_total, declared_total,
                  entry_installed, static_cast<std::uint32_t>(kTelemetryEntryRowCount),
                  entry_installed == kTelemetryEntryRowCount ? "" : " degraded",
                  first_gap[0] != '\0' ? "; first missing " : "", first_gap);
  }
  return staged;
}

namespace {

// The self-check gate reads the SAME state the writer reads.
bool runtime_telemetry_rings_honest(char *detail, std::size_t detail_size) {
  const bool installed = telemetry_ring_hooks_installed();
  const bool attested = telemetry_ring_hooks_attested();
  std::uint32_t emitted = 0;
  for (std::uint32_t index = 0; index < kTelemetryRingCount; ++index) {
    if (kTelemetryRings[index].emitted) ++emitted;
  }
  const bool pass = installed && attested && emitted == kTelemetryRingCount &&
                    observationEvents().phase_ring.next_sequence >= observationEvents().phase_ring.oldest_retained &&
                    observationEvents().visibility_ring.next_sequence >= observationEvents().visibility_ring.oldest_retained &&
                    observationEvents().character_ring.next_sequence >= observationEvents().character_ring.oldest_retained &&
                    observationEvents().special_ring.next_sequence >= observationEvents().special_ring.oldest_retained &&
                    observationEvents().action_ring.next_sequence >= observationEvents().action_ring.oldest_retained &&
                    observationEvents().remaining_ring.next_sequence >= observationEvents().remaining_ring.oldest_retained;
  // M-3: carrier state is reported here but never gates this check; an
  // unrelated ring stays honest when the carrier is degraded.
  std::snprintf(detail, detail_size,
                "%u rings with observation producers, installed=%d attested=%d, entry-carrier=%u/%u%s",
                emitted, installed ? 1 : 0, attested ? 1 : 0,
                g_telemetry_entry_installed.load(std::memory_order_acquire),
                static_cast<std::uint32_t>(kTelemetryEntryRowCount),
                telemetry_entry_carrier_degraded() ? " degraded" : "");
  return pass;
}
