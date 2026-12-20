// Includes code adapted from FL Royale and FirstLight CR (Apache-2.0).
// Modified for the FL Royale iOS port.

// B04 exact native pre/post call carrier (original CU-000358..CU-000390,
// CU-000409..CU-000451, CU-000529..CU-000537, CU-000559..CU-000561,
// CU-000628).
//
// Android installs inline hooks and runs the original inside each hook body:
//   pre context -> g_original_*() -> post context -> validate -> publish.
// iOS cannot write __TEXT at runtime, so the same order is installed at build
// time: entry+4 branches into a cave, the cave calls the row pre adapter, sets
// x30 to the B04 post cave, replays the displaced instruction and continues at
// entry+8.  The function's own `ret` then reaches the post cave, which calls
// the post adapter and returns to the original caller.  The engine body itself
// is the ported C code in this tree; the IPA only carries the branch.
//
// One-shot prestate is thread-local and LIFO per row: pre pushes, post pops the
// same call on the same thread.  The pair carries the combat generation/epoch
// and is dropped by the ring identity gate after an epoch switch.  Recursive
// calls of the same row are therefore paired correctly, and a missing post
// never reuses an older pre.
//
// Included inside probe_observe_telemetry.inc's anonymous namespace after all
// family .inc files and after probe_telemetry_entry_carrier_runtime.inc.

enum B04CallRow : std::uint32_t {
  kB04ActionDispatch = 0,
  kB04AttackExecute = 1,
  kB04TargetSet = 2,
  kB04BuffAdded = 3,
  kB04MovementScale = 4,
  kB04EffectiveSpeed = 5,
  kB04MovementDelta = 6,
  kB04BuffRemove = 7,
  kB04GoldenKnight = 8,
  kB04WarpPosition = 9,
  kB04StateSetter = 10,
  kB04AttackScale = 11,
  kB04SpecialExecute = 12,
  // Android 1545-1573: the ActionWait update bracket is its own row.  It
  // publishes no record; it owns the TLS frame the action-dispatch observer
  // reads, so it must run in the same native call chain.
  kB04ActionWaitUpdate = 13,
  kB04CallRowCount = 14,
};

// Android pairs one prestate per native call on the calling thread's stack
// and has no fixed depth cap.  iOS uses a per-row growable TLS LIFO (std::
// vector): every instrumented call pushes exactly one frame and its post
// pops the same frame, so no fixed constant decides whether a call is
// observed.  The trampoline still only rewrites x30 when the pre adapter
// pushed and the post slot is installed.
//
// kB04CallDepth documents the historical capacity only; it is not a bound.
constexpr std::uint32_t kB04CallDepth = 16;
constexpr std::uint64_t kB04SlotBaseOffset = 0x01609B80;
constexpr std::uint64_t kB04PostSlotStride = 0x08;
constexpr std::uint64_t kB04LastLrBaseOffset = kB04SlotBaseOffset + 0x80;
constexpr std::uint64_t kB04AttackScalePreSlotOffset = kB04SlotBaseOffset + 0x100;
constexpr std::uint64_t kB04SpecialPreSlotOffset = kB04SlotBaseOffset + 0x108;
constexpr std::uint64_t kB04ActionWaitPreSlotOffset = kB04SlotBaseOffset + 0x110;
constexpr std::uint64_t kB04CaveBaseOffset = 0x01368E80;
constexpr std::uint64_t kB04CaveBytes = 0x1180;
constexpr std::uint64_t kB04StampOffset = kB04CaveBaseOffset + kB04CaveBytes - 0x80;
// B04 cave layout: post caves 0..13 at +0x000..0x700, attack-scale pre
// +0x700..0x800, ActionWait pre +0x800..0x900, stamp at +0x1100.
constexpr std::uint64_t kB04AttackScalePreCaveOffset = kB04CaveBaseOffset + 0x700;
constexpr std::uint64_t kB04ActionWaitPreCaveOffset = kB04CaveBaseOffset + 0x800;
constexpr std::uint32_t kB04PostFirstWord = 0xD10083FFu;  // sub sp, sp, #0x20
constexpr std::uint32_t kB04PostLastWord = 0xD61F0200u;   // br x16 (last-lr fallback)
constexpr std::uint32_t kB04PreFirstWord = 0xD0001510u;   // adrp x16, <slot page>
constexpr std::uint32_t kB04SpecialEntryOffset = 0x00649e50;
constexpr std::uint32_t kB04SpecialStubWord = 0x143473cbu;
constexpr std::uint32_t kB04AttackScaleEntryOffset = 0x00645684;
constexpr std::uint32_t kB04AttackScaleStubWord = 0x143483beu;
constexpr std::uint32_t kB04ActionWaitEntryOffset = 0x00642d1c;
constexpr std::uint32_t kB04ActionWaitRecorderCaveOffset = 0x01366c80;
constexpr std::uint32_t kB04AttackScaleRecorderCaveOffset = 0x01366580;
constexpr std::uint32_t kB04SpecialRecorderCaveOffset = 0x01366d80;
constexpr std::uint32_t kB04SpecialBodyCaveOffset = 0x01367180;

struct B04PostReturn {
  std::uint64_t result;
  std::uint64_t lr;
};

struct B04CallContext {
  bool used = false;
  bool prepared = false;
  bool epoch_exact = false;
  // Android's after-original branch runs one of three outcomes: publish,
  // reject, or (gate not matched) leave the call alone.  `accepted` is the
  // exact verdict; `prepared` means the row passed its pre-gate and the post
  // body must run (publish or reject).
  bool accepted = false;
  bool visibility_prepared = false;
  bool pushed = false;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int32_t tick = -1;
  // Original context.object_manager captured by current_combat_capture_context.
  // It is never the global manager store: the entity capture and the committed
  // check stay on the same context the original hook body read.
  std::uint64_t object_manager = 0;
  std::uint64_t game_manager = 0;
  std::uint64_t lr = 0;
  std::uint64_t a[5] = {};

  // Row-specific pre state.  Pointers are read under the native ABI at entry
  // and are only dereferenced while the same call is still on the stack.
  std::uint64_t object = 0;
  std::uint64_t target = 0;
  std::uint64_t action_runtime = 0;
  std::uint64_t action_data = 0;
  std::uint64_t source = 0;
  std::int32_t chain_index = -1;
  std::int32_t state_before = -1;
  std::int32_t timeline_before = 0;
  std::int32_t charge_before = 0;
  std::int32_t cooldown_before = -1;
  std::int32_t requested_state = 0;
  std::int32_t previous_state = -1;
  std::int32_t operation_flag = 0;
  std::uint32_t buff_global_id = 0;
  std::int32_t buff_remaining_ms = (-2147483647 - 1);
  std::int32_t buff_speed_multiplier = (-2147483647 - 1);
  std::int32_t buff_hit_speed_multiplier = (-2147483647 - 1);
  bool boss = false;
  bool have_target = false;
  bool have_source = false;
  bool have_buff = false;
  TelemetryFact source_fact = {};
  TelemetryFact target_fact = {};
  VisibilityMutationContext visibility = {};
  TelemetryActionMovementIdentity action_identity = {};
};

// Android pairs one prestate with each native call on the calling thread's
// stack and has no fixed depth cap.  The iOS carrier keeps the same one-shot
// LIFO per row in a growable thread-local vector, so an unusually deep native
// chain is still observed once per call instead of silently falling back to
// stock at an arbitrary constant.
thread_local std::vector<B04CallContext> g_b04_call_context[kB04CallRowCount];
std::atomic<bool> g_b04_native_carriers_installed{false};

std::uint64_t b04_image_base() {
  EngineImage image{};
  engine_image(&image);
  return image.located ? image.base : 0;
}

// Row -> the ported family helper that owns the Android caller arithmetic
// (CU-000359/413/425/443/529).  No second copy of the subtraction lives here.
std::uint64_t b04_family_caller(std::uint32_t row, std::uint64_t lr) {
  const void *const address = reinterpret_cast<const void *>(lr);
  const std::uint64_t base = b04_image_base();
  switch (row) {
    case kB04ActionDispatch:
    case kB04AttackExecute:
    case kB04TargetSet:
    case kB04BuffAdded:
    case kB04MovementScale:
    case kB04EffectiveSpeed:
    case kB04MovementDelta:
    case kB04AttackScale:
      return phase_caller_offset(address, base);
    case kB04BuffRemove:
      return visibility_caller_offset(lr, base);
    case kB04GoldenKnight:
    case kB04WarpPosition:
      return action_movement_caller_offset(address, base);
    case kB04StateSetter:
      return character_state_caller_offset(lr, base);
    case kB04SpecialExecute:
      return special_movement_caller_offset(lr, base);
    default:
      return 0;
  }
}

std::uint64_t b04_anchor(const char *name) {
  std::uint64_t value = 0;
  return name != nullptr && telemetry_anchor_value(name, &value) ? value : 0;
}

