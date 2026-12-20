// Includes code adapted from FL Royale and FirstLight CR (Apache-2.0).
// Modified for the FL Royale iOS port.

// iOS port of Android native_runner/probe/special_movement_runtime_telemetry.inc
// (49-198). The iOS producer measures the type-0 component dash cooldown and
// the position commit between two observations; the ledger units below keep
// the exact caller/identity/epoch contract.
//
// Included inside probe_observe_telemetry.inc's anonymous namespace.

// Android special_movement_runtime_layout.h:20-21 (exact-build layout). The
// generated anchor table is the iOS authority: these are the values it must
// resolve to, and verify_special_movement_hook_fingerprint() refuses the ring
// when the table resolves anything else (probe_offsets_generated.h:195-196,
// evidence eta-canonical/special-execute-canonical-offsets.json).
constexpr std::uint64_t kSpecialExecuteOffset = 0x00649e50;
constexpr std::uint64_t kSpecialExecuteCallerReturnOffset = 0x0064b144;
constexpr std::int32_t kSpecialExpectedOperationFlag = 1;

// iOS build-time recorder for the special-movement execute edge. This is NOT
// the Android wire identity above: telemetry-3 SITES[27] (kExecute) rewrites
// entry+4 into a b into the frozen cave. patch-log.tsv:37 records
// entry=0x100649E50 caveVA=0x101366D80 orig2=a9016ffc
// stub@entry+4=143473cb. The entry offset is kSpecialExecuteOffset above;
// only the branch word and cave need pinning here.
constexpr std::uint32_t kSpecialExecuteRecorderStubWord = 0x143473cbu;
constexpr std::uint64_t kSpecialExecuteRecorderCaveOffset = 0x01366d80;

// Android 49-52. Android derives the caller from g_libg_base; iOS receives an
// image-relative address plus the live image base. Same body contract: an
// address below the image base cannot name a caller inside the image and is
// refused (0). The live call site (aggregator:818-824) passes base + the static
// canonical caller anchor; that is the caller's input, not this body. Ledger
// section 2 probe-internal helper: install=none both, probe-internal callers only.
std::uint64_t special_movement_caller_offset(std::uint64_t address, std::uint64_t image_base) {
  return address == 0 || image_base == 0 || address < image_base ? 0 : address - image_base;
}

// Android 54-56. Section 2 probe-internal helper (install=none both; the only
// caller is the probe epoch boundary).
void begin_special_movement_runtime_epoch(std::uint64_t generation, std::uint64_t state_epoch) {
  observationEvents().special_ring.begin(generation, state_epoch);
}

// Android 58-60. TelemetryRing::reject() is the epoch-admitted form: the
// rejection is counted only when the generation/state_epoch still match.
// Section 2 probe-internal helper (install=none both).
void reject_special_movement_record(std::uint64_t generation, std::uint64_t state_epoch) {
  observationEvents().special_ring.reject(generation, state_epoch);
}

// Android 62-64. telemetry_ring_publish_record() is the epoch-admitted publish:
// it refuses a stale epoch and re-checks the identity around the slot copy.
// Section 2 probe-internal helper (install=none both).
std::uint64_t publish_special_movement_record(TelemetrySpecialEvent record) {
  return telemetry_ring_publish_record(observationEvents().special_ring, record.generation, record.state_epoch, record);
}

// Android 66-71. Exact body: validated && present on both facts plus the six
// identity fields. Ledger section 2 probe-internal helper: install=none on both
// platforms and the only producers/callers are probe-internal.
bool same_special_movement_entity(const TelemetryFact &before, const TelemetryFact &after) {
  return before.validated && before.present && after.validated && after.present &&
         before.native_object_id == after.native_object_id && before.owner == after.owner &&
         before.object_index == after.object_index && before.secondary_index == after.secondary_index &&
         before.card_id == after.card_id && before.object_kind == after.object_kind;
}

