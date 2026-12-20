// T1+T2 telemetry entry carrier (build-time cave 36..50).
//
// Android installs one inline/native trampoline per telemetry entry. iOS cannot
// write __TEXT at runtime, so the same entry is instrumented at build time:
// telemetry-3 rewrites `entry+4` into `b recorder_cave`, the recorder cave
// records its registers and branches into one of the T3-free body caves
// 36..50, and that cave saves x0..x8/x30, loads a per-row adapter pointer from
// the writable __J_W slot table (0x101609a30), calls it, restores, and branches
// to `entry+8`.  A zero slot skips the call (fail-closed).
//
// Each adapter records the row call count and a first-hit log line.  The two
// visibility adapters also call the ported visibility_prepare_buff_transition()
// with the native component/entry pointers and stage that pre-context for the
// observation edge (CU-000410).  Phase adapters with a consumer stage x30 too
// (CU-000359); these are the only staged values with a real consumer.
// No per-row entry frame is stored (L-1: every frame was unconsumed dead
// data); future exact-argument consumers are listed in report.md §7.
//
// This file is included inside probe_observe_telemetry.inc's anonymous
// namespace, after the family .inc files.  No runtime __TEXT write, mprotect,
// RWX mapping or JIT is used.

constexpr std::uint64_t kTelemetryEntrySlotBaseOffset = 0x01609a30;  // __J_W zero padding
constexpr std::uint64_t kTelemetryEntrySlotStride = 0x08;
constexpr std::uint64_t kTelemetryEntryBodyFirstWord = 0xA9BA07E0;  // stp x0,x1,[sp,#-96]!
constexpr std::uint32_t kTelemetryEntryBodyWords = 19;
constexpr std::uint32_t kTelemetryEntryBodyBranchWordIndex = 18;
constexpr std::uint32_t kTelemetryEntryRecorderTailWordIndex = 26;
constexpr std::uint32_t kVisibilityEntryContextSlots = 8;

enum TelemetryEntryRow : std::uint32_t {
  kEntryPhaseActionDispatch = 0,
  kEntryPhaseAttackExecute = 1,
  kEntryPhaseTargetSet = 2,
  kEntryPhaseBuffAdded = 3,
  kEntryPhaseMovementScale = 4,
  kEntryPhaseEffectiveSpeed = 5,
  kEntryPhaseMovementDelta = 6,
  kEntryTowerDaggerInit = 7,
  kEntryTowerDaggerTick = 8,
  kEntryTowerChefInit = 9,
  kEntryTowerChefTick = 10,
  kEntryVisibilityBuffRemove = 11,
  kEntryActionGoldenKnight = 12,
  kEntryActionWarpPosition = 13,
  kEntryCharacterStateSetter = 14,
  kTelemetryEntryRowCount = 15,
};

// No per-row entry-frame store: every frame was staged but never consumed
// (L-1).  It is removed rather than left as dead data.  Retained here are the
// per-row call counter, the installed/degraded state, and the visibility
// pre-context (consumed at probe_observe_telemetry.inc:733-736).  A future
// exact-argument consumer must be wired at the family edges named in
// report.md §7 before a frame store is reintroduced.
std::atomic<std::uint32_t> g_telemetry_entry_calls[kTelemetryEntryRowCount];
std::atomic<std::uint32_t> g_telemetry_entry_installed{0};
// Distinct degraded state (M-3): the entry carrier is an exactness layer over
// the measured edges, not a ring producer.  installed < 15 leaves that row's
// slot zero (the cave skips the adapter) but must not disable unrelated rings;
// install_runtime_telemetry_hooks() keeps this out of the cluster AND.
std::atomic<bool> g_telemetry_entry_degraded{false};

// --- native caller staging (CU-000359) ------------------------------------
// The body cave saves x30 (the native return address) and passes it to the
// adapter.  A row whose phase producer consumes it stages that value for a
// measured caller offset instead of the hard-coded 0.  It is tagged with the
// match identity at entry time (generation/state_epoch, stable across frames
// in one match), so another match never pairs; an untaken stage is
// fail-closed (0/null).  Consume once: if a row is called several times
// before the consumer runs, the stage holds the last-written x30 and the
// first consumer takes it; later same-row edges get 0/null (residual).
struct TelemetryEntryCallerStage {
  std::atomic<std::uint32_t> sequence{0};
  std::atomic<bool> valid{false};
  std::uint64_t lr = 0;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
};
TelemetryEntryCallerStage g_telemetry_entry_callers[kTelemetryEntryRowCount];
std::atomic<bool> g_telemetry_entry_caller_lock{false};