bool b04_epoch(CombatTelemetryEpoch *out, bool *exact = nullptr) {
  if (out == nullptr) return false;
  if (telemetry_combat_epoch_snapshot(out) && out->generation != 0 && out->state_epoch != 0) {
    if (exact != nullptr) *exact = true;
    return true;
  }
  if (exact != nullptr) *exact = false;
  // Pre-load/boundary fallback: the observation pair is the only identity
  // before the combat bridge arms.  Records still go through the ring gate.
  out->generation = previousObservation().previous_generation.load(std::memory_order_acquire);
  out->state_epoch = previousObservation().previous_state_epoch.load(std::memory_order_acquire);
  out->tick = -1;
  out->object_manager = nullptr;
  out->game_manager = nullptr;
  return out->generation != 0 && out->state_epoch != 0;
}

// Rows whose original body calls current_combat_capture_context() AFTER the
// original (phase target/action/scale/delta and visibility commit) must use
// the post context; a missing context is the original early return, not a
// reason to publish under the pre epoch.
bool b04_post_epoch(CombatTelemetryEpoch *out) {
  if (out == nullptr) return false;
  CombatTelemetryEpoch fresh{};
  if (!telemetry_combat_epoch_snapshot(&fresh) || fresh.generation == 0 || fresh.state_epoch == 0) return false;
  *out = fresh;
  return true;
}

// Android capture_combat_entity (combat_event_telemetry.inc:723-761) over the
// exact context.object_manager: ObjectManager membership, native-id uniqueness,
// bounded identity fields and the type-3 visibility fact.  A readable object
// outside the vector, or a duplicated native id, is not a validated fact.
bool b04_make_fact(std::uint64_t object, std::uint64_t object_manager, TelemetryFact *out) {
  if (out == nullptr || object == 0) return false;
  CombatEntityCapture capture{};
  if (!telemetry_capture_combat_entity(reinterpret_cast<const void *>(object),
                                       reinterpret_cast<void *>(object_manager), &capture) ||
      !capture.validated || !capture.present) {
    return false;
  }
  *out = TelemetryFact{};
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
  return true;
}

// The native reader returns ActionMovementIdentity, while the ported family
// helper owns the name predicate over TelemetryActionMovementIdentity.  Only
// action_name is consulted, so a name view keeps one comparison authority
// (CU-000432) without duplicating the strcmp body.
bool b04_action_name_is(const ActionMovementIdentity &identity, const char *expected) {
  TelemetryActionMovementIdentity view{};
  std::memcpy(view.action_name, identity.action_name, sizeof(view.action_name));
  return action_movement_name_is(view, expected);
}

std::uint64_t b04_phase_hook(PhaseRawKind kind) {
  switch (kind) {
    case PhaseRawKind::AttackStart: return b04_anchor("kCanonicalPhaseAttackStartHook");
    case PhaseRawKind::AttackRelease: return b04_anchor("kCanonicalPhaseAttackReleaseHook");
    case PhaseRawKind::EffectApply: return b04_anchor("kCanonicalPhaseEffectApplyHook");
    case PhaseRawKind::AttackScale: return b04_anchor("kCanonicalPhaseAttackScaleHook");
    case PhaseRawKind::MovementScale: return b04_anchor("kCanonicalPhaseMovementScaleHook");
    case PhaseRawKind::EffectiveMovementSpeed: return b04_anchor("kCanonicalPhaseEffectiveSpeedHook");
    case PhaseRawKind::MovementDelta: return b04_anchor("kCanonicalPhaseMovementDeltaHook");
    case PhaseRawKind::TargetReset: return b04_anchor("kCanonicalPhaseTargetResetHook");
    case PhaseRawKind::ClassicChargeReady: return b04_anchor("kCanonicalPhaseClassicChargeHook");
    case PhaseRawKind::DeployScale: return b04_anchor("kCanonicalPhaseDeployScaleHook");
  }
  return 0;
}

TelemetryPhaseEvent b04_phase_record(const CombatTelemetryEpoch &epoch, PhaseRawKind kind,
                                     std::uint64_t caller_offset) {
  TelemetryPhaseEvent record;
  record.generation = epoch.generation;
  record.state_epoch = epoch.state_epoch;
  record.tick = epoch.tick;
  record.kind = static_cast<std::int32_t>(kind);
  record.hook_offset = b04_phase_hook(kind);
  record.caller_offset = caller_offset;
  return record;
}

void b04_publish_phase(const TelemetryPhaseEvent &record) {
  (void)publish_phase_record(record.generation, record.state_epoch, record);
}

void b04_write_last_lr(std::uint32_t row, std::uint64_t lr) {
  if (row >= kB04CallRowCount) return;
  const std::uint64_t base = b04_image_base();
  if (base == 0) return;
  const std::uint64_t address = base + kB04LastLrBaseOffset + row * sizeof(std::uint64_t);
  bool mapped = false, writable = false;
  if (!address_region_facts(address, &mapped, nullptr, &writable, nullptr) || !mapped || !writable) return;
  __atomic_store_n(reinterpret_cast<std::uint64_t *>(address), lr, __ATOMIC_RELEASE);
}

std::uint64_t b04_read_last_lr(std::uint32_t row) {
  if (row >= kB04CallRowCount) return 0;
  const std::uint64_t base = b04_image_base();
  if (base == 0) return 0;
  const std::uint64_t address = base + kB04LastLrBaseOffset + row * sizeof(std::uint64_t);
  bool mapped = false, readable = false;
  if (!address_region_facts(address, &mapped, &readable, nullptr, nullptr) || !mapped || !readable) return 0;
  return __atomic_load_n(reinterpret_cast<const std::uint64_t *>(address), __ATOMIC_ACQUIRE);
}

// Android visibility_runtime_telemetry.inc:299-349 at the native site.  The
// commit re-captures the subject AFTER the original, requires the current
// visibility count to equal the finish count, then applies the original
// committed/reject split.  The B04 pre subject is not promoted to the record;
// only the fresh capture is.
void b04_visibility_commit_native(const CombatTelemetryEpoch &epoch, bool prepared,
                                  const VisibilityMutationContext &before, std::uint64_t caller_offset) {
  if (!g_visibility_runtime_transition_hooks_installed.load(std::memory_order_acquire)) return;
  if (!prepared || caller_offset == 0 || caller_offset != visibility_expected_caller_offset(before.kind)) {
    visibility_reject_capture(epoch.generation, epoch.state_epoch);
    return;
  }
  VisibilityTransitionFact fact;
  if (!visibility_finish_buff_transition(before, &fact) || !fact.validated) {
    visibility_reject_capture(epoch.generation, epoch.state_epoch);
    return;
  }
  if (fact.edge == 0) return;
  // Android 328-329: capture_combat_entity(fact.subject, context.object_manager,
  // &record.subject).  The fact is NOT promoted from the pre struct: membership,
  // native-id uniqueness and the visibility count are read from the same
  // ObjectManager context after the original.
  TelemetryFact subject;
  const bool subject_read =
      b04_make_fact(before.subject, reinterpret_cast<std::uint64_t>(epoch.object_manager), &subject);
  if (!subject_read || !subject.validated || !subject.present || !subject.visibility_validated ||
      subject.invisible_count != fact.invisible_count_after) {
    bool vector_valid = false;
    const bool committed = telemetry_combat_object_is_committed_in_manager(
        reinterpret_cast<const void *>(before.subject), epoch.object_manager, &vector_valid);
    // Android 334-343: a readable vector proving absence is not a reject;
    // every committed mismatch stays fail-closed.
    if (vector_valid && !committed) return;
    visibility_reject_capture(epoch.generation, epoch.state_epoch);
    return;
  }
  TelemetryVisibilityEvent record;
  record.generation = epoch.generation;
  record.state_epoch = epoch.state_epoch;
  record.tick = epoch.tick;
  record.kind = fact.edge;
  record.hook_offset = fact.hook_offset;
  record.caller_offset = caller_offset;
  record.subject = subject;
  record.buff_global_id = fact.buff_global_id;
  record.before = fact.invisible_count_before;
  record.after = fact.invisible_count_after;
  publish_visibility_runtime_record(record);
}

// --- visibility native commit ---------------------------------
// Android visibility_runtime_telemetry.inc:351-358 calls
// visibility_prepare_buff_transition at the native entry, the original body,
// then visibility_commit_buff_transition.  The B04 post body calls that SAME
// verified commit function (probe_visibility_runtime_telemetry_runtime.inc),
// which re-captures the subject after the original, requires the exact
// post count and the original reject/return split.  No parallel commit body
// is kept here.

// --- row pre adapters -------------------------------------------------------
// Every adapter receives x0..x4 and the original x30 (sixth argument) and
// returns 1 when it pushed a prestate. The body-cave trampoline tests the
// return value before it rewrites x30 to the post cave; 0 leaves the original
// return address intact and continues on the stock path, so an over-deep call
// never enters a post cave and can never pop another call's slot.
using B04PreAdapter = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t,
                                        std::uint64_t, std::uint64_t);

void b04_pre_row(std::uint32_t row, const std::uint64_t *args, std::uint64_t lr);

bool b04_row_ready(std::uint32_t row) {
  if (!g_b04_native_carriers_installed.load(std::memory_order_acquire)) return false;
  switch (row) {
    case kB04ActionDispatch:
    case kB04AttackExecute:
    case kB04TargetSet:
    case kB04MovementScale:
    case kB04EffectiveSpeed:
    case kB04MovementDelta:
    case kB04AttackScale:
      return g_ring_installed[5];
    case kB04BuffAdded:
      return g_ring_installed[5] || g_ring_installed[3];
    case kB04BuffRemove:
      return g_ring_installed[3];
    case kB04GoldenKnight:
    case kB04WarpPosition:
      return g_ring_installed[1];
    case kB04StateSetter:
      return g_ring_installed[2];
    case kB04SpecialExecute:
      return g_ring_installed[0];
    case kB04ActionWaitUpdate:
      // Remaining owns this bracket and consumes it through its own gates.
      return true;
    default:
      return false;
  }
}

