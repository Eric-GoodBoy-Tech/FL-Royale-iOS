// Includes code adapted from FL Royale and FirstLight CR (Apache-2.0).
// Modified for the FL Royale iOS port.

// iOS port of Android native_runner/probe/action_movement_runtime_telemetry.inc
// (66-380).
//
// Contract parity:
//   * Android installs two inline trampolines and both hook bodies call
//     g_original_* after measuring pre/post entity facts. iOS forbids runtime
//     __TEXT writes/mprotect/RWX, so the producer runs on the measured
//     observation edge (telemetry_observe_capture) and these units keep the
//     Android identity/allowlist/reject/publish semantics over that edge.
//   * Android's caller identity is __builtin_return_address(0) - g_libg_base.
//     With no iOS hook entry there is no native return address; the producer
//     feeds the verified annotated dispatch anchor instead. The offset
//     conversion itself (CU-000425) has live parity through that anchor; the
//     substitution is the hook-install/lifecycle residue on CU-000434/435.
//   * TelemetryFact/TelemetryActionEvent live in the aggregator
//     (probe_observe_telemetry.inc). Both now carry the Android fields these
//     units need: TelemetryFact::validated (:31, set by telemetry_make_fact
//     :281) and TelemetryActionEvent::action_name_size (:102), so the
//     entity/source/name/identity helpers below are body-identical to the
//     Android :83-128 block.
//
// Included inside probe_observe_telemetry.inc's anonymous namespace.

constexpr std::uint64_t kGoldenKnightHopOffset = 0x00635264;  // iOS __TEXT RVA
constexpr std::uint64_t kWarpPositionCommitOffset = 0x0059e4ac;  // iOS __TEXT RVA
// Build-time recorder sites SITES[28,29] from the frozen telemetry-3 carrier
// (tools/telemetry-3/scripts/patch_ring3.py:99-100, patch-log.tsv:38-39).
// Each entry+4 word is the pinned `b` into the frozen cave; the cave address
// is 0x101366000 + n*0x80. These are the iOS carrier for the Android
// install_native_hook_table specs (action_movement_runtime_telemetry.inc:373-380).
// The entry offsets are kGoldenKnightHopOffset / kWarpPositionCommitOffset
// above; only the branch word and cave need pinning here.
constexpr std::uint32_t kGoldenKnightHopRecorderStubWord = 0x1434c6e6u;
constexpr std::uint32_t kWarpPositionCommitRecorderStubWord = 0x14372274u;
constexpr std::uint64_t kGoldenKnightHopRecorderCaveOffset = 0x01366e00;
constexpr std::uint64_t kWarpPositionCommitRecorderCaveOffset = 0x01366e80;

struct ActionMovementRecorderSite {
  std::uint64_t entry_offset;
  std::uint32_t stub_word;
  std::uint64_t cave_offset;
};

constexpr ActionMovementRecorderSite kActionMovementRecorderSites[] = {
    {kGoldenKnightHopOffset, kGoldenKnightHopRecorderStubWord, kGoldenKnightHopRecorderCaveOffset},
    {kWarpPositionCommitOffset, kWarpPositionCommitRecorderStubWord, kWarpPositionCommitRecorderCaveOffset},
};

constexpr std::uint64_t kDashingAttackChainRuntimeVtableOffset = 0x014257b8;  // iOS RVA
constexpr std::uint64_t kDashingAttackChainDataVtableOffset = 0x01414508;  // iOS RVA
constexpr std::uint64_t kWarpCharacterDataVtableOffset = 0x0141bb30;  // iOS RVA
constexpr std::int32_t kGoldenKnightCardId = 26000074;
constexpr std::int32_t kBossBanditCardId = 26000103;
constexpr std::int32_t kEliteArcherCardId = 26000062;
constexpr std::int32_t kEliteArcherHeroFormCardId = 203000062;

enum class ActionMovementRawKind : std::uint8_t {
  GoldenKnightHopLaunch = 0,
  BossBanditWarpPositionCommit = 1,
  EliteArcherWarpPositionCommit = 2,
};

struct TelemetryActionMovementIdentity {
  std::uint32_t action_data_global_id = 0;
  std::uint64_t action_class_vtable_offset = 0;
  std::size_t action_name_size = 0;
  char action_name[129] = {};
};