// Android 73-144. The body is the measured predicate; it runs at the same
// observation edge as before. CU-000534 adds the entry pre-snapshot below so
// the edge can pass the exact entry pre state and exact entry args:
//   * before/after carry a type-0 component with a readable dash cooldown
//     (Android combat_component_type_is(component, owner, 0) + readable range);
//   * the target reference is resolved and the operation flag equals the
//     dash-execute constant;
//   * cooldown before/after are non-negative;
//   * the source identity is unchanged across the commit (same_..._entity);
//   * the position actually changed.
// Residuals: the publish still happens on the first observation of the same
// object, one observation later than the Android in-entry publish; a predicate
// failure is not counted as a reject (the special edge's only reject branch is
// the anchor-miss case), unlike Android's reject on !exact.
// The caller-return filter is a property of the native frame; it cannot be
// observed here, so verify_special_movement_hook_fingerprint() pins the caller
// code site instead. requestedX/Y, targetRadius and operationFlag are exact
// when a pending pre exists; the fallback path keeps the old observation-edge
// values for objects that did not go through the adapter.
bool special_movement_execute_hook(const ObjectView &object, const TelemetryPreviousObject &previous,
                                   std::int32_t operation_flag) {
  if (!object.special_component_ok || !object.special_cooldown_ok || !previous.special_component_ok ||
      !previous.special_cooldown_ok) {
    return false;
  }
  if (!object.target_reference_resolved || operation_flag != kSpecialExpectedOperationFlag) return false;
  if (previous.special_cooldown_ms < 0 || object.special_cooldown_ms < 0) return false;
  if (!same_special_movement_entity(previous.last_fact, telemetry_make_fact(object))) return false;
  return object.x != previous.x || object.y != previous.y;
}

// CU-000534 pre-snapshot adapter. The iOS entry cannot call the original and
// the SITES[27] recorder cave has only five spare words, so the body call is
// split into (a) this entry adapter, installed through T3-free cave 35, and
// (b) the existing observation-edge body/publish. Component field offsets are
// disassembly-proven on the pinned entry (otool -tv -arch arm64:
// 0x100649E70 ldr x19,[x0,#0x8]; 0x100649ED0 ldr x8,[x20,#0x10]); they are
// not generated anchors and are declared here with the address that proves
// them, in the same style as kSpecialExecuteOffset.
constexpr std::uint64_t kSpecialComponentOwnerFieldOffset = 0x08;
constexpr std::uint64_t kSpecialComponentTargetFieldOffset = 0x10;
// Dedicated __J_W file-backed slot after the PA BattlePage slot.
// The old 0x1603ff8 RVA belongs to cold-home. Cave 35 loads this slot; the probe
// writes it at install after address_region_facts(..., writable) and reads it
// back. No runtime __TEXT write, mprotect, RWX mapping or JIT is used.
constexpr std::uint64_t kSpecialBodySlotOffset = 0x01609ab0;
constexpr std::uint32_t kSpecialBodySlotAdrpWord = 0xd0001510u;
constexpr std::uint32_t kSpecialBodySlotAddWord = 0x912ac210u;
// CU-000534 chain identity: cave 27 word 26 is the fixed `b cave35` word and
// cave 35 word 0 is the fixed `stp x0,x1,[sp,#-64]!` save. Both are
// image-relative, so the encoded words are the same under any slide.
constexpr std::uint64_t kSpecialBodyCaveOffset = 0x01367180;
constexpr std::uint32_t kSpecialRecorderTailWord = 0x140000e6u;
constexpr std::uint32_t kSpecialBodyFirstWord = 0xa9bc07e0u;
constexpr std::uint32_t kSpecialPendingPreSlots = 8;

std::atomic<std::uint64_t> g_special_body_call_count{0};
std::atomic<bool> g_special_body_hook_installed{false};