std::uint64_t b04_pre_common(std::uint32_t row, const std::uint64_t *args, std::uint64_t lr) {
  // Returning zero leaves the stock return address intact and creates no
  // pre/post frame for callbacks whose producer did not pass installation.
  if (!b04_row_ready(row)) return 0;
  std::vector<B04CallContext> &stack = g_b04_call_context[row];
  stack.emplace_back();
  B04CallContext &context = stack.back();
  context.used = true;
  for (std::uint32_t index = 0; index < 5; ++index) context.a[index] = args[index];
  context.lr = lr;
  CombatTelemetryEpoch epoch{};
  bool epoch_exact = false;
  if (!b04_epoch(&epoch, &epoch_exact)) {
    // Keep the LIFO slot so post can pop it and return the original lr.
    context.epoch_exact = false;
    return 1;
  }
  context.epoch_exact = epoch_exact;
  context.generation = epoch.generation;
  context.state_epoch = epoch.state_epoch;
  context.tick = epoch.tick;
  context.object_manager = reinterpret_cast<std::uint64_t>(epoch.object_manager);
  context.game_manager = reinterpret_cast<std::uint64_t>(epoch.game_manager);
  b04_write_last_lr(row, lr);
  return 1;
}

#define B04_PRE_ADAPTER(name, row_value)                                                     \
  std::uint64_t name(std::uint64_t a0, std::uint64_t a1, std::uint64_t a2, std::uint64_t a3,  \
                     std::uint64_t a4, std::uint64_t lr) {                                    \
    const std::uint64_t args[5] = {a0, a1, a2, a3, a4};                                      \
    const std::uint64_t pushed = b04_pre_common(row_value, args, lr);                        \
    if (pushed != 0) b04_pre_row(row_value, args, lr);                                       \
    return pushed;                                                                           \
  }

B04_PRE_ADAPTER(b04_pre_action_dispatch, kB04ActionDispatch)
B04_PRE_ADAPTER(b04_pre_attack_execute, kB04AttackExecute)
B04_PRE_ADAPTER(b04_pre_target_set, kB04TargetSet)
B04_PRE_ADAPTER(b04_pre_buff_added, kB04BuffAdded)
B04_PRE_ADAPTER(b04_pre_movement_scale, kB04MovementScale)
B04_PRE_ADAPTER(b04_pre_effective_speed, kB04EffectiveSpeed)
B04_PRE_ADAPTER(b04_pre_movement_delta, kB04MovementDelta)
B04_PRE_ADAPTER(b04_pre_buff_remove, kB04BuffRemove)
B04_PRE_ADAPTER(b04_pre_golden_knight, kB04GoldenKnight)
B04_PRE_ADAPTER(b04_pre_warp_position, kB04WarpPosition)
B04_PRE_ADAPTER(b04_pre_state_setter, kB04StateSetter)
B04_PRE_ADAPTER(b04_pre_attack_scale, kB04AttackScale)
B04_PRE_ADAPTER(b04_pre_special_execute, kB04SpecialExecute)
B04_PRE_ADAPTER(b04_pre_action_wait, kB04ActionWaitUpdate)

#undef B04_PRE_ADAPTER

struct B04SpecialAdmission {
  bool prepared = false;
  bool epoch_exact = false;
  bool accepted = false;
  std::uint64_t owner = 0;
  std::uint64_t target = 0;
  std::int32_t cooldown = -1;
  std::int32_t requested_x = 0;
  std::int32_t requested_y = 0;
  std::int32_t target_radius = 0;
  std::int32_t operation_flag = 0;
  bool have_source = false;
  bool have_target = false;
  TelemetryFact source_fact = {};
  TelemetryFact target_fact = {};
};

// Android special_movement_runtime_telemetry.inc:74-144 admission.  The
// original first captures current_combat_capture_context(); when that exact
// capture is unavailable it runs g_original and returns without a reject.
// Only an exact context with a concrete object_manager can prepare a record.
// The caller filter runs before any read and also returns without a reject;
// every remaining term is the original `exact` set and rejects after the
// original.  (CU-000534)
B04SpecialAdmission b04_special_admission(const std::uint64_t *args, std::uint64_t caller,
                                          std::uint64_t object_manager, bool context_exact) {
  B04SpecialAdmission admission;
  admission.epoch_exact = context_exact && object_manager != 0;
  if (args == nullptr || caller != kSpecialExecuteCallerReturnOffset) return admission;
  admission.prepared = admission.epoch_exact;
  if (!admission.prepared) return admission;
  std::uint64_t owner = 0, target = 0, cooldown_offset = 0;
  const bool component_readable =
      remaining_range_readable(reinterpret_cast<const void *>(args[0]), 0x44);
  const bool owner_read =
      component_readable && read_u64(args[0] + kSpecialComponentOwnerFieldOffset, &owner) && owner != 0;
  const bool target_read =
      component_readable && read_u64(args[0] + kSpecialComponentTargetFieldOffset, &target) && target != 0;
  std::int32_t cooldown = -1;
  const bool cooldown_read =
      component_readable &&
      telemetry_anchor_value("kSpecialComponentDashCooldownFieldOffset", &cooldown_offset) &&
      telemetry_read_i32(args[0] + cooldown_offset, &cooldown) && cooldown >= 0;
  const std::int32_t target_radius = static_cast<std::int32_t>(args[3]);
  const std::int32_t operation_flag = static_cast<std::int32_t>(args[4]);
  const bool type_zero =
      owner_read && telemetry_combat_component_type_is(reinterpret_cast<const void *>(args[0]),
                                                       reinterpret_cast<const void *>(owner), 0);
  const bool source_ok = owner_read && b04_make_fact(owner, object_manager, &admission.source_fact);
  const bool target_ok = target_read && b04_make_fact(target, object_manager, &admission.target_fact);
  admission.owner = owner;
  admission.target = target;
  admission.cooldown = cooldown;
  admission.requested_x = static_cast<std::int32_t>(args[1]);
  admission.requested_y = static_cast<std::int32_t>(args[2]);
  admission.target_radius = target_radius;
  admission.operation_flag = operation_flag;
  admission.have_source = true;
  admission.have_target = true;
  admission.accepted =
      component_readable && owner_read && target_read && cooldown_read && type_zero &&
      target_radius >= 0 && operation_flag == kSpecialExpectedOperationFlag && source_ok && target_ok &&
      admission.source_fact.validated && admission.source_fact.present &&
      admission.target_fact.validated && admission.target_fact.present;
  return admission;
}

B04CallContext *b04_current_context(std::uint32_t row) {
  if (row >= kB04CallRowCount) return nullptr;
  std::vector<B04CallContext> &stack = g_b04_call_context[row];
  if (stack.empty()) return nullptr;
  return &stack.back();
}