// Android 66-69. Android subtracts its per-TU g_libg_base; iOS passes the same
// base explicitly so the unit stays free of hidden process state. Null and
// underflow both yield 0, exactly like the Android body.
std::uint64_t action_movement_caller_offset(const void *address, std::uint64_t image_base) {
  const std::uintptr_t raw = reinterpret_cast<std::uintptr_t>(address);
  return address == nullptr || image_base == 0 || raw < image_base ? 0 : raw - image_base;
}

// Android 71-73. Same ring entry point; the live caller is the cold epoch
// boundary in telemetry_observe_capture (probe_observe_telemetry.inc:606),
// before any action record of that epoch is measured.
void begin_action_movement_runtime_epoch(std::uint64_t generation, std::uint64_t state_epoch) {
  observationEvents().action_ring.begin(generation, state_epoch);
}

// Android 75-77. Android passes CombatCaptureContext; the iOS observation
// producer has the generation/state_epoch pair, which is the only state the
// ring reject consumes.
void reject_action_movement_record(std::uint64_t generation, std::uint64_t state_epoch) {
  observationEvents().action_ring.reject(generation, state_epoch);
}

// Android 79-81. Android's EpochRing::publish(record) is identity-admitted and
// returns the sequence (0 on a stale epoch); telemetry_ring_publish_record is
// the iOS port of that entry (probe_epoch_ring_runtime.inc:66-81).
[[maybe_unused]] std::uint64_t publish_action_movement_record(TelemetryActionEvent record) {
  if (!observationEvents().action_ring.identity(record.generation, record.state_epoch)) return 0;
  const std::uint64_t sequence = telemetry_ring_publish_record(observationEvents().action_ring, record.generation, record.state_epoch, record);
  return sequence;
}

// Android 83-88. Same four-part admission as the Android helper: both facts
// must be validated AND present before the entity key is compared.
// TelemetryFact carries `validated` (probe_observe_telemetry.inc:31) and
// telemetry_make_fact sets it on every measured fact (:281), so the gate is
// expressible. Callers are the two hook-body ports below (Android calls the
// same helper from golden_knight_hop_commit_hook :196 and
// warp_position_commit_hook :272; iOS :189 and :217), i.e. probe-internal on
// both platforms.
[[maybe_unused]] bool same_action_movement_entity(const TelemetryFact &before, const TelemetryFact &after) {
  return before.validated && before.present && after.validated && after.present &&
         before.native_object_id == after.native_object_id && before.owner == after.owner &&
         before.object_index == after.object_index && before.secondary_index == after.secondary_index &&
         before.card_id == after.card_id && before.object_kind == after.object_kind;
}

// Android 91-95. Same `validated && present` gate as CU-000429, then the card
// allowlist, non-zero native id, owner 0..1 and non-negative object kind.
// Android calls this from the two hook bodies (:174, :255-256); on iOS the
// same probe-internal callers are the hook-body ports below (:185, :214-215).
bool action_movement_source_is(const TelemetryFact &source, std::int32_t first_card_id,
                               std::int32_t second_card_id = 0) {
  return source.validated && source.present &&
         (source.card_id == first_card_id || (second_card_id != 0 && source.card_id == second_card_id)) &&
         source.native_object_id != 0 && source.owner >= 0 && source.owner <= 1 && source.object_kind >= 0;
}

// Android 120-128: store the measured name size and copy size+1 bytes.
// TelemetryActionEvent carries `action_name_size` (probe_observe_telemetry.inc
// :102) so the record keeps the same wire length the Android serializer gates
// on and passes to append_json_utf8_string. identity.action_name is bounded
// to 129 by read_action_movement_identity, so size+1 always fits
// record->action_name. Live caller: the observation-edge producer fills both
// action records through this helper (probe_observe_telemetry.inc:922-931 and
// :957-963), which is exactly the Android hook bodies' record fill.
void copy_action_movement_identity(const TelemetryActionMovementIdentity &identity, TelemetryActionEvent *record) {
  if (record == nullptr) return;
  record->action_data_global_id = identity.action_data_global_id;
  record->action_class_vtable_offset = static_cast<std::int64_t>(identity.action_class_vtable_offset);
  record->action_name_size = identity.action_name_size;
  std::memcpy(record->action_name, identity.action_name, identity.action_name_size + 1);
}