// Bounded pending-pre store. The entry adapter runs before the original body;
// the observation edge consumes exactly one entry snapshot on the first
// observation of the same native object after the execute. The sequence is a
// seqlock: odd while the writer fills the slot, even when stable. The adapter
// is called on the game thread; readers may be on the observation thread.
struct SpecialMovementPendingPre {
  std::atomic<std::uint32_t> sequence{0};
  std::atomic<bool> consumed{false};
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int32_t native_object_id = 0;
  bool valid = false;
  TelemetryPreviousObject previous = {};
  std::int32_t requested_x = 0;
  std::int32_t requested_y = 0;
  std::int32_t target_radius = 0;
  std::int32_t operation_flag = kSpecialExpectedOperationFlag;
};
SpecialMovementPendingPre g_special_pending_pre[kSpecialPendingPreSlots];
std::atomic<std::uint32_t> g_special_pending_pre_next{0};

void special_movement_pending_store(std::int32_t native_object_id, const TelemetryPreviousObject &previous,
                                    std::int32_t requested_x, std::int32_t requested_y,
                                    std::int32_t target_radius, std::int32_t operation_flag) {
  SpecialMovementPendingPre *slot = nullptr;
  for (std::uint32_t index = 0; index < kSpecialPendingPreSlots; ++index) {
    SpecialMovementPendingPre &candidate = g_special_pending_pre[index];
    if (candidate.valid && candidate.native_object_id == native_object_id) {
      slot = &candidate;
      break;
    }
    if (slot == nullptr && (!candidate.valid || candidate.consumed.load(std::memory_order_acquire))) {
      slot = &candidate;
    }
  }
  if (slot == nullptr) {
    const std::uint32_t index =
        g_special_pending_pre_next.fetch_add(1, std::memory_order_relaxed) % kSpecialPendingPreSlots;
    slot = &g_special_pending_pre[index];
  }
  const std::uint32_t sequence = slot->sequence.load(std::memory_order_relaxed);
  slot->sequence.store(sequence + 1, std::memory_order_seq_cst);
  slot->generation = previousObservation().previous_generation.load(std::memory_order_acquire);
  slot->state_epoch = previousObservation().previous_state_epoch.load(std::memory_order_acquire);
  slot->native_object_id = native_object_id;
  slot->previous = previous;
  slot->requested_x = requested_x;
  slot->requested_y = requested_y;
  slot->target_radius = target_radius;
  slot->operation_flag = operation_flag;
  slot->valid = true;
  slot->consumed.store(false, std::memory_order_relaxed);
  slot->sequence.store(sequence + 2, std::memory_order_release);
}

// Copy one stable pre snapshot and consume it (at most one observation per
// execute). A torn read, a different key or a stale epoch is refused.
bool special_movement_pending_take(std::int32_t native_object_id, std::uint64_t generation,
                                   std::uint64_t state_epoch, TelemetryPreviousObject *out_previous,
                                   std::int32_t *out_requested_x, std::int32_t *out_requested_y,
                                   std::int32_t *out_target_radius, std::int32_t *out_operation_flag) {
  if (out_previous == nullptr || out_requested_x == nullptr || out_requested_y == nullptr ||
      out_target_radius == nullptr || out_operation_flag == nullptr) {
    return false;
  }
  for (std::uint32_t index = 0; index < kSpecialPendingPreSlots; ++index) {
    SpecialMovementPendingPre &slot = g_special_pending_pre[index];
    for (std::uint32_t attempt = 0; attempt < 2; ++attempt) {
      const std::uint32_t first = slot.sequence.load(std::memory_order_acquire);
      if ((first & 1u) != 0) continue;
      if (!slot.valid || slot.consumed.load(std::memory_order_relaxed)) break;
      if (slot.native_object_id != native_object_id || slot.generation != generation ||
          slot.state_epoch != state_epoch) {
        break;
      }
      TelemetryPreviousObject previous = slot.previous;
      const std::int32_t requested_x = slot.requested_x;
      const std::int32_t requested_y = slot.requested_y;
      const std::int32_t target_radius = slot.target_radius;
      const std::int32_t operation_flag = slot.operation_flag;
      const std::uint32_t second = slot.sequence.load(std::memory_order_acquire);
      if (first != second) continue;
      bool expected = false;
      if (!slot.consumed.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) break;
      *out_previous = previous;
      *out_requested_x = requested_x;
      *out_requested_y = requested_y;
      *out_target_radius = target_radius;
      *out_operation_flag = operation_flag;
      return true;
    }
  }
  return false;
}