// --- row pre bodies --------------------------------------------------------
void b04_pre_row(std::uint32_t row, const std::uint64_t *args, std::uint64_t lr) {
  B04CallContext *context = b04_current_context(row);
  if (context == nullptr || !context->used) return;
  // Android phase_runtime_telemetry.inc:583-590 returns before the observer
  // when action == nullptr, and the original function body still runs once:
  // the build-time cave always branches back to entry+8 after this pre.  A
  // null action therefore skips the native observer and prepares no record,
  // reject or before/after pairing (CU-000373).
  if (row == kB04ActionDispatch) {
    if (args[2] == 0) return;
    // 592-593 calls the remaining action observer BEFORE g_original, for
    // every non-null action and every caller; the observer body owns the
    // kActionWaitDispatchReturnOffset filter.  The native pre is that exact
    // site, so the call cannot sit behind the two phase-caller anchors below.
    const RemainingActionDispatchObserver observer =
        g_phase_remaining_action_observer.load(std::memory_order_acquire);
    if (observer != nullptr) observer(reinterpret_cast<const void *>(args[0]),
                                      reinterpret_cast<const void *>(args[1]),
                                      reinterpret_cast<const void *>(args[2]), lr);
  }
  if (context->generation == 0) return;
  context->prepared = false;
  context->accepted = false;
  switch (row) {
    case kB04ActionDispatch: {
      // CU-000373: owner, target, action.  Only the two Android callers.
      const std::uint64_t caller = b04_family_caller(row, lr);
      const std::uint64_t start = b04_anchor("kAttackStartReturnOffset");
      const std::uint64_t charge = b04_anchor("kClassicChargeActionReturnOffset");
      if (caller == 0 || (caller != start && caller != charge)) return;
      // The original captures entity/context AFTER g_original (583-613); the
      // pre body only carries the owner pointer and caller classification.
      context->object = args[0];
      context->target = args[1];
      context->state_before = caller == start ? 0 : 1;  // 0 attack start, 1 classic charge
      context->prepared = true;
      return;
    }
    case kB04AttackExecute: {
      // CU-000374: component, target, target_index, auxiliary, flags.
      const std::uint64_t caller = b04_family_caller(row, lr);
      const std::uint64_t primary = b04_anchor("kPrimaryAttackReturnOffset");
      const std::uint64_t additional = b04_anchor("kAdditionalAttackReturnOffset");
      if (caller == 0 || (caller != primary && caller != additional)) return;
      // Owner is read after g_original (624-643), not here.
      context->action_runtime = args[0];
      context->target = args[1];
      context->state_before = caller == primary ? 1 : 0;
      context->prepared = true;
      return;
    }
    case kB04TargetSet: {
      // CU-000384: component, new target, flags.  Read the same old target and
      // timeline the Android hook reads before g_original.
      std::uint64_t owner = 0, old_target = 0;
      if (!read_u64(args[0] + cr_phase_runtime::kComponentOwnerOffset, &owner) || owner == 0 ||
          !read_u64(args[0] + cr_phase_runtime::kAttackTargetOffset, &old_target)) {
        return;
      }
      if (!telemetry_read_i32(args[0] + cr_phase_runtime::kAttackTimelineOffset,
                              &context->timeline_before)) {
        return;
      }
      // Owner pointer only: the original captures its entity after the call.
      context->object = owner;
      context->target = old_target;
      context->action_runtime = args[0];
      context->action_data = args[1];
      context->prepared = true;
      return;
    }
    case kB04BuffAdded: {
      // CU-000375/CU-000410/CU-000413: component + entry; prepare the exact
      // visibility mutation, and read the Buff asset fields Android records.
      // Android 646-692 still runs the original and the commit when prepare
      // fails; only the record is skipped. Keep the post body running so the
      // same reject/publish split is preserved.
      VisibilityMutationContext visibility;
      context->prepared = true;
      const bool visibility_enabled = g_visibility_runtime_transition_hooks_installed.load(std::memory_order_acquire);
      context->visibility_prepared =
          visibility_enabled && visibility_prepare_buff_transition(kBuffApplyOffset, args[0], args[1], &visibility);
      visibility.caller_lr = lr;
      context->visibility = visibility;
      if (!g_ring_installed[5]) return;
      // Android 652-653: the buff-added observer is read here.  The original
      // tree never assigns this pointer (install binds only action and
      // tower-aggro), so the branch is a proven no-op; it is kept so the
      // source shape matches instead of inventing a provider.
      const RemainingBuffAddedObserver buff_observer =
          g_phase_remaining_buff_added_observer.load(std::memory_order_acquire);
      if (buff_observer != nullptr) {
        buff_observer(reinterpret_cast<const void *>(args[0]), reinterpret_cast<const void *>(args[1]));
      }
      std::uint64_t owner = 0, asset = 0;
      if (!read_u64(args[0] + cr_phase_runtime::kComponentOwnerOffset, &owner) || owner == 0) return;
      context->object = owner;
      context->action_runtime = args[0];
      context->action_data = args[1];
      if (read_u64(args[1] + cr_phase_runtime::kBuffEntryAssetOffset, &asset) && asset != 0) {
        std::int32_t buff_id = 0, remaining = 0, speed = 0, hit = 0;
        if (telemetry_read_i32(asset + cr_phase_runtime::kBuffAssetGlobalIdOffset, &buff_id) &&
            telemetry_read_i32(args[1] + cr_phase_runtime::kBuffEntryRemainingOffset, &remaining) &&
            telemetry_read_i32(asset + cr_phase_runtime::kBuffAssetSpeedMultiplierOffset, &speed) &&
            telemetry_read_i32(asset + cr_phase_runtime::kBuffAssetHitSpeedMultiplierOffset, &hit)) {
          context->buff_global_id = static_cast<std::uint32_t>(buff_id);
          context->buff_remaining_ms = remaining;
          context->buff_speed_multiplier = speed;
          context->buff_hit_speed_multiplier = hit;
          context->have_buff = true;
        }
      }
      return;
    }
    case kB04MovementScale: {
      // CU-000379/CU-000378: component + input; classify by the measured
      // caller exactly like Android 731-738.
      std::uint64_t owner = 0;
      if (!read_u64(args[0] + cr_phase_runtime::kComponentOwnerOffset, &owner) || owner == 0) return;
      const std::uint64_t caller = b04_family_caller(row, lr);
      const std::uint64_t deploy = b04_anchor("kDeployScaleReturnOffset");
      const std::uint64_t tick = b04_anchor("kMovementTickScaleReturnOffset");
      const std::uint64_t effect = b04_anchor("kEffectiveSpeedEffectReturnOffset");
      if (caller == 0 || (caller != deploy && caller != tick && caller != effect)) return;
      context->object = owner;
      context->target = args[1];
      context->state_before = caller == deploy ? 1 : 0;  // 1 deploy, 0 movement
      context->prepared = true;
      return;
    }
    case kB04EffectiveSpeed: {
      // CU-000381: object; the getter result is read post.
      context->object = args[0];
      context->prepared = true;
      return;
    }
    case kB04MovementDelta: {
      // CU-000383: component, accepted delta, flag; before charge.
      std::uint64_t owner = 0;
      if (!read_u64(args[0] + cr_phase_runtime::kComponentOwnerOffset, &owner) || owner == 0) return;
      if (!telemetry_read_i32(args[0] + cr_phase_runtime::kClassicChargeProgressOffset,
                              &context->charge_before)) {
        return;
      }
      context->object = owner;
      context->target = args[0];
      context->timeline_before = static_cast<std::int32_t>(args[1]);
      context->prepared = true;
      return;
    }
    case kB04BuffRemove: {
      // CU-000420/CU-000411: component + entry; prepare the exact remove.
      // The remove half of Android 351-358 commits even when prepare fails,
      // so keep prepared=true and let the shared commit body decide.
      VisibilityMutationContext visibility;
      context->prepared = true;
      const bool visibility_enabled = g_visibility_runtime_transition_hooks_installed.load(std::memory_order_acquire);
      context->visibility_prepared =
          visibility_enabled && visibility_prepare_buff_transition(kBuffRemoveOffset, args[0], args[1], &visibility);
      visibility.caller_lr = lr;
      context->visibility = visibility;
      std::uint64_t owner = 0;
      if (!read_u64(args[0] + cr_phase_runtime::kComponentOwnerOffset, &owner) || owner == 0) return;
      context->object = owner;
      context->action_runtime = args[0];
      context->action_data = args[1];
      return;
    }
    case kB04GoldenKnight: {
      // CU-000434: action runtime + target.  Android 130-220 gates on the
      // action identity/name only, then runs the original; every other term
      // is part of `exact` and rejects AFTER the original.  Keep those two
      // classes separate or a caller/chain mismatch would silently change
      // the reject count.
      // Android 130-220 obtains the exact combat context before the call;
      // that pre context is reused for the record's generation/epoch/tick.
      if (!context->epoch_exact || context->object_manager == 0) return;
      ActionMovementIdentity identity;
      std::uint64_t action_data = 0, source = 0;
      if (!read_u64(args[0] + 0x18, &action_data) || action_data == 0) return;
      if (!read_action_movement_identity(action_data, &identity)) return;
      if (!b04_action_name_is(identity, "GoldenKnight_Execute_Charge")) return;
      context->prepared = true;
      context->action_runtime = args[0];
      context->target = args[1];
      context->action_data = action_data;
      const bool source_read = read_u64(args[0] + 0x20, &source) && source != 0;
      context->source = source;
      const std::uint64_t caller = b04_family_caller(row, lr);
      std::uint64_t runtime_vptr = 0;
      std::int64_t runtime_offset = 0;
      std::int32_t chain = -1;
      const bool runtime_readable =
          remaining_range_readable(reinterpret_cast<const void *>(args[0]), 0x68);
      const bool runtime_read =
          runtime_readable && read_u64(args[0], &runtime_vptr) &&
          image_offset(runtime_vptr, &runtime_offset) &&
          static_cast<std::uint64_t>(runtime_offset) == kDashingAttackChainRuntimeVtableOffset &&
          telemetry_read_i32(args[0] + 0x64, &chain);
      const bool source_ok = source_read && b04_make_fact(source, context->object_manager, &context->source_fact);
      const bool target_ok = b04_make_fact(args[1], context->object_manager, &context->target_fact);
      const bool accepted =
          runtime_read && source_read && identity.action_class_vtable_offset ==
                              static_cast<std::int64_t>(kDashingAttackChainDataVtableOffset) &&
          identity.action_data_global_id != 0 && identity.action_name_size != 0 && chain >= 0 && caller != 0 &&
          source_ok && target_ok &&
          action_movement_source_is(context->source_fact, kGoldenKnightCardId) &&
          context->target_fact.native_object_id != context->source_fact.native_object_id;
      context->accepted = accepted;
      if (!accepted) return;
      context->action_identity.action_data_global_id = identity.action_data_global_id;
      // Native class admission above uses the iOS RVA. The event uses the
      // corresponding Android v1 class identity.
      context->action_identity.action_class_vtable_offset = b04_anchor("kCanonicalActionGoldenKnightDataVtable");
      context->action_identity.action_name_size = static_cast<std::size_t>(identity.action_name_size);
      std::memcpy(context->action_identity.action_name, identity.action_name,
                  context->action_identity.action_name_size + 1);
      context->chain_index = chain;
      context->have_source = true;
      context->have_target = true;
      return;
    }
    case kB04WarpPosition: {
      // CU-000435: action data + execution context.  The owner comes from
      // action_context+0x08 (Android kActionExecutionOwnerOffset), not from
      // the next observation.  Android 222-300 gates only on identity/name;
      // the remaining terms are `exact` and reject after the original.
      if (!context->epoch_exact || context->object_manager == 0) return;
      ActionMovementIdentity identity;
      if (!read_action_movement_identity(args[0], &identity)) return;
      const bool boss = b04_action_name_is(identity, "BossBandit_ability_warp");
      const bool elite = b04_action_name_is(identity, "EliteArcherHero_Ability_Warp");
      if (!boss && !elite) return;
      context->prepared = true;
      context->action_data = args[0];
      context->boss = boss;
      const bool context_readable = remaining_range_readable(reinterpret_cast<const void *>(args[1]), 0x10);
      std::uint64_t source = 0;
      const bool source_read = context_readable && read_u64(args[1] + 0x08, &source) && source != 0;
      const bool source_fact_ok = source_read && b04_make_fact(source, context->object_manager, &context->source_fact);
      const bool source_exact =
          source_fact_ok && (boss ? action_movement_source_is(context->source_fact, kBossBanditCardId)
                                  : action_movement_source_is(context->source_fact, kEliteArcherCardId,
                                                              kEliteArcherHeroFormCardId));
      const std::uint64_t caller = b04_family_caller(row, lr);
      const bool accepted =
          context_readable && identity.action_class_vtable_offset == kWarpCharacterDataVtableOffset &&
          identity.action_data_global_id != 0 && identity.action_name_size != 0 && caller != 0 && source_exact;
      context->accepted = accepted;
      context->source = source;
      if (!accepted) return;
      context->action_identity.action_data_global_id = identity.action_data_global_id;
      context->action_identity.action_class_vtable_offset = b04_anchor("kCanonicalActionWarpDataVtable");
      context->action_identity.action_name_size = static_cast<std::size_t>(identity.action_name_size);
      std::memcpy(context->action_identity.action_name, identity.action_name,
                  context->action_identity.action_name_size + 1);
      context->have_source = true;
      return;
    }
    case kB04StateSetter: {
      // CU-000448: character + requested state.  The requested value is the
      // native argument, not the already-committed observation.  Android
      // 86-163: allowlist is the pre-gate (no reject); tick>=0, caller!=0,
      // caller PF_X and every identity/range term are `exact` (reject).
      if (!context->epoch_exact || context->object_manager == 0) return;
      std::uint64_t card_offset = 0, state_offset = 0;
      std::int32_t card_id = 0, previous = -1;
      if (!telemetry_anchor_value("kEntityCardIdFieldOffset", &card_offset) ||
          !telemetry_anchor_value("kCharacterStateFieldOffset", &state_offset) ||
          !telemetry_read_i32(args[0] + card_offset, &card_id)) {
        return;
      }
      if (!character_state_card_is_allowlisted(card_id)) return;
      context->prepared = true;
      context->object = args[0];
      const bool state_read = telemetry_read_i32(args[0] + state_offset, &previous);
      TelemetryFact fact;
      const bool fact_ok = b04_make_fact(args[0], context->object_manager, &fact);
      const std::int32_t requested = static_cast<std::int32_t>(args[1]);
      const std::uint64_t caller = b04_family_caller(row, lr);
      bool caller_mapped = false, caller_readable = false, caller_executable = false;
      (void)address_region_facts(lr, &caller_mapped, &caller_readable, nullptr, &caller_executable);
      context->accepted =
          context->tick >= 0 && state_read && fact_ok && fact.object_kind == 5 &&
          fact.card_id == card_id && fact.native_object_id != 0 && fact.owner >= 0 && fact.owner <= 1 &&
          previous >= kCharacterStateMinimum && previous <= kCharacterStateMaximum &&
          requested >= kCharacterStateMinimum && requested <= kCharacterStateMaximum &&
          caller != 0 && caller_mapped && caller_readable && caller_executable;
      context->source_fact = fact;
      context->requested_state = requested;
      context->previous_state = previous;
      context->have_source = true;
      return;
    }
    case kB04AttackScale: {
      // CU-000377: component + input; caller must be the exact attack-scale
      // return site.
      const std::uint64_t caller = b04_family_caller(row, lr);
      const std::uint64_t expected = b04_anchor("kAttackScaleReturnOffset");
      if (caller == 0 || expected == 0 || caller != expected) return;
      std::uint64_t owner = 0;
      if (!read_u64(args[0] + cr_phase_runtime::kComponentOwnerOffset, &owner) || owner == 0) return;
      context->object = owner;
      context->target = args[1];
      context->prepared = true;
      return;
    }
    case kB04SpecialExecute: {
      // CU-000534: the exact Android 74-144 admission is factored into the
      // production helper so the caller/type-0/radius/flag terms are testable
      // without duplicating them here.  The helper receives the same
      // current_combat_capture_context() gate the original tests first: a
      // previous-generation fallback (no exact context/object_manager) runs
      // the original and prepares nothing, so post neither rejects nor
      // publishes.
      const B04SpecialAdmission admission =
          b04_special_admission(args, b04_family_caller(row, lr), context->object_manager,
                                context->epoch_exact);
      context->prepared = admission.prepared;
      context->accepted = admission.accepted;
      context->object = admission.owner;
      context->target = admission.target;
      context->source = admission.owner;
      context->action_runtime = args[0];
      context->cooldown_before = admission.cooldown;
      context->timeline_before = admission.requested_x;
      context->state_before = admission.requested_y;
      context->chain_index = admission.target_radius;
      context->operation_flag = admission.operation_flag;
      context->source_fact = admission.source_fact;
      context->target_fact = admission.target_fact;
      context->have_source = admission.have_source;
      context->have_target = admission.have_target;
      return;
    }
    case kB04ActionWaitUpdate: {
      // CU-000512: the push half of Android 1545-1573. The post pops only
      // when this call pushed, so nested ActionWait updates pair LIFO.
      context->prepared = false;
      context->pushed =
          context->epoch_exact &&
          remaining_runtime_native_action_wait_push(reinterpret_cast<const void *>(args[0]),
                                                    context->generation, context->state_epoch, context->tick);
      context->prepared = context->pushed;
      return;
    }
  }
}