void telemetry_entry_stage_caller(TelemetryEntryRow row, std::uint64_t lr) {
  if (lr == 0) return;
  const std::uint32_t index = static_cast<std::uint32_t>(row);
  if (index >= kTelemetryEntryRowCount) return;
  bool expected_idle = false;
  if (!g_telemetry_entry_caller_lock.compare_exchange_strong(expected_idle, true,
                                                              std::memory_order_acq_rel)) {
    return;
  }
  TelemetryEntryCallerStage &stage = g_telemetry_entry_callers[index];
  stage.sequence.store(1, std::memory_order_seq_cst);
  stage.lr = lr;
  stage.generation = previousObservation().previous_generation.load(std::memory_order_acquire);
  stage.state_epoch = previousObservation().previous_state_epoch.load(std::memory_order_acquire);
  stage.valid.store(true, std::memory_order_relaxed);
  stage.sequence.store(2, std::memory_order_release);
  g_telemetry_entry_caller_lock.store(false, std::memory_order_release);
}

bool telemetry_entry_take_caller(TelemetryEntryRow row, std::uint64_t generation,
                                 std::uint64_t state_epoch, std::uint64_t *lr) {
  if (lr == nullptr) return false;
  const std::uint32_t index = static_cast<std::uint32_t>(row);
  if (index >= kTelemetryEntryRowCount) return false;
  bool expected_idle = false;
  if (!g_telemetry_entry_caller_lock.compare_exchange_strong(expected_idle, true,
                                                              std::memory_order_acq_rel)) {
    return false;
  }
  bool taken = false;
  TelemetryEntryCallerStage &stage = g_telemetry_entry_callers[index];
  const std::uint32_t first = stage.sequence.load(std::memory_order_acquire);
  if ((first & 1u) == 0 && stage.valid.load(std::memory_order_relaxed) &&
      stage.generation == generation && stage.state_epoch == state_epoch && stage.lr != 0) {
    *lr = stage.lr;
    stage.valid.store(false, std::memory_order_relaxed);
    taken = true;
  }
  g_telemetry_entry_caller_lock.store(false, std::memory_order_release);
  return taken;
}

// Rows with a live consumer for the staged return address.  Staging for any
// other row would only create dead data (C08 L-1 removed exactly such an
// unconsumed per-row frame store).  Row 11 (kBuffRemove) is deliberately
// false: its x30 travels on VisibilityMutationContext.caller_lr instead.
constexpr bool kTelemetryEntryCallerConsumed[kTelemetryEntryRowCount] = {
    /*  0 kActionDispatch      */ true,
    /*  1 kAttackExecute       */ true,
    /*  2 kTargetSet           */ true,
    /*  3 kBuffAdded           */ true,
    /*  4 kMovementScale       */ true,
    /*  5 kEffectiveSpeed      */ false,
    /*  6 kMovementDelta       */ true,
    /*  7 kDaggerInit          */ false,
    /*  8 kDaggerTick          */ false,
    /*  9 kChefInit            */ false,
    /* 10 kChefTick            */ false,
    /* 11 kBuffRemove          */ false,
    /* 12 kGoldenKnightHop     */ false,
    /* 13 kWarpPositionCommit  */ false,
    /* 14 kStateSetter         */ false,
};

// --- visibility native pre-context (CU-000410/CU-000411) -------------------
struct VisibilityEntryContextSlot {
  std::atomic<std::uint32_t> sequence{0};
  std::atomic<bool> consumed{false};
  bool valid = false;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::uint64_t key = 0;
  VisibilityMutationContext context = {};
};

VisibilityEntryContextSlot g_visibility_entry_contexts[kVisibilityEntryContextSlots];
std::atomic<std::uint32_t> g_visibility_entry_context_next{0};
// Slot selection reads every candidate's non-atomic fields, so it must not run
// concurrently with another stage.  This is a short, non-blocking guard: a
// contended stage drops its context and the edge keeps the measured fallback.
std::atomic<bool> g_visibility_entry_stage_lock{false};