// Native entry pre-snapshot (same five-argument ABI as the Android entry). It
// reads the component owner, the type-0 component slot-0 ownership, identity,
// position and cooldown, stages one pending pre, and returns. It never calls
// special_movement_execute_hook, never publishes, and never writes engine state.
extern "C" void crprobe_special_movement_pre_execute(std::uint64_t component, std::int32_t requested_x,
                                                      std::int32_t requested_y, std::int32_t target_radius,
                                                      std::int32_t operation_flag) {
  g_special_body_call_count.fetch_add(1, std::memory_order_relaxed);
  if (!g_special_body_hook_installed.load(std::memory_order_acquire)) return;
  if (component == 0) return;
  std::uint64_t owner = 0;
  if (!read_u64(component + kSpecialComponentOwnerFieldOffset, &owner) || owner == 0) return;
  std::uint64_t components_offset = 0, count_offset = 0, capacity_offset = 0;
  if (!telemetry_anchor_value("kLiveEntityComponentsOffset", &components_offset) ||
      !telemetry_anchor_value("kLiveEntityComponentsCountOffset", &count_offset) ||
      !telemetry_anchor_value("kLiveEntityComponentsCapacityOffset", &capacity_offset)) {
    return;
  }
  std::uint32_t count = 0, capacity = 0;
  if (!read_u32(owner + count_offset, &count) || !read_u32(owner + capacity_offset, &capacity)) return;
  if (count == 0 || capacity == 0 || count > capacity || capacity > 64) return;
  std::uint64_t components = 0, slot_zero = 0;
  if (!read_u64(owner + components_offset, &components) || components == 0) return;
  if (!read_u64(components, &slot_zero) || slot_zero != component) return;
  EntityNativeIdentityView identity{};
  if (!read_native_entity_identity(owner, &identity)) return;
  std::uint64_t card_offset = 0, position_x_offset = 0, position_y_offset = 0;
  if (!telemetry_anchor_value("kEntityCardIdFieldOffset", &card_offset) ||
      !telemetry_anchor_value("kEntityPositionXFieldOffset", &position_x_offset) ||
      !telemetry_anchor_value("kEntityPositionYFieldOffset", &position_y_offset)) {
    return;
  }
  std::int32_t card_id = 0, x = 0, y = 0;
  if (!telemetry_read_i32(owner + card_offset, &card_id) ||
      !telemetry_read_i32(owner + position_x_offset, &x) ||
      !telemetry_read_i32(owner + position_y_offset, &y)) {
    return;
  }
  std::uint64_t target_pointer = 0;
  const bool target_resolved =
      read_u64(component + kSpecialComponentTargetFieldOffset, &target_pointer) && target_pointer != 0;
  // Static class identity from the object vptr against the generated table,
  // the same anchors telemetry_sample_object() uses, without a full
  // ObjectView (the entry adapter must stay small and read-only).
  std::uint64_t vptr = 0;
  std::int64_t vptr_offset = 0;
  bool object_kind_known = false;
  std::int32_t object_kind = 0;
  if (read_u64(owner, &vptr) && vptr != 0 && image_offset(vptr, &vptr_offset)) {
    std::uint64_t character_vtable = 0, area_vtable = 0, tower_vtable = 0;
    if (telemetry_anchor_value("kCharacterVtableOffset", &character_vtable) &&
        static_cast<std::uint64_t>(vptr_offset) == character_vtable) {
      object_kind_known = true;
      object_kind = 5;
    } else if (telemetry_anchor_value("kAreaEffectObjectVtableOffset", &area_vtable) &&
               static_cast<std::uint64_t>(vptr_offset) == area_vtable) {
      object_kind_known = true;
      object_kind = 3;
    } else if (telemetry_anchor_value("kTowerObjectVtableOffset", &tower_vtable) &&
               static_cast<std::uint64_t>(vptr_offset) == tower_vtable) {
      object_kind_known = true;
      object_kind = 4;
    }
  }
  std::uint64_t cooldown_offset = 0;
  std::int32_t cooldown = 0;
  const bool cooldown_ok =
      telemetry_anchor_value("kSpecialComponentDashCooldownFieldOffset", &cooldown_offset) &&
      telemetry_read_i32(component + cooldown_offset, &cooldown) && cooldown >= 0;
  TelemetryPreviousObject previous{};
  previous.used = true;
  previous.native_object_id = static_cast<std::int32_t>(identity.native_object_id);
  previous.x = x;
  previous.y = y;
  previous.target_ok = target_resolved;
  previous.special_component_ok = true;
  previous.special_cooldown_ok = cooldown_ok;
  previous.special_cooldown_ms = cooldown;
  previous.object_kind_known = object_kind_known;
  previous.object_kind = object_kind;
  previous.last_fact.validated = true;
  previous.last_fact.present = true;
  previous.last_fact.native_object_id = static_cast<std::uint64_t>(previous.native_object_id);
  previous.last_fact.owner = identity.owner;
  previous.last_fact.object_index = identity.object_index;
  previous.last_fact.secondary_index = identity.secondary_index;
  previous.last_fact.card_id = card_id;
  previous.last_fact.object_kind = object_kind_known ? object_kind : 0;
  previous.last_fact.x = x;
  previous.last_fact.y = y;
  special_movement_pending_store(previous.native_object_id, previous, requested_x, requested_y, target_radius,
                                 operation_flag);
}