// Resolve the annotated dispatch anchor through the same arithmetic guard.
// A located image is not enough to call the offset a caller site: the anchor
// must land in mapped, readable, executable image text. With no iOS hook entry
// this verified anchor is the only caller identity the edge can record, so an
// unmapped/undeclared anchor must fail closed instead of publishing an offset.
bool action_movement_caller_anchor(std::uint64_t *out) {
  if (out == nullptr) return false;
  std::uint64_t offset = 0;
  if (!telemetry_anchor_value("kActionDispatchOffset", &offset) || offset == 0) return false;
  EngineImage image;
  std::memset(&image, 0, sizeof(image));
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  bool mapped = false, readable = false, executable = false;
  if (!address_region_facts(image.base + offset, &mapped, &readable, nullptr, &executable) || !mapped ||
      !readable || !executable) {
    return false;
  }
  *out = action_movement_caller_offset(reinterpret_cast<const void *>(image.base + offset), image.base);
  return *out == offset;
}

// Android 116-118. Byte-identical strcmp contract. Callers are the two
// B-15 hook-body ports (:176, :207-208); the live producer compares inline
// (probe_observe_telemetry.inc:894, :900, :903).
bool action_movement_name_is(const TelemetryActionMovementIdentity &identity, const char *expected) {
  return expected != nullptr && std::strcmp(identity.action_name, expected) == 0;
}

// Read the identity from the SAME measured action runtime.
bool read_action_movement_identity(const ObjectView &object, TelemetryActionMovementIdentity *result) {
  if (result == nullptr || !object.action_runtime.present) return false;
  *result = TelemetryActionMovementIdentity{};
  const std::size_t length = std::strlen(object.action_runtime.name);
  if (length == 0 || length >= sizeof(result->action_name)) return false;
  std::memcpy(result->action_name, object.action_runtime.name, length + 1);
  result->action_name_size = length;
  result->action_class_vtable_offset = static_cast<std::uint64_t>(object.action_runtime.data_vptr_offset);
  result->action_data_global_id = object.action_runtime.data_global_id;
  return true;
}

// Android 130-220 (golden knight hop commit). Android runs this body inside
// the installed inline hook: capture pre facts, call g_original (177), reject
// on !exact (179-181), recapture (184-200), then publish (202-219). iOS has no
// native hook entry, so the measured observation edge supplies the same
// pre/post facts, the post state/chain values and the verified dispatch caller
// offset; the predicate is the exact Android 158-200 admission.
// Residue that keeps CU-000434 partial: Android runs the pre-capture before
// g_original and the post-capture after it inside the native commit; the
// observation edge cannot place a measure on both sides of that call.
[[maybe_unused]] bool golden_knight_hop_commit_hook(
    const ObjectView &object, const TelemetryFact &source_before, const TelemetryFact &source_after,
    const TelemetryFact &target, std::int32_t state_after, std::int32_t chain_index_before,
    std::int32_t chain_index_after, std::uint64_t caller_offset, TelemetryActionMovementIdentity *identity) {
  if (!object.action_runtime.present || !read_action_movement_identity(object, identity)) return false;
  if (!action_movement_name_is(*identity, "GoldenKnight_Execute_Charge")) return false;
  if (object.action_runtime.runtime_vptr_offset != static_cast<std::int64_t>(kDashingAttackChainRuntimeVtableOffset) ||
      identity->action_class_vtable_offset != kDashingAttackChainDataVtableOffset) {
    return false;
  }
  if (identity->action_data_global_id == 0 || !object.action_runtime.chain_index_known ||
      object.action_runtime.chain_index < 0 || caller_offset == 0) {
    return false;
  }
  if (!action_movement_source_is(source_before, kGoldenKnightCardId)) return false;
  if (!target.validated || !target.present || target.native_object_id == source_before.native_object_id) return false;
  // Android 196-200: the source identity must be unchanged across the commit,
  // the state must still be 1, and the chain index must not move.
  if (!same_action_movement_entity(source_before, source_after)) return false;
  return state_after == 1 && chain_index_before >= 0 && chain_index_after == chain_index_before;
}