// --- row post bodies -------------------------------------------------------
void b04_post_phase_scale(std::uint32_t row, const B04CallContext &context,
                          const CombatTelemetryEpoch &epoch, const TelemetryFact &entity,
                          std::int32_t result, std::uint64_t caller) {
  if (context.object == 0) return;
  PhaseRawKind kind = PhaseRawKind::AttackScale;
  bool changed = false;
  const std::int32_t input = static_cast<std::int32_t>(context.target);
  if (row == kB04AttackScale) {
    changed = phase_attack_scale_cache_update(epoch.generation, epoch.state_epoch,
                                              reinterpret_cast<const void *>(context.object), input,
                                              result, epoch.tick);
  } else {
    kind = context.state_before == 1 ? PhaseRawKind::DeployScale : PhaseRawKind::MovementScale;
    changed = phase_movement_scale_cache_update(epoch.generation, epoch.state_epoch,
                                                reinterpret_cast<const void *>(context.object), kind,
                                                input, result, epoch.tick);
  }
  if (!changed) return;
  TelemetryPhaseEvent record = b04_phase_record(epoch, kind, caller);
  record.input_step = input;
  record.output_step = result;
  record.entity = entity;
  if (record.entity.validated && record.entity.present) b04_publish_phase(record);
}

void b04_post_row(std::uint32_t row, const B04CallContext &context, std::uint64_t result_bits,
                  std::uint64_t vector_bits) {
  (void)vector_bits;
  if (!context.prepared) return;
  const std::int32_t result = static_cast<std::int32_t>(result_bits);
  // Pre-context rows (action/character/special) reuse the context Android
  // captured before the original call; post-context rows re-read it below.
  switch (row) {
    case kB04ActionDispatch: {
      // CU-000373: context and entity are captured AFTER g_original.
      CombatTelemetryEpoch post{};
      if (!b04_post_epoch(&post)) return;
      TelemetryFact entity;
      if (!b04_make_fact(context.object, reinterpret_cast<std::uint64_t>(post.object_manager), &entity)) return;
      const PhaseRawKind kind =
          context.state_before == 0 ? PhaseRawKind::AttackStart : PhaseRawKind::ClassicChargeReady;
      TelemetryPhaseEvent record = b04_phase_record(post, kind, b04_family_caller(row, context.lr));
      record.entity = entity;
      reserve_phase_cache(post.generation, post.state_epoch, reinterpret_cast<const void *>(context.object));
      b04_publish_phase(record);
      return;
    }
    case kB04AttackExecute: {
      // CU-000374: owner and target are read after the original.
      CombatTelemetryEpoch post{};
      if (!b04_post_epoch(&post)) return;
      std::uint64_t owner = 0;
      if (!read_u64(context.action_runtime + cr_phase_runtime::kComponentOwnerOffset, &owner) || owner == 0) return;
      TelemetryFact entity;
      if (!b04_make_fact(owner, reinterpret_cast<std::uint64_t>(post.object_manager), &entity)) return;
      TelemetryPhaseEvent record =
          b04_phase_record(post, PhaseRawKind::AttackRelease, b04_family_caller(row, context.lr));
      record.success = (result & 1) != 0;
      record.entity = entity;
      if (context.target != 0) {
        (void)b04_make_fact(context.target, reinterpret_cast<std::uint64_t>(post.object_manager),
                            &record.target_after);
      }
      if (context.state_before == 1 && record.success) {
        reserve_phase_cache(post.generation, post.state_epoch, reinterpret_cast<const void *>(owner));
      }
      b04_publish_phase(record);
      return;
    }
    case kB04TargetSet: {
      // CU-000384: Android 835-876 reads the target FIELD after the original
      // (not the entry argument), calls the remaining tower-aggro observer
      // when old != after, then publishes TargetReset only when the timeline
      // crossed from >0 to 0.  Context and all three entity facts are post.
      CombatTelemetryEpoch post{};
      if (!b04_post_epoch(&post)) return;
      std::int32_t timeline_after = 0;
      if (!telemetry_read_i32(context.action_runtime + cr_phase_runtime::kAttackTimelineOffset,
                              &timeline_after)) {
        return;
      }
      std::uint64_t after_target = 0;
      if (!read_u64(context.action_runtime + cr_phase_runtime::kAttackTargetOffset, &after_target)) return;
      if (context.target != after_target) {
        const RemainingTowerAggroObserver observer =
            g_phase_remaining_tower_aggro_observer.load(std::memory_order_acquire);
        if (observer != nullptr) {
          const bool component_validated =
              context.action_runtime != 0 && context.object != 0 &&
              telemetry_combat_component_type_is(reinterpret_cast<const void *>(context.action_runtime),
                                                 reinterpret_cast<const void *>(context.object), 0);
          observer(reinterpret_cast<const void *>(context.object),
                   reinterpret_cast<const void *>(context.target),
                   reinterpret_cast<const void *>(after_target), component_validated);
        }
      }
      if (context.timeline_before <= 0 || timeline_after != 0) return;
      TelemetryPhaseEvent record =
          b04_phase_record(post, PhaseRawKind::TargetReset, b04_family_caller(row, context.lr));
      record.timeline_before = context.timeline_before;
      record.timeline_after = timeline_after;
      const std::uint64_t manager = reinterpret_cast<std::uint64_t>(post.object_manager);
      if (!b04_make_fact(context.object, manager, &record.entity)) return;
      (void)b04_make_fact(context.target, manager, &record.target_before);
      (void)b04_make_fact(after_target, manager, &record.target_after);
      reserve_phase_cache(post.generation, post.state_epoch, reinterpret_cast<const void *>(context.object));
      b04_publish_phase(record);
      return;
    }
    case kB04BuffAdded: {
      // CU-000375/CU-000411/CU-000419: visibility commit uses the post
      // context and a fresh capture; the phase record uses the post context
      // and the buff scalars the original read before the call.
      CombatTelemetryEpoch post{};
      if (!b04_post_epoch(&post)) return;
      const std::uint64_t visibility_caller =
          visibility_caller_offset(context.visibility.caller_lr, b04_image_base());
      b04_visibility_commit_native(post, context.visibility_prepared, context.visibility, visibility_caller);
      if (!g_ring_installed[5]) return;
      TelemetryFact entity;
      if (!b04_make_fact(context.object, reinterpret_cast<std::uint64_t>(post.object_manager), &entity)) return;
      if (!context.have_buff) return;
      TelemetryPhaseEvent record =
          b04_phase_record(post, PhaseRawKind::EffectApply, b04_family_caller(row, context.lr));
      record.entity = entity;
      record.buff_global_id = context.buff_global_id;
      record.has_buff_global_id = true;
      record.buff_remaining_ms = context.buff_remaining_ms;
      record.speed_multiplier = context.buff_speed_multiplier;
      record.hit_speed_multiplier = context.buff_hit_speed_multiplier;
      reserve_phase_cache(post.generation, post.state_epoch, reinterpret_cast<const void *>(context.object));
      b04_publish_phase(record);
      return;
    }
    case kB04MovementScale:
    case kB04AttackScale: {
      CombatTelemetryEpoch post{};
      if (!b04_post_epoch(&post)) return;
      TelemetryFact entity;
      if (!b04_make_fact(context.object, reinterpret_cast<std::uint64_t>(post.object_manager), &entity)) return;
      b04_post_phase_scale(row, context, post, entity, result, b04_family_caller(row, context.lr));
      return;
    }
    case kB04EffectiveSpeed: {
      // CU-000381: the real getter result; cache and entity are post.
      if (context.object == 0) return;
      CombatTelemetryEpoch post{};
      if (!b04_post_epoch(&post)) return;
      const bool changed = phase_effective_speed_cache_update(post.generation, post.state_epoch,
                                                              reinterpret_cast<const void *>(context.object),
                                                              result, post.tick);
      if (!changed) return;
      TelemetryFact entity;
      if (!b04_make_fact(context.object, reinterpret_cast<std::uint64_t>(post.object_manager), &entity)) return;
      TelemetryPhaseEvent record = b04_phase_record(post, PhaseRawKind::EffectiveMovementSpeed,
                                                    b04_family_caller(row, context.lr));
      record.output_step = result;
      record.entity = entity;
      b04_publish_phase(record);
      return;
    }
    case kB04MovementDelta: {
      // CU-000383: accepted delta + before/after classic charge; context and
      // entity are post.
      std::int32_t charge_after = 0;
      if (context.action_runtime == 0 ||
          !telemetry_read_i32(context.action_runtime + cr_phase_runtime::kClassicChargeProgressOffset,
                              &charge_after)) {
        return;
      }
      CombatTelemetryEpoch post{};
      if (!b04_post_epoch(&post)) return;
      const std::int32_t accepted_delta = context.timeline_before;
      const bool changed = phase_movement_delta_cache_update(
          post.generation, post.state_epoch, reinterpret_cast<const void *>(context.object),
          accepted_delta, post.tick);
      if (!changed) return;
      TelemetryFact entity;
      if (!b04_make_fact(context.object, reinterpret_cast<std::uint64_t>(post.object_manager), &entity)) return;
      TelemetryPhaseEvent record =
          b04_phase_record(post, PhaseRawKind::MovementDelta, b04_family_caller(row, context.lr));
      record.input_step = accepted_delta;
      record.classic_before = context.charge_before;
      record.classic_after = charge_after;
      record.has_classic_before = true;
      record.has_classic_after = true;
      record.entity = entity;
      b04_publish_phase(record);
      return;
    }
    case kB04BuffRemove: {
      // CU-000420: the remove half of the same post-context visibility commit.
      CombatTelemetryEpoch post{};
      if (!b04_post_epoch(&post)) return;
      const std::uint64_t visibility_caller =
          visibility_caller_offset(context.visibility.caller_lr, b04_image_base());
      b04_visibility_commit_native(post, context.visibility_prepared, context.visibility, visibility_caller);
      return;
    }
    case kB04GoldenKnight: {
      // CU-000434: pre context, facts recaptured post through the same manager.
      if (!context.accepted) {
        reject_action_movement_record(context.generation, context.state_epoch);
        return;
      }
      TelemetryFact source_after;
      std::int32_t state_after = -1, chain_after = -1;
      if (!b04_make_fact(context.source, context.object_manager, &source_after) ||
          !telemetry_read_i32(context.action_runtime + 0x60, &state_after) ||
          !telemetry_read_i32(context.action_runtime + 0x64, &chain_after)) {
        reject_action_movement_record(context.generation, context.state_epoch);
        return;
      }
      if (!same_action_movement_entity(context.source_fact, source_after) || state_after != 1 ||
          chain_after != context.chain_index) {
        reject_action_movement_record(context.generation, context.state_epoch);
        return;
      }
      TelemetryActionEvent record;
      record.generation = context.generation;
      record.state_epoch = context.state_epoch;
      record.tick = context.tick;
      record.kind = 0;
      record.hook_offset = b04_anchor("kCanonicalActionGoldenKnightHook");
      record.caller_offset = b04_family_caller(row, context.lr);
      copy_action_movement_identity(context.action_identity, &record);
      record.has_runtime_class = true;
      record.runtime_class_vtable_offset =
          static_cast<std::int64_t>(b04_anchor("kCanonicalActionGoldenKnightRuntimeVtable"));
      record.before = context.source_fact;
      record.after = source_after;
      record.target = context.target_fact;
      record.chain_index = context.chain_index;
      record.has_chain_index = true;
      record.position_changed = context.source_fact.x != source_after.x || context.source_fact.y != source_after.y;
      if (record.action_name_size == 0) {
        reject_action_movement_record(context.generation, context.state_epoch);
        return;
      }
      (void)publish_action_movement_record(record);
      return;
    }
    case kB04WarpPosition: {
      // CU-000435: pre context, source recaptured post; no position change is
      // an attempt, not a record and not a reject.
      if (!context.accepted) {
        reject_action_movement_record(context.generation, context.state_epoch);
        return;
      }
      TelemetryFact source_after;
      if (!b04_make_fact(context.source, context.object_manager, &source_after) ||
          !same_action_movement_entity(context.source_fact, source_after)) {
        reject_action_movement_record(context.generation, context.state_epoch);
        return;
      }
      const bool changed = context.source_fact.x != source_after.x || context.source_fact.y != source_after.y;
      if (!changed) return;
      TelemetryActionEvent record;
      record.generation = context.generation;
      record.state_epoch = context.state_epoch;
      record.tick = context.tick;
      record.kind = context.boss ? 1 : 2;
      record.hook_offset = b04_anchor("kCanonicalActionWarpHook");
      record.caller_offset = b04_family_caller(row, context.lr);
      copy_action_movement_identity(context.action_identity, &record);
      record.before = context.source_fact;
      record.after = source_after;
      record.position_changed = true;
      if (record.action_name_size == 0) {
        reject_action_movement_record(context.generation, context.state_epoch);
        return;
      }
      (void)publish_action_movement_record(record);
      return;
    }
    case kB04StateSetter: {
      // CU-000448: pre context, entity recaptured post; no-op is silent.
      if (!context.accepted) {
        reject_character_state_record(context.generation, context.state_epoch);
        return;
      }
      TelemetryFact after;
      std::int32_t committed = -1;
      std::uint64_t state_offset = 0;
      if (!telemetry_anchor_value("kCharacterStateFieldOffset", &state_offset) ||
          !b04_make_fact(context.object, context.object_manager, &after) ||
          !telemetry_read_i32(context.object + state_offset, &committed) ||
          !same_character_state_entity(context.source_fact, after) ||
          committed != context.requested_state ||
          committed < kCharacterStateMinimum || committed > kCharacterStateMaximum) {
        reject_character_state_record(context.generation, context.state_epoch);
        return;
      }
      if (context.previous_state == committed) return;  // f18654 no-op
      TelemetryCharacterEvent record;
      record.generation = context.generation;
      record.state_epoch = context.state_epoch;
      record.tick = context.tick;
      record.hook_offset = b04_anchor("kCanonicalCharacterStateHook");
      record.caller_offset = b04_family_caller(row, context.lr);
      record.previous_state = context.previous_state;
      record.requested_state = context.requested_state;
      record.committed_state = committed;
      record.before = context.source_fact;
      record.after = after;
      record.position_changed = record.before.x != record.after.x || record.before.y != record.after.y;
      (void)publish_character_state_record(record);
      return;
    }
    case kB04ActionWaitUpdate: {
      // CU-000512: pop the frame this call pushed, after the original update.
      if (context.pushed) remaining_runtime_native_action_wait_pop();
      return;
    }
    case kB04SpecialExecute: {
      // CU-000534: pre context, source/target recaptured post; a valid call
      // publishes even when position_changed is false.
      if (!context.accepted) {
        reject_special_movement_record(context.generation, context.state_epoch);
        return;
      }
      std::int32_t cooldown_after = -1;
      std::uint64_t cooldown_offset = 0;
      if (!telemetry_anchor_value("kSpecialComponentDashCooldownFieldOffset", &cooldown_offset) ||
          !telemetry_read_i32(context.action_runtime + cooldown_offset, &cooldown_after) ||
          cooldown_after < 0) {
        reject_special_movement_record(context.generation, context.state_epoch);
        return;
      }
      TelemetryFact source_after;
      if (!b04_make_fact(context.source, context.object_manager, &source_after) ||
          !same_special_movement_entity(context.source_fact, source_after)) {
        reject_special_movement_record(context.generation, context.state_epoch);
        return;
      }
      const bool position_changed = context.source_fact.x != source_after.x || context.source_fact.y != source_after.y;
      TelemetrySpecialEvent record;
      record.generation = context.generation;
      record.state_epoch = context.state_epoch;
      record.tick = context.tick;
      // Admission verifies the native iOS caller. The v1 event identifies
      // that call edge with the canonical hook and caller offsets.
      record.hook_offset = b04_anchor("kCanonicalSpecialExecuteHook");
      record.caller_offset = b04_anchor("kCanonicalSpecialCaller");
      record.before = context.source_fact;
      record.after = source_after;
      record.target = context.target_fact;
      record.requested_x = context.timeline_before;
      record.requested_y = context.state_before;
      record.target_radius = context.chain_index;
      record.operation_flag = context.operation_flag;
      record.cooldown_before_ms = context.cooldown_before;
      record.cooldown_after_ms = cooldown_after;
      record.position_changed = position_changed;
      (void)publish_special_movement_record(record);
      return;
    }
  }
}