// Android 185-189. verify_native_binary(sha256, build-id) + the hook table's
// exact code bytes, expressed with the iOS identity surface:
//   * build identity: the approved (LC_UUID, whole-file SHA-256) pair set
//     (probe_image_identity.h). A variant with a different LC_UUID is a new
//     declared pair, not a rejection; any byte change leaves the pair set.
//   * hook table: each anchored table entry must resolve to its pinned RVA,
//     and the loaded bytes at both code sites must match the recorded
//     eta-canonical nativeBytes.
// The 24-byte entry is a split prologue (stack adjustment + branch into the
// instrumentation block). The +4 branch word is measured per pair in
// verification.log §3 and is compared against that pair's word instead of
// being skipped globally; the other bytes are compared against the common
// pin.
// This is the Android prologue check adapted to the one span the iOS image
// actually keeps stable.
bool verify_special_movement_hook_fingerprint() {
  EngineImage image{};
  engine_image(&image);
  if (!image.located) return false;
  ProbeImageIdentity identity{};
  const char *carrier_profile = nullptr;
  if (!probe_image_identity(&identity) ||
      !probe_image_identity_is_approved_or_b04_profile(identity, nullptr, &carrier_profile)) {
    return false;
  }
  // A verified carrier profile (b04-native-carrier or the joint product) is the
  // exact contract for the B04 entry+4 word; an exact measured pair keeps its
  // own word.  The real loaded bytes are compared either way.
  const bool b04_carrier_row = probe_image_identity_is_carrier_profile_name(carrier_profile);

  std::uint64_t execute_offset = 0, caller_offset = 0;
  const char *gap = "";
  if (!offset_lookup("kExecuteOffset", &execute_offset, &gap) || execute_offset != kSpecialExecuteOffset) return false;
  if (!offset_lookup("kExecuteCallerReturnOffset", &caller_offset, &gap) ||
      caller_offset != kSpecialExecuteCallerReturnOffset) {
    return false;
  }

  // eta-canonical/special-execute-canonical-proof.json nativeBytes.kExecuteOffset
  // (24 bytes; word [4..7] is the per-build instrumentation branch).
  std::uint8_t entry[24] = {};
  if (!read_bytes(image.base + execute_offset, entry, sizeof(entry))) return false;
  static constexpr std::uint8_t kPinnedEntry[24] = {
      0xff, 0xc3, 0x01, 0xd1, 0x00, 0x00, 0x00, 0x00, 0xfa, 0x67,
      0x02, 0xa9, 0xf8, 0x5f, 0x03, 0xa9, 0xf6, 0x57, 0x04, 0xa9,
      0xf4, 0x4f, 0x05, 0xa9,
  };
  // The [4,8) instrumentation word is the only per-pair byte range measured in
  // verification.log §3. It must be present for every approved pair; an
  // unmeasured pair fails closed instead of borrowing another pair's word.
  struct SpecialMovementEntryWord {
    const char *image_sha256;
    std::uint8_t word[4];
  };
  static const SpecialMovementEntryWord kEntryWords[] = {
      {"efc0701b1d727f1e95136a39b2ade4831aeaae9a97a87e98c14cf3e1d452ccf9",
       {0xfc, 0x6f, 0x01, 0xa9}},
      {"1fcdf4a0ef52cd94cbfcd0e8f65974fbd0f149f2022cbb763eca6577826e4553",
       {0xfc, 0x6f, 0x01, 0xa9}},
      {"3df9d74d0dfcbeade51b9527371e1d79f98b7c92ede3cef182a6aead3d016d43",
       {0xeb, 0x73, 0x34, 0x14}},
  };
  // B04 build-time branch into the special recorder cave (0x143473cb).  It is
  // selected by the verified carrier profile, and the entry bytes are checked.
  static constexpr std::uint8_t kB04EntryWord[4] = {0xcb, 0x73, 0x34, 0x14};
  const std::uint8_t *entry_word = nullptr;
  if (b04_carrier_row) {
    entry_word = kB04EntryWord;
  } else {
    for (const SpecialMovementEntryWord &pair : kEntryWords) {
      if (std::strcmp(pair.image_sha256, identity.image_sha256) == 0) {
        entry_word = pair.word;
        break;
      }
    }
  }
  if (entry_word == nullptr) return false;
  for (std::size_t index = 0; index < sizeof(entry); ++index) {
    const std::uint8_t expected =
        (index >= 4 && index < 8) ? entry_word[index - 4] : kPinnedEntry[index];
    if (entry[index] != expected) return false;
  }

  // nativeBytes.kExecuteCallerReturnOffset: the exact return site the Android
  // hook filters on (24 bytes, identical in every approved image).
  std::uint8_t caller[24] = {};
  if (!read_bytes(image.base + caller_offset, caller, sizeof(caller))) return false;
  static constexpr std::uint8_t kPinnedCaller[24] = {
      0x32, 0xfe, 0xff, 0x17, 0x60, 0x06, 0x40, 0xf9,
      0x66, 0x14, 0xf7, 0x97, 0x08, 0x8c, 0x44, 0xb9,
      0x7f, 0xa2, 0x04, 0x29, 0x7f, 0x52, 0x03, 0x78,
  };
  return std::memcmp(caller, kPinnedCaller, sizeof(caller)) == 0;
}