// Android 222-300 (warp position commit). Android captures the source before
// g_original (245-263), rejects on !exact (265-268), recaptures and requires the
// source identity to be unchanged (270-275), then treats !position_changed as a
// rejected native attempt with no record (276-283). The measured edge supplies
// those facts; caller_offset is the verified dispatch anchor. Residues that
// keep CU-000435 partial: the kActionExecutionOwnerOffset (context+0x08) owner
// read has no iOS counterpart (the measured source comes from the sampled
// object), and Android's return-before-setter attempt filter is only
// approximated by the !position_changed edge.
[[maybe_unused]] bool warp_position_commit_hook(
    const ObjectView &object, const TelemetryFact &source_before, const TelemetryFact &source_after,
    bool position_changed, std::uint64_t caller_offset, TelemetryActionMovementIdentity *identity, bool *boss) {
  if (boss != nullptr) *boss = false;
  if (!object.action_runtime.present || !read_action_movement_identity(object, identity)) return false;
  const bool is_boss = action_movement_name_is(*identity, "BossBandit_ability_warp");
  const bool is_elite = action_movement_name_is(*identity, "EliteArcherHero_Ability_Warp");
  if (!is_boss && !is_elite) return false;
  if (identity->action_class_vtable_offset != kWarpCharacterDataVtableOffset ||
      identity->action_data_global_id == 0 || caller_offset == 0) {
    return false;
  }
  const bool source_exact = is_boss ? action_movement_source_is(source_before, kBossBanditCardId)
                                    : action_movement_source_is(source_before, kEliteArcherCardId,
                                                                kEliteArcherHeroFormCardId);
  if (!source_exact || !same_action_movement_entity(source_before, source_after)) return false;
  if (!position_changed) return false;
  if (boss != nullptr) *boss = is_boss;
  return true;
}

// Android 302-320. Live per-record labels: write_action_event calls all
// three (probe_observe_telemetry.inc:1679-1681), reached per response from
// write_action_envelope (:1707) -> write_runtime_telemetry_rings (:1864)
// <- probe_observe_atomic.cpp:1153. Android calls the same units from
// append_action_movement_runtime_events_json (cr_replay_probe.cpp:5262).
const char *action_movement_kind_label(ActionMovementRawKind kind) {
  switch (kind) {
    case ActionMovementRawKind::GoldenKnightHopLaunch: return "golden_knight_chain_hop_launch";
    case ActionMovementRawKind::BossBanditWarpPositionCommit: return "boss_bandit_warp_position_commit";
    case ActionMovementRawKind::EliteArcherWarpPositionCommit: return "elite_archer_warp_position_commit";
  }
  return nullptr;
}

const char *action_movement_mode_label(ActionMovementRawKind kind) {
  return kind == ActionMovementRawKind::GoldenKnightHopLaunch ? "dash_chain" : "warp";
}

const char *action_movement_stage_label(ActionMovementRawKind kind) {
  return kind == ActionMovementRawKind::GoldenKnightHopLaunch ? "hop_launch" : "position_commit";
}

// Android 367-371 verify_native_binary(libg SHA-256, build-id) +
// verify_native_hook_table(2 prologues). iOS has no libg, so the two layers
// become: (a) the main-executable LC_UUID, the same build-identity substitute
// used by probe_special_movement_runtime_telemetry_runtime.inc:102-106 and
// probe_tower_troop_runtime_telemetry_runtime.inc:529-531; (b) each function
// anchor must resolve to its pinned iOS RVA and its first 16 bytes must equal
// the iOS prologue read from the pinned stock IPA, except bytes [4,8) which
// are the build-time `b` word that telemetry-3 SITES[28,29] rewrites (same
// rule as the special-movement and tower verifiers); [0,4) and [8,16) stay
// exact. The iOS prologues differ from the Android libg prologues (frame/
// register save order), so they are pinned per image, not copied. The vtable
// anchors must equal the generated-table iOS identities.
bool verify_action_movement_hook_fingerprints() {
  EngineImage image;
  std::memset(&image, 0, sizeof(image));
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  if (std::strcmp(image.uuid, "106634aaa96e4e05946af30a92b1ef84") != 0) return false;

  static constexpr std::uint8_t kGoldenKnightHopPrologue[16] = {
      0xfa, 0x67, 0xbb, 0xa9, 0xf8, 0x5f, 0x01, 0xa9,
      0xf6, 0x57, 0x02, 0xa9, 0xf4, 0x4f, 0x03, 0xa9,
  };
  static constexpr std::uint8_t kWarpPositionCommitPrologue[16] = {
      0xff, 0xc3, 0x01, 0xd1, 0xfc, 0x6f, 0x01, 0xa9,
      0xfa, 0x67, 0x02, 0xa9, 0xf8, 0x5f, 0x03, 0xa9,
  };
  struct EntryFingerprint {
    const char *anchor;
    std::uint64_t expected;
    const std::uint8_t *prologue;
  };
  static constexpr EntryFingerprint kEntries[] = {
      {"kGoldenKnightHopOffset", kGoldenKnightHopOffset, kGoldenKnightHopPrologue},
      {"kWarpPositionCommitOffset", kWarpPositionCommitOffset, kWarpPositionCommitPrologue},
  };
  for (const EntryFingerprint &entry : kEntries) {
    std::uint64_t offset = 0;
    if (!telemetry_anchor_value(entry.anchor, &offset) || offset != entry.expected) return false;
    std::uint8_t bytes[16] = {};
    if (!read_bytes(image.base + offset, bytes, sizeof(bytes))) return false;
    for (std::size_t index = 0; index < sizeof(bytes); ++index) {
      if (index >= 4 && index < 8) continue;
      if (bytes[index] != entry.prologue[index]) return false;
    }
  }

  struct AnchorValue {
    const char *anchor;
    std::uint64_t expected;
  };
  static constexpr AnchorValue kAnchors[] = {
      {"kWarpCharacterDataVtableOffset", kWarpCharacterDataVtableOffset},
      {"kDashingAttackChainRuntimeVtableOffset", kDashingAttackChainRuntimeVtableOffset},
      {"kDashingAttackChainDataVtableOffset", kDashingAttackChainDataVtableOffset},
  };
  for (const AnchorValue &anchor : kAnchors) {
    std::uint64_t value = 0;
    if (!telemetry_anchor_value(anchor.anchor, &value) || value != anchor.expected) return false;
  }
  return true;
}