// The post cave calls this with (row, result, low 64 bits of d0).  The two
// return values are x0=result, x1=original caller.
B04PostReturn b04_post_adapter(std::uint64_t row, std::uint64_t result, std::uint64_t vector_bits) {
  B04PostReturn out{result, 0};
  if (row >= kB04CallRowCount) return out;
  std::vector<B04CallContext> &stack = g_b04_call_context[row];
  if (stack.empty()) {
    out.lr = b04_read_last_lr(static_cast<std::uint32_t>(row));
    return out;
  }
  const B04CallContext context = stack.back();
  stack.pop_back();
  out.lr = context.lr != 0 ? context.lr : b04_read_last_lr(static_cast<std::uint32_t>(row));
  if (context.used && context.prepared && context.generation != 0 && context.state_epoch != 0) {
    b04_post_row(static_cast<std::uint32_t>(row), context, result, vector_bits);
  }
  return out;
}

// --- installation ----------------------------------------------------------
struct B04CarrierSpec {
  std::uint32_t row;
  B04PreAdapter pre;
  std::uint32_t t1_row;  // 0xFFFFFFFF: B04-owned pre slot
  std::uint64_t pre_slot_offset;
  std::uint64_t post_slot_offset;
  std::uint64_t entry_offset;
  std::uint64_t body_cave_offset;
};