// Android 191-198 stores `attested`, then `installed` from the
// install_native_hook_table result. iOS forbids a runtime entry install, so
// the installed bit is derived from the already pinned build-time telemetry-3
// recorder at SITES[27] instead of being forced. The body/call/lifecycle
// remain CU-000534's row; this leg only proves the carrier is present.
// The installed bit is the only state kept here: unlike visibility there is no
// second shared flag to publish, and nothing in this row may read `attested`
// separately (the Android unit stores it, but its only consumer is `installed`).
std::atomic<bool> g_special_runtime_hook_installed{false};

// Site 27 of the frozen telemetry-3 carrier: entry+4 is a 4-byte b into the
// special-movement execute cave. Both the stub word and the decoded branch
// target are pinned; any mismatch fails closed. Reads __TEXT only, never writes.
bool special_movement_execute_recorder_installed(const EngineImage &image) {
  if (!image.located || image.base == 0) return false;
  std::uint32_t stub_word = 0;
  if (!read_u32(image.base + kSpecialExecuteOffset + 4, &stub_word)) return false;
  if (stub_word != kSpecialExecuteRecorderStubWord) return false;
  // AArch64 b: imm26 is a signed word count relative to the branch PC.
  std::int64_t imm26 = static_cast<std::int64_t>(stub_word & 0x03ffffffu);
  if ((imm26 & 0x02000000) != 0) imm26 -= 0x04000000;
  const std::uint64_t branch_pc = image.base + kSpecialExecuteOffset + 4;
  const std::uint64_t target =
      static_cast<std::uint64_t>(static_cast<std::int64_t>(branch_pc) + imm26 * 4);
  return target == image.base + kSpecialExecuteRecorderCaveOffset;
}