void visibility_entry_stage_context(std::uint64_t key, const VisibilityMutationContext &context) {
  if (key == 0) return;
  bool expected_idle = false;
  if (!g_visibility_entry_stage_lock.compare_exchange_strong(expected_idle, true,
                                                             std::memory_order_acq_rel)) {
    return;
  }
  VisibilityEntryContextSlot *slot = nullptr;
  for (std::uint32_t index = 0; index < kVisibilityEntryContextSlots; ++index) {
    VisibilityEntryContextSlot &candidate = g_visibility_entry_contexts[index];
    if (candidate.valid && candidate.key == key) {
      slot = &candidate;
      break;
    }
    if (slot == nullptr && (!candidate.valid || candidate.consumed.load(std::memory_order_acquire))) {
      slot = &candidate;
    }
  }
  if (slot == nullptr) {
    const std::uint32_t index =
        g_visibility_entry_context_next.fetch_add(1, std::memory_order_relaxed) % kVisibilityEntryContextSlots;
    slot = &g_visibility_entry_contexts[index];
  }
  const std::uint32_t sequence = slot->sequence.load(std::memory_order_relaxed);
  slot->sequence.store(sequence + 1, std::memory_order_seq_cst);
  slot->generation = previousObservation().previous_generation.load(std::memory_order_acquire);
  slot->state_epoch = previousObservation().previous_state_epoch.load(std::memory_order_acquire);
  slot->key = key;
  slot->context = context;
  slot->valid = true;
  slot->consumed.store(false, std::memory_order_relaxed);
  slot->sequence.store(sequence + 2, std::memory_order_release);
  g_visibility_entry_stage_lock.store(false, std::memory_order_release);
}

bool visibility_entry_take_context(std::uint64_t key, std::uint32_t expected_buff_gid,
                                  std::uint64_t generation, std::uint64_t state_epoch,
                                  VisibilityMutationContext *out) {
  if (out == nullptr || key == 0) return false;
  // The reader scans the same non-atomic slot fields the writer updates, so it
  // takes the same short guard.  A contended read returns false; the edge then
  // keeps its measured pre/post fallback.
  bool expected_idle = false;
  if (!g_visibility_entry_stage_lock.compare_exchange_strong(expected_idle, true,
                                                             std::memory_order_acq_rel)) {
    return false;
  }
  bool taken = false;
  for (std::uint32_t index = 0; index < kVisibilityEntryContextSlots; ++index) {
    VisibilityEntryContextSlot &slot = g_visibility_entry_contexts[index];
    const std::uint32_t first = slot.sequence.load(std::memory_order_acquire);
    if ((first & 1u) != 0) continue;
    if (!slot.valid || slot.consumed.load(std::memory_order_relaxed)) continue;
    if (slot.key != key || slot.generation != generation || slot.state_epoch != state_epoch) continue;
    // Multi-buff same-subject: the stage key is the component owner (subject),
    // which several Buff entries can share.  Require the observed buff global id
    // to match before consuming, so a sibling buff's context is not paired with
    // this edge.  A mismatch is skipped (the measured fallback is used).
    if (expected_buff_gid != 0 && slot.context.buff_global_id != expected_buff_gid) continue;
    VisibilityMutationContext context = slot.context;
    const std::uint32_t second = slot.sequence.load(std::memory_order_acquire);
    if (first != second) continue;
    bool expected = false;
    if (!slot.consumed.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) continue;
    *out = context;
    taken = true;
    break;
  }
  g_visibility_entry_stage_lock.store(false, std::memory_order_release);
  return taken;
}

// --- per-row adapters ------------------------------------------------------
#define CRPROBE_TELEMETRY_ENTRY_ADAPTER(function_name, row_value)                                     \
  extern "C" void function_name(std::uint64_t a0, std::uint64_t a1, std::uint64_t a2,                  \
                                std::uint64_t a3, std::uint64_t a4, std::uint64_t lr) {               \
    const std::uint32_t prior =                                                                        \
        g_telemetry_entry_calls[row_value].fetch_add(1, std::memory_order_relaxed);                    \
    if (prior == 0) CRPROBE_LOGI("entry-carrier first-hit row=%u key=%llx",                             \
                                 static_cast<unsigned>(row_value),                                     \
                                 static_cast<unsigned long long>(a0));                                 \
    (void)a1;                                                                                          \
    (void)a2;                                                                                          \
    (void)a3;                                                                                          \
    (void)a4;                                                                                          \
    if constexpr (kTelemetryEntryCallerConsumed[row_value]) {                                          \
      telemetry_entry_stage_caller(row_value, lr);                                                     \
    }                                                                                                  \
  }