static const B04CarrierSpec kB04Carriers[] = {
    {kB04ActionDispatch, b04_pre_action_dispatch, 0, 0x01609A30ull + 0 * 8ull, kB04SlotBaseOffset + 0 * 8ull, 0x00614FBCull, 0x01367200ull},
    {kB04AttackExecute, b04_pre_attack_execute, 1, 0x01609A30ull + 1 * 8ull, kB04SlotBaseOffset + 1 * 8ull, 0x006486E8ull, 0x01367280ull},
    {kB04TargetSet, b04_pre_target_set, 2, 0x01609A30ull + 2 * 8ull, kB04SlotBaseOffset + 2 * 8ull, 0x0064676Cull, 0x01367300ull},
    {kB04BuffAdded, b04_pre_buff_added, 3, 0x01609A30ull + 3 * 8ull, kB04SlotBaseOffset + 3 * 8ull, 0x00644748ull, 0x01367380ull},
    {kB04MovementScale, b04_pre_movement_scale, 4, 0x01609A30ull + 4 * 8ull, kB04SlotBaseOffset + 4 * 8ull, 0x006455A4ull, 0x01367400ull},
    {kB04EffectiveSpeed, b04_pre_effective_speed, 5, 0x01609A30ull + 5 * 8ull, kB04SlotBaseOffset + 5 * 8ull, 0x0060FE28ull, 0x01367480ull},
    {kB04MovementDelta, b04_pre_movement_delta, 6, 0x01609A30ull + 6 * 8ull, kB04SlotBaseOffset + 6 * 8ull, 0x006510C0ull, 0x01367500ull},
    {kB04BuffRemove, b04_pre_buff_remove, 11, 0x01609A30ull + 11 * 8ull, kB04SlotBaseOffset + 7 * 8ull, 0x006448ECull, 0x01367780ull},
    {kB04GoldenKnight, b04_pre_golden_knight, 12, 0x01609A30ull + 12 * 8ull, kB04SlotBaseOffset + 8 * 8ull, 0x00635264ull, 0x01367800ull},
    {kB04WarpPosition, b04_pre_warp_position, 13, 0x01609A30ull + 13 * 8ull, kB04SlotBaseOffset + 9 * 8ull, 0x0059E4ACull, 0x01367880ull},
    {kB04StateSetter, b04_pre_state_setter, 14, 0x01609A30ull + 14 * 8ull, kB04SlotBaseOffset + 10 * 8ull, 0x0060BB58ull, 0x01367900ull},
    {kB04AttackScale, b04_pre_attack_scale, 0xFFFFFFFFu, kB04AttackScalePreSlotOffset,
     kB04SlotBaseOffset + 11 * 8ull, 0x00645684ull, 0x01369580ull},
    {kB04SpecialExecute, b04_pre_special_execute, 0xFFFFFFFFu, kB04SpecialPreSlotOffset,
     kB04SlotBaseOffset + 12 * 8ull, 0x00649E50ull, 0x01367180ull},
    {kB04ActionWaitUpdate, b04_pre_action_wait, 0xFFFFFFFFu, kB04ActionWaitPreSlotOffset,
     kB04SlotBaseOffset + 13 * 8ull, 0x00642D1Cull, 0x01369680ull},
};

bool b04_write_slot(std::uint64_t base, std::uint64_t offset, std::uint64_t value,
                    std::uint64_t *prior) {
  const std::uint64_t address = base + offset;
  bool mapped = false, writable = false;
  if (!address_region_facts(address, &mapped, nullptr, &writable, nullptr) || !mapped || !writable) {
    return false;
  }
  std::uint64_t old = 0;
  if (!read_u64(address, &old)) return false;
  if (prior != nullptr) *prior = old;
  if (!write_bytes(address, &value, sizeof(value))) return false;
  std::uint64_t readback = 0;
  return read_u64(address, &readback) && readback == value;
}