// The build-time body-call chain is present only when cave 27's terminal word
// is the fixed `b cave35` and cave 35 begins with the fixed save. This keeps
// g_special_body_hook_installed false on an older image that has the recorder
// stub but no cave-35 chain.
[[maybe_unused]] bool special_movement_body_cave_chain_installed(const EngineImage &image) {
  if (!image.located || image.base == 0) return false;
  std::uint32_t tail_word = 0, first_word = 0;
  if (!read_u32(image.base + kSpecialExecuteRecorderCaveOffset + 26 * 4, &tail_word) ||
      tail_word != kSpecialRecorderTailWord) {
    return false;
  }
  if (!read_u32(image.base + kSpecialBodyCaveOffset, &first_word) || first_word != kSpecialBodyFirstWord) {
    return false;
  }
  std::uint32_t slot_page = 0, slot_add = 0, slot_load = 0;
  if (!read_u32(image.base + kSpecialBodyCaveOffset + 16, &slot_page) ||
      slot_page != kSpecialBodySlotAdrpWord ||
      !read_u32(image.base + kSpecialBodyCaveOffset + 20, &slot_add) ||
      slot_add != kSpecialBodySlotAddWord ||
      !read_u32(image.base + kSpecialBodyCaveOffset + 24, &slot_load) ||
      slot_load != 0xf9400210u) return false;  // ldr x16,[x16]
  return true;
}

// Publish only into an empty, aligned, mapped and writable owned slot. A foreign
// nonzero pointer is never overwritten; the same adapter is idempotent. The
// outer install leg records failure without pretending an existing foreign
// callback is ours. A zero slot keeps cave 35 on stock continuation.
[[maybe_unused]] bool install_special_movement_body_hook(const EngineImage &image) {
  if (!image.located || image.base == 0) return false;
  const std::uint64_t slot = image.base + kSpecialBodySlotOffset;
  bool mapped = false, writable = false;
  if (!address_region_facts(slot, &mapped, nullptr, &writable, nullptr) || !mapped || !writable) return false;
  const std::uint64_t adapter =
      static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&crprobe_special_movement_pre_execute));
  if (adapter == 0 || slot % alignof(std::uint64_t) != 0) return false;
  std::uint64_t existing = 0;
  if (!read_u64(slot, &existing)) return false;
  if (existing != 0) return existing == adapter;
  if (!__atomic_compare_exchange_n(reinterpret_cast<std::uint64_t *>(slot), &existing,
                                   adapter, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    return existing == adapter;
  }
  std::uint64_t readback = 0;
  return read_u64(slot, &readback) && readback == adapter;
}

// Android 191-198 install_special_movement_runtime_hook. The aggregator's
// install entry point (probe_observe_telemetry.inc) binds ring 0 and calls this
// leg; the name is distinct because the aggregator owns the Android unit name.
// Fail-closed: an unreadable entry, a different stub word or a different branch
// target leaves the installed bit false.
bool install_special_movement_runtime_hook_leg() {
  const bool attested = verify_special_movement_hook_fingerprint();
  EngineImage image{};
  engine_image(&image);
  const bool recorder_installed = special_movement_execute_recorder_installed(image);
  const bool carrier_installed = attested && recorder_installed;
  // B04 owns the exact pre/post body carrier (probe_b04_call_carrier_runtime.inc).
  // This leg keeps the original recorder/entry proof only; the body slot and post
  // link are installed and verified by install_b04_call_carriers().
  g_special_body_hook_installed.store(false, std::memory_order_release);
  g_special_runtime_hook_installed.store(carrier_installed, std::memory_order_release);
  return g_special_runtime_hook_installed.load(std::memory_order_acquire);
}