CRPROBE_TELEMETRY_ENTRY_ADAPTER(crprobe_entry_phase_action_dispatch, kEntryPhaseActionDispatch)
CRPROBE_TELEMETRY_ENTRY_ADAPTER(crprobe_entry_phase_attack_execute, kEntryPhaseAttackExecute)
CRPROBE_TELEMETRY_ENTRY_ADAPTER(crprobe_entry_phase_target_set, kEntryPhaseTargetSet)
CRPROBE_TELEMETRY_ENTRY_ADAPTER(crprobe_entry_phase_movement_scale, kEntryPhaseMovementScale)
CRPROBE_TELEMETRY_ENTRY_ADAPTER(crprobe_entry_phase_effective_speed, kEntryPhaseEffectiveSpeed)
CRPROBE_TELEMETRY_ENTRY_ADAPTER(crprobe_entry_phase_movement_delta, kEntryPhaseMovementDelta)
CRPROBE_TELEMETRY_ENTRY_ADAPTER(crprobe_entry_tower_dagger_init, kEntryTowerDaggerInit)
CRPROBE_TELEMETRY_ENTRY_ADAPTER(crprobe_entry_tower_dagger_tick, kEntryTowerDaggerTick)
CRPROBE_TELEMETRY_ENTRY_ADAPTER(crprobe_entry_tower_chef_init, kEntryTowerChefInit)
CRPROBE_TELEMETRY_ENTRY_ADAPTER(crprobe_entry_tower_chef_tick, kEntryTowerChefTick)
CRPROBE_TELEMETRY_ENTRY_ADAPTER(crprobe_entry_action_golden_knight, kEntryActionGoldenKnight)
CRPROBE_TELEMETRY_ENTRY_ADAPTER(crprobe_entry_action_warp_position, kEntryActionWarpPosition)
CRPROBE_TELEMETRY_ENTRY_ADAPTER(crprobe_entry_character_state_setter, kEntryCharacterStateSetter)

// CU-000410 Apply: the kBuffAdded entry is the iOS carrier for Android's
// f5a2d4 apply hook.  x0 is the Buff component and x1 the Buff entry; the
// native prepare body is called with those exact pointers and the staged
// context is consumed by the observation edge.  This removes the old
// Remove-only claim for CU-000410.
extern "C" void crprobe_entry_phase_buff_added(std::uint64_t a0, std::uint64_t a1, std::uint64_t a2,
                                               std::uint64_t a3, std::uint64_t a4, std::uint64_t lr) {
  const std::uint32_t prior =
      g_telemetry_entry_calls[kEntryPhaseBuffAdded].fetch_add(1, std::memory_order_relaxed);
  if (prior == 0) CRPROBE_LOGI("entry-carrier first-hit row=%u key=%llx",
                               static_cast<unsigned>(kEntryPhaseBuffAdded),
                               static_cast<unsigned long long>(a0));
  std::uint64_t subject = 0;
  // CU-000359: EffectApply is produced from this same entry row, so stage the
  // native return address for the phase producer as well as the visibility
  // pre-context.
  if constexpr (kTelemetryEntryCallerConsumed[kEntryPhaseBuffAdded]) {
    telemetry_entry_stage_caller(kEntryPhaseBuffAdded, lr);
  }
  if (a0 != 0 && read_u64(a0 + kComponentOwnerOffset, &subject) && subject != 0) {
    VisibilityMutationContext context;
    if (visibility_prepare_buff_transition(kBuffApplyOffset, a0, a1, &context)) {
      // CU-000413: keep the native return address with the staged context so
      // the observation edge publishes a measured caller, never an anchor.
      context.caller_lr = lr;
      visibility_entry_stage_context(subject, context);
    }
  }
  (void)a2;
  (void)a3;
  (void)a4;
}

// Visibility Remove: x0 is the Buff component, x1 the Buff entry (same
// registers the Android f5a578 inline hook receives).  The ported prepare body
// is called with the native pointers; the staged context is consumed by the
// observation edge.
extern "C" void crprobe_entry_visibility_buff_remove(std::uint64_t a0, std::uint64_t a1, std::uint64_t a2,
                                                     std::uint64_t a3, std::uint64_t a4, std::uint64_t lr) {
  const std::uint32_t prior =
      g_telemetry_entry_calls[kEntryVisibilityBuffRemove].fetch_add(1, std::memory_order_relaxed);
  if (prior == 0) CRPROBE_LOGI("entry-carrier first-hit row=%u key=%llx",
                               static_cast<unsigned>(kEntryVisibilityBuffRemove),
                               static_cast<unsigned long long>(a0));
  std::uint64_t subject = 0;
  if (a0 != 0 && read_u64(a0 + kComponentOwnerOffset, &subject) && subject != 0) {
    VisibilityMutationContext context;
    if (visibility_prepare_buff_transition(kBuffRemoveOffset, a0, a1, &context)) {
      // CU-000413: same measured-return-address contract as Apply.
      context.caller_lr = lr;
      visibility_entry_stage_context(subject, context);
    }
  }
  (void)a2;
  (void)a3;
  (void)a4;
}