bool b04_stamp_valid(std::uint64_t base) {
  if (base == 0) return false;
  std::uint8_t header[16] = {};
  if (!read_bytes(base + kB04StampOffset, header, sizeof(header))) return false;
  static const std::uint8_t kMagic[8] = {'C', 'R', 'B', '0', '4', 'C', 'A', 'R'};
  if (std::memcmp(header, kMagic, sizeof(kMagic)) != 0) return false;
  std::uint32_t rows = 0, expected = 0;
  std::memcpy(&rows, header + 8, sizeof(rows));
  if (rows != kB04CallRowCount) return false;
  std::uint8_t cave[kB04CaveBytes] = {};
  if (!read_bytes(base + kB04CaveBaseOffset, cave, sizeof(cave))) return false;
  std::uint32_t hash = 0x811C9DC5u;
  for (std::uint64_t index = 0; index < kB04CaveBytes - 0x80; ++index) {
    hash ^= cave[index];
    hash *= 0x01000193u;
  }
  std::memcpy(&expected, header + 12, sizeof(expected));
  return hash == expected;
}

bool b04_cave_word(std::uint64_t base, std::uint64_t offset, std::uint32_t *word) {
  return word != nullptr && read_u32(base + offset, word);
}

bool b04_post_cave_present(std::uint64_t base, std::uint32_t index) {
  if (base == 0 || index >= kB04CallRowCount) return false;
  const std::uint64_t cave = kB04CaveBaseOffset + index * 0x80;
  std::uint32_t first = 0, last = 0;
  if (!b04_cave_word(base, cave, &first) || first != kB04PostFirstWord) return false;
  if (!b04_cave_word(base, cave + 0x4c, &last) || last != kB04PostLastWord) return false;
  return true;
}

bool b04_entry_stub_present(std::uint64_t base, std::uint64_t entry_offset,
                            std::uint32_t stub_word) {
  if (base == 0) return false;
  std::uint32_t word = 0;
  if (!read_u32(base + entry_offset + 4, &word) || word != stub_word) return false;
  // The word itself is the pinned `b` from the same generator run; the cave
  // target and ABI are covered by the stamped cave hash and post-cave checks.
  return (word & 0xFC000000u) == 0x14000000u;
}

bool b04_cave_link_present(std::uint64_t base, const B04CarrierSpec &spec) {
  const std::uint64_t body = spec.body_cave_offset;
  std::uint32_t adrp = 0, add = 0, tail = 0;
  // 30-word pre cave: post link is adrp/add at words 27/28, stock branch at 29.
  if (!b04_cave_word(base, body + 27 * 4, &adrp) || (adrp & 0x9F00001F) != 0x9000001E) return false;
  if (!b04_cave_word(base, body + 28 * 4, &add) || (add & 0xFFC00000) != 0x91000000) return false;
  const std::uint64_t page = (base + body + 27 * 4) & ~0xFFFull;
  std::int64_t imm = ((adrp >> 5) & 0x7FFFF) << 2 | ((adrp >> 29) & 0x3);
  if (imm & (1 << 20)) imm -= (1 << 21);
  const std::uint64_t post = page + static_cast<std::uint64_t>(imm) * 0x1000 +
                             ((add >> 10) & 0xFFF);
  if (post != base + kB04CaveBaseOffset + spec.row * 0x80) return false;
  if (!b04_cave_word(base, body + 29 * 4, &tail) || (tail & 0xFC000000u) != 0x14000000u) return false;
  std::int64_t off = static_cast<std::int64_t>(tail & 0x03FFFFFFu);
  if (off & 0x02000000) off -= 0x04000000;
  return base + body + 29 * 4 + off * 4 == base + spec.entry_offset + 8;
}

bool b04_branch_to(std::uint64_t base, std::uint64_t branch_offset, std::uint64_t target_offset) {
  std::uint32_t word = 0;
  if (!read_u32(base + branch_offset, &word) || (word & 0xFC000000u) != 0x14000000u) return false;
  std::int64_t off = static_cast<std::int64_t>(word & 0x03FFFFFFu);
  if (off & 0x02000000) off -= 0x04000000;
  return base + branch_offset + off * 4 == base + target_offset;
}

bool install_b04_call_carriers() {
  EngineImage image{};
  engine_image(&image);
  const std::uint64_t base = image.located ? image.base : 0;
  if (base == 0 || !b04_stamp_valid(base)) {
    g_b04_native_carriers_installed.store(false, std::memory_order_release);
    return false;
  }
  for (std::uint32_t index = 0; index < kB04CallRowCount; ++index) {
    if (!b04_post_cave_present(base, index)) {
      g_b04_native_carriers_installed.store(false, std::memory_order_release);
      return false;
    }
  }
  if (!b04_entry_stub_present(base, kB04AttackScaleEntryOffset, kB04AttackScaleStubWord) ||
      !b04_entry_stub_present(base, kB04SpecialEntryOffset, kB04SpecialStubWord) ||
      !b04_branch_to(base, kB04ActionWaitEntryOffset + 4, kB04ActionWaitRecorderCaveOffset) ||
      !b04_branch_to(base, kB04AttackScaleEntryOffset + 4, kB04AttackScaleRecorderCaveOffset) ||
      !b04_branch_to(base, kB04SpecialEntryOffset + 4, kB04SpecialRecorderCaveOffset) ||
      !b04_branch_to(base, kB04ActionWaitRecorderCaveOffset + 26 * 4, kB04ActionWaitPreCaveOffset) ||
      !b04_branch_to(base, kB04AttackScaleRecorderCaveOffset + 26 * 4, kB04AttackScalePreCaveOffset) ||
      !b04_branch_to(base, kB04SpecialRecorderCaveOffset + 26 * 4, kB04SpecialBodyCaveOffset)) {
    g_b04_native_carriers_installed.store(false, std::memory_order_release);
    return false;
  }
  for (const B04CarrierSpec &spec : kB04Carriers) {
    // A valid post cave and writable slots prove nothing if the existing
    // recorder no longer reaches the body that calls those slots.
    if (spec.t1_row != 0xFFFFFFFFu) {
      const TelemetryEntryCarrierSpec &entry = kTelemetryEntryCarriers[spec.t1_row];
      if (spec.entry_offset != entry.entry_offset || spec.body_cave_offset != entry.body_cave_offset ||
          spec.pre_slot_offset != entry.slot_offset ||
          !b04_entry_stub_present(base, entry.entry_offset, entry.stub_word) ||
          !b04_branch_to(base, entry.recorder_cave_offset + kTelemetryEntryRecorderTailWordIndex * 4,
                         entry.body_cave_offset)) {
        g_b04_native_carriers_installed.store(false, std::memory_order_release);
        return false;
      }
    }
    if (!b04_cave_link_present(base, spec)) {
      g_b04_native_carriers_installed.store(false, std::memory_order_release);
      return false;
    }
  }
  // Publish in two phases so a failure never leaves a half pair.  Snapshot
  // every prior value first; write all post slots, then all pre slots; on any
  // failure restore EVERY slot to its prior value.  The T1 counting adapter
  // (or zero for B04-owned slots) is a consistent prior state: it never sets
  // x30 to a post cave, so no call can push without a matching pop.
  constexpr std::size_t kCarrierCount = sizeof(kB04Carriers) / sizeof(kB04Carriers[0]);
  std::uint64_t prior_pre[kCarrierCount] = {};
  std::uint64_t prior_post[kCarrierCount] = {};
  for (std::size_t index = 0; index < kCarrierCount; ++index) {
    const B04CarrierSpec &spec = kB04Carriers[index];
    if (!read_u64(base + spec.pre_slot_offset, &prior_pre[index]) ||
        !read_u64(base + spec.post_slot_offset, &prior_post[index])) {
      g_b04_native_carriers_installed.store(false, std::memory_order_release);
      return false;
    }
  }
  const std::uint64_t post = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&b04_post_adapter));
  bool ok = true;
  for (std::size_t index = 0; index < kCarrierCount && ok; ++index) {
    ok = b04_write_slot(base, kB04Carriers[index].post_slot_offset, post, nullptr);
  }
  for (std::size_t index = 0; index < kCarrierCount && ok; ++index) {
    const B04CarrierSpec &spec = kB04Carriers[index];
    const std::uint64_t pre = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(spec.pre));
    ok = b04_write_slot(base, spec.pre_slot_offset, pre, nullptr);
  }
  if (!ok) {
    // Best effort without early exit: every published entry is restored, not
    // just the current row.  Clearing posts alone would leave earlier pre
    // adapters pushing without a post.
    for (std::size_t index = 0; index < kCarrierCount; ++index) {
      const B04CarrierSpec &spec = kB04Carriers[index];
      (void)b04_write_slot(base, spec.pre_slot_offset, prior_pre[index], nullptr);
      (void)b04_write_slot(base, spec.post_slot_offset, prior_post[index], nullptr);
    }
  }
  g_b04_native_carriers_installed.store(ok, std::memory_order_release);
  return ok;
}

bool b04_native_carriers_ready() {
  return g_b04_native_carriers_installed.load(std::memory_order_acquire);
}