// Android 322-356 (append_action_movement_runtime_events_json). Live per
// response: append_action_movement_runtime_events_json
// (probe_observe_telemetry.inc:1828-1831) -> write_action_envelope (:1707) ->
// append_epoch_ring_events (probe_epoch_ring_runtime.inc:164-188), the same
// encoder Android's append_action_movement_runtime_events_json calls
// (event_ring_json.h:43-62), reached from write_runtime_telemetry_rings
// (:1864) <- probe_observe_atomic.cpp:1153. The record lambda and the
// kind/name-size refusal gate are ported above; CU-000439 has body parity.

// Android 373-380 (install_action_movement_runtime_hooks) installs two inline
// hooks through install_native_hook_table (FirstLight probe_hook.h:48-63),
// whose trampoline is the RWX path in phase_runtime_telemetry.inc:1044-1058
// (mmap PROT_READ|PROT_WRITE|PROT_EXEC, make_page_writable, emit_absolute_jump,
// __builtin___clear_cache). The probe contract forbids runtime __TEXT writes,
// mprotect, RWX and JIT, so no runtime entry install exists. The iOS install
// result is the two pinned telemetry-3 recorder stamps (SITES[28,29]); the
// observation-producer bind remains the existing observation edge, not a native
// hook. This reproduces the Android installed bit from the build-time carrier
// and stores it in g_action_movement_runtime_hook_installed, so the aggregator
// can be false on an image without both recorder branches. The body/call
// remains CU-000434/435; this row is the installer leg only.

// Android 373-380 stores `attested`, then `installed` from the
// install_native_hook_table result. iOS forbids a runtime entry install, so the
// installed bit is derived from the two already pinned build-time telemetry-3
// recorder sites instead of being forced. Only this installer leg writes it.
std::atomic<bool> g_action_movement_runtime_hook_installed{false};
// One frozen recorder site: entry+4 must be the pinned `b` into its cave.
// Reads __TEXT only, never writes. An unlocated image, a read failure, a
// different word or a different decoded target leaves the site false.
bool action_movement_recorder_site_installed(const EngineImage &image,
                                             const ActionMovementRecorderSite &site) {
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

// Android 373-380 install_action_movement_runtime_hooks. The aggregator's
// install entry point (probe_observe_telemetry.inc) binds ring 1 and calls
// this leg; the name is distinct because the aggregator owns the Android unit
// name. Fail-closed: a failed attestation, an unreadable entry, a different
// stub word or a different branch target leaves the installed bit false.
bool install_action_movement_runtime_hook_leg(bool callbacks_installed) {
  EngineImage image{};
  engine_image(&image);
  bool recorders_installed = callbacks_installed;
  for (const ActionMovementRecorderSite &site : kActionMovementRecorderSites) {
    recorders_installed = recorders_installed && action_movement_recorder_site_installed(image, site);
  }
  g_action_movement_runtime_hook_installed.store(recorders_installed, std::memory_order_release);
  return g_action_movement_runtime_hook_installed.load(std::memory_order_acquire);
}