#undef CRPROBE_TELEMETRY_ENTRY_ADAPTER

// --- installation ----------------------------------------------------------
using TelemetryEntryAdapter = void (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t,
                                       std::uint64_t, std::uint64_t);

struct TelemetryEntryCarrierSpec {
  TelemetryEntryRow row;
  const char *name;
  TelemetryEntryAdapter adapter;
  std::uint64_t entry_offset;
  std::uint32_t stub_word;
  std::uint64_t recorder_cave_offset;
  std::uint64_t body_cave_offset;
  std::uint64_t slot_offset;
};

// Slot offsets are image-relative: 0x1609a30 + row*8.  Entry/stub/cave values
// are the frozen telemetry-3 SITES values (patch-log.tsv) and are re-verified
// from the loaded image before the slot is written.
static const TelemetryEntryCarrierSpec kTelemetryEntryCarriers[] = {
    {kEntryPhaseActionDispatch, "kActionDispatch", &crprobe_entry_phase_action_dispatch, 0x614fbc, 0x143545b0u,
     0x1366680, 0x1367200, kTelemetryEntrySlotBaseOffset + 0 * kTelemetryEntrySlotStride},
    {kEntryPhaseAttackExecute, "kAttackExecute", &crprobe_entry_phase_attack_execute, 0x6486e8, 0x14347805u,
     0x1366700, 0x1367280, kTelemetryEntrySlotBaseOffset + 1 * kTelemetryEntrySlotStride},
    {kEntryPhaseTargetSet, "kTargetSet", &crprobe_entry_phase_target_set, 0x64676c, 0x14347f24u,
     0x1366400, 0x1367300, kTelemetryEntrySlotBaseOffset + 2 * kTelemetryEntrySlotStride},
    {kEntryPhaseBuffAdded, "kBuffAdded", &crprobe_entry_phase_buff_added, 0x644748, 0x1434874du,
     0x1366480, 0x1367380, kTelemetryEntrySlotBaseOffset + 3 * kTelemetryEntrySlotStride},
    {kEntryPhaseMovementScale, "kMovementScale", &crprobe_entry_phase_movement_scale, 0x6455a4, 0x143483d6u,
     0x1366500, 0x1367400, kTelemetryEntrySlotBaseOffset + 4 * kTelemetryEntrySlotStride},
    {kEntryPhaseEffectiveSpeed, "kEffectiveMovementSpeed", &crprobe_entry_phase_effective_speed, 0x60fe28,
     0x14355a55u, 0x1366780, 0x1367480, kTelemetryEntrySlotBaseOffset + 5 * kTelemetryEntrySlotStride},
    {kEntryPhaseMovementDelta, "kMovementDelta", &crprobe_entry_phase_movement_delta, 0x6510c0, 0x1434554fu,
     0x1366600, 0x1367500, kTelemetryEntrySlotBaseOffset + 6 * kTelemetryEntrySlotStride},
    {kEntryTowerDaggerInit, "kDaggerInit", &crprobe_entry_tower_dagger_init, 0x62fc38, 0x1434dcd1u,
     0x1366f80, 0x1367580, kTelemetryEntrySlotBaseOffset + 7 * kTelemetryEntrySlotStride},
    {kEntryTowerDaggerTick, "kDaggerTick", &crprobe_entry_tower_dagger_tick, 0x62fc64, 0x1434dce6u,
     0x1367000, 0x1367600, kTelemetryEntrySlotBaseOffset + 8 * kTelemetryEntrySlotStride},
    {kEntryTowerChefInit, "kChefInit", &crprobe_entry_tower_chef_init, 0x6333cc, 0x1434cf2cu,
     0x1367080, 0x1367680, kTelemetryEntrySlotBaseOffset + 9 * kTelemetryEntrySlotStride},
    {kEntryTowerChefTick, "kChefTick", &crprobe_entry_tower_chef_tick, 0x633450, 0x1434cf2bu,
     0x1367100, 0x1367700, kTelemetryEntrySlotBaseOffset + 10 * kTelemetryEntrySlotStride},
    {kEntryVisibilityBuffRemove, "kBuffRemove", &crprobe_entry_visibility_buff_remove, 0x6448ec, 0x143487c4u,
     0x1366800, 0x1367780, kTelemetryEntrySlotBaseOffset + 11 * kTelemetryEntrySlotStride},
    {kEntryActionGoldenKnight, "kGoldenKnightHop", &crprobe_entry_action_golden_knight, 0x635264, 0x1434c6e6u,
     0x1366e00, 0x1367800, kTelemetryEntrySlotBaseOffset + 12 * kTelemetryEntrySlotStride},
    {kEntryActionWarpPosition, "kWarpPositionCommit", &crprobe_entry_action_warp_position, 0x59e4ac, 0x14372274u,
     0x1366e80, 0x1367880, kTelemetryEntrySlotBaseOffset + 13 * kTelemetryEntrySlotStride},
    {kEntryCharacterStateSetter, "kStateSetter", &crprobe_entry_character_state_setter, 0x60bb58, 0x14356ce9u,
     0x1366f00, 0x1367900, kTelemetryEntrySlotBaseOffset + 14 * kTelemetryEntrySlotStride},
};

bool telemetry_entry_branch_target(std::uint64_t address, std::uint64_t *target) {
  if (target == nullptr) return false;
  std::uint32_t word = 0;
  if (!read_u32(address, &word)) return false;
  if ((word & 0xFC000000u) != 0x14000000u) return false;  // b
  std::int64_t imm26 = static_cast<std::int64_t>(word & 0x03FFFFFFu);
  if ((imm26 & 0x02000000) != 0) imm26 -= 0x04000000;
  *target = static_cast<std::uint64_t>(static_cast<std::int64_t>(address) + imm26 * 4);
  return true;
}

bool telemetry_entry_chain_present(const EngineImage &image, const TelemetryEntryCarrierSpec &spec) {
  if (!image.located || image.base == 0) return false;
  std::uint32_t stub_word = 0;
  if (!read_u32(image.base + spec.entry_offset + 4, &stub_word) || stub_word != spec.stub_word) return false;
  std::uint64_t target = 0;
  if (!telemetry_entry_branch_target(image.base + spec.entry_offset + 4, &target) ||
      target != image.base + spec.recorder_cave_offset) {
    return false;
  }
  if (!telemetry_entry_branch_target(
          image.base + spec.recorder_cave_offset + kTelemetryEntryRecorderTailWordIndex * 4, &target) ||
      target != image.base + spec.body_cave_offset) {
    return false;
  }
  std::uint32_t first_word = 0;
  if (!read_u32(image.base + spec.body_cave_offset, &first_word) || first_word != kTelemetryEntryBodyFirstWord) {
    return false;
  }
  if (!telemetry_entry_branch_target(
          image.base + spec.body_cave_offset + kTelemetryEntryBodyBranchWordIndex * 4, &target) ||
      target != image.base + spec.entry_offset + 8) {
    return false;
  }
  return true;
}

// Write one adapter pointer per verified chain into the writable __J_W table.
// A failed region check, write or readback leaves that slot zero, so the cave
// still skips the call and continues at entry+8 (fail-closed).
bool install_telemetry_entry_carrier() {
  EngineImage image{};
  engine_image(&image);
  std::uint32_t installed = 0;
  if (image.located && image.base != 0) {
    for (const TelemetryEntryCarrierSpec &spec : kTelemetryEntryCarriers) {
      if (!telemetry_entry_chain_present(image, spec)) continue;
      const std::uint64_t slot = image.base + spec.slot_offset;
      bool mapped = false, writable = false;
      if (!address_region_facts(slot, &mapped, nullptr, &writable, nullptr) || !mapped || !writable) continue;
      const std::uint64_t adapter = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(spec.adapter));
      if (adapter == 0 || !write_bytes(slot, &adapter, sizeof(adapter))) continue;
      std::uint64_t readback = 0;
      if (!read_u64(slot, &readback) || readback != adapter) continue;
      ++installed;
    }
  }
  g_telemetry_entry_installed.store(installed, std::memory_order_release);
  g_telemetry_entry_degraded.store(installed != kTelemetryEntryRowCount, std::memory_order_release);
  return installed == kTelemetryEntryRowCount;
}

// M-3: exposed separately from telemetry producer readiness so a carrier
// row loss is visible as degraded exactness, never as a dishonest ring.
bool telemetry_entry_carrier_degraded() {
  return g_telemetry_entry_degraded.load(std::memory_order_acquire);
}
