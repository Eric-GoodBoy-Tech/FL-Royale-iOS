// Includes code adapted from FL Royale and FirstLight CR (Apache-2.0).
// Modified for the FL Royale iOS port.

// iOS port of Android native_runner/probe/visibility_runtime_telemetry.inc
// (62-533) and visibility_runtime_layout.h:44-55.
//
// iOS has no Buff apply/remove callback slot (the Android producer owns
// f5a2d4/f5a578 inline hooks; the porting rules forbid runtime __TEXT
// patching). The measured equivalent is the invisible-count edge between two
// consecutive observations of the SAME committed object, with the added /
// removed Buff global id read from the same effect vector. The native
// prepare/finish validators are ported over bounded reads as the exact
// count/flag contract; the live producer is the observation adapter, which
// supplies the measured post count because it has no component pointer.
//
// Included inside probe_observe_telemetry.inc's anonymous namespace.

enum class VisibilityMutationKind : std::uint8_t { Apply = 1, Remove = 2 };

struct VisibilityMutationContext {
  bool validated = false;
  VisibilityMutationKind kind = VisibilityMutationKind::Apply;
  std::uint64_t hook_offset = 0;
  std::uint64_t component = 0;
  std::uint64_t subject = 0;
  std::uint64_t entry = 0;
  std::uint64_t buff_asset = 0;
  std::int32_t active_entry_count = -1;
  std::int32_t invisible_count_before = -1;
  std::int32_t invisible_count_after = -1;
  std::uint32_t buff_global_id = 0;
  bool buff_invisible = false;
  // CU-000413: the native return address captured by the build-time entry
  // cave (x30).  It is staged with the mutation context and is the only
  // legal source of a visibility caller identity on iOS; 0 means "no
  // measured caller" (fail-closed at the commit gate).
  std::uint64_t caller_lr = 0;
};

struct VisibilityTransitionFact {
  bool validated = false;
  VisibilityMutationKind kind = VisibilityMutationKind::Apply;
  std::int32_t edge = 0;  // 0 none, 1 became_invisible, 2 became_visible
  std::uint64_t hook_offset = 0;
  std::uint64_t subject = 0;
  std::uint64_t component = 0;
  std::uint64_t entry = 0;
  std::uint64_t buff_asset = 0;
  std::int32_t active_entry_count = -1;
  std::int32_t invisible_count_before = -1;
  std::int32_t invisible_count_after = -1;
  std::uint32_t buff_global_id = 0;
  bool buff_invisible = false;
};

// Canonical wire identities. The v1 validator requires the Android authority
// code points verbatim (engine-bridge.json kind=canonical_reference); these
// are never dereferenced as iOS addresses.
constexpr std::uint64_t kBuffApplyOffset = 0x00f5a2d4;
// CU-000414: the Android only-call site is a libg address (0x00f59ea8 /
// 0x00f59304) and can never equal an iOS return offset.  The iOS expected
// value is resolved from the attested kBuffApplyOnlyCallOffset /
// kBuffRemoveOnlyCallOffset anchors (0x644464 / 0x6438d0) + 4, so these
// Android constants stay as the canonical wire reference only.
constexpr std::uint64_t kBuffApplyOnlyCallOffset = 0x00f59ea8;
constexpr std::uint64_t kBuffRemoveOffset = 0x00f5a578;
constexpr std::uint64_t kBuffRemoveOnlyCallOffset = 0x00f59304;

// iOS build-time recorder for the visibility remove edge. This is NOT the
// Android wire identity above: telemetry-3 SITES[16] (kBuffRemove) rewrites
// entry+4 into a b into the frozen cave. patch-log.tsv:26 records
// entry=0x1006448EC caveVA=0x101366800 orig2=a9026ffc stub@entry+4=143487c4.
constexpr std::uint64_t kBuffRemoveRecorderEntryOffset = 0x006448ec;
constexpr std::uint32_t kBuffRemoveRecorderStubWord = 0x143487c4u;
constexpr std::uint64_t kBuffRemoveRecorderCaveOffset = 0x01366800;

// Exact iOS Buff component/asset identity, proved by the SAME collect() pass
// that emits objects[].activeEffects (probe_observe_entities.cpp:615-658:
// component vtable 0x1428870 with type getter 0x643f44, asset vtable
// 0x1408940). These are image-relative offsets, not the Android values.
constexpr std::uint64_t kBuffComponentVtableOffset = 0x1428870;
constexpr std::uint64_t kBuffAssetVtableOffset = 0x1408940;
constexpr std::int32_t kBuffComponentType = 3;
constexpr std::uint64_t kComponentOwnerOffset = 0x08;
constexpr std::uint64_t kBuffEntryCapacityOffset = 0x20;
constexpr std::uint64_t kBuffEntryCountOffset = 0x24;
constexpr std::uint64_t kBuffInvisibleCountOffset = 0x34;
constexpr std::uint64_t kBuffEntryAssetOffset = 0x18;
constexpr std::uint64_t kBuffEntryComponentOffset = 0x20;
constexpr std::uint64_t kBuffAssetGlobalIdOffset = 0x40;
// iOS proof: the pristine image's Buff-asset invisibility getter is
//   0x1004DE418: ldrb w0, [x0, #0x108]; ret
// and the Buff apply/remove bodies (0x100644748 / 0x1006448EC) call it
// before conditionally adding/subtracting one at component+0x34.  This is
// the same byte and the same branch Android reads at kBuffAssetInvisibleOffset.
constexpr std::uint64_t kBuffAssetInvisibleOffset = 0x108;

std::atomic<bool> g_visibility_runtime_hooks_attested{false};
std::atomic<bool> g_visibility_runtime_shared_add_hook_bound{false};
std::atomic<bool> g_visibility_runtime_remove_hook_installed{false};
std::atomic<bool> g_visibility_runtime_transition_hooks_installed{false};
std::atomic<bool> g_visibility_observation_bound{false};

bool visibility_transition_lane_ready() {
  return g_visibility_observation_bound.load(std::memory_order_acquire);
}

// visibility_runtime_layout.h:44-55.
std::int32_t classify_visibility_transition(std::int32_t before, std::int32_t after) {
  if (before < 0 || after < 0) return 0;
  if (before == 0 && after > 0) return 1;
  if (before > 0 && after == 0) return 2;
  return 0;
}

const char *visibility_phase_edge_label(std::int32_t edge) {
  switch (edge) {
    case 1: return "became_invisible";
    case 2: return "became_visible";
    default: break;
  }
  return "unknown";
}

// Android 62-69. The vtable identity is proved against the image base.
bool visibility_runtime_vtable_is(std::uint64_t object, std::uint64_t expected_offset) {
  std::uint64_t vtable = 0;
  if (object == 0 || !read_u64(object, &vtable) || vtable == 0) return false;
  std::int64_t offset = 0;
  if (!image_offset(vtable, &offset)) return false;
  return static_cast<std::uint64_t>(offset) == expected_offset;
}

// Android 71-124 (prepare). Bounded reads of the exact Buff component/entry/
// asset contract; every count/flag is range-checked before the context is
// considered validated.
[[maybe_unused]] bool visibility_prepare_buff_transition(std::uint64_t hook_offset, std::uint64_t component, std::uint64_t entry,
                                        VisibilityMutationContext *result) {
  if (result == nullptr) return false;
  *result = VisibilityMutationContext{};
  VisibilityMutationKind kind;
  if (hook_offset == kBuffApplyOffset) kind = VisibilityMutationKind::Apply;
  else if (hook_offset == kBuffRemoveOffset) kind = VisibilityMutationKind::Remove;
  else return false;
  // iOS identity: the collect() pass proves the Buff component and Buff asset
  // classes against the exact iOS vtables before an observation is admitted
  // (probe_observe_entities.cpp:615-658). Android's combat_component_type_is
  // has no iOS counterpart; the exact vtable is the stronger identity.
  if (component == 0 || entry == 0 || !visibility_runtime_vtable_is(component, kBuffComponentVtableOffset)) {
    return false;
  }
  std::uint64_t subject = 0, entry_component = 0, buff_asset = 0;
  if (!read_u64(component + kComponentOwnerOffset, &subject) || !read_u64(entry + kBuffEntryComponentOffset, &entry_component) ||
      !read_u64(entry + kBuffEntryAssetOffset, &buff_asset)) {
    return false;
  }
  if (subject == 0 || entry_component != component || buff_asset == 0 ||
      !visibility_runtime_vtable_is(buff_asset, kBuffAssetVtableOffset)) {
    return false;
  }
  std::uint32_t capacity = 0, count = 0, invisible = 0;
  std::uint32_t buff_global_id = 0;
  std::uint8_t buff_invisible_flag = 0;
  if (!read_u32(component + kBuffEntryCapacityOffset, &capacity) ||
      !read_u32(component + kBuffEntryCountOffset, &count) ||
      !read_u32(component + kBuffInvisibleCountOffset, &invisible) ||
      !read_u32(buff_asset + kBuffAssetGlobalIdOffset, &buff_global_id) ||
      !read_bytes(buff_asset + kBuffAssetInvisibleOffset, &buff_invisible_flag,
                  sizeof(buff_invisible_flag))) {
    return false;
  }
  const std::int32_t entry_count = static_cast<std::int32_t>(count);
  const std::int32_t invisible_count = static_cast<std::int32_t>(invisible);
  if (capacity > 1024 || count > capacity || invisible_count < 0 ||
      invisible_count > entry_count + 1 || buff_global_id == 0 || buff_invisible_flag > 1) {
    return false;
  }
  result->validated = true;
  result->kind = kind;
  result->hook_offset = hook_offset;
  result->component = component;
  result->subject = subject;
  result->entry = entry;
  result->buff_asset = buff_asset;
  result->active_entry_count = entry_count;
  result->invisible_count_before = invisible_count;
  result->invisible_count_after = invisible_count;
  result->buff_global_id = buff_global_id;
  // Same asset byte and the same gate as Android 105-145: the invisibility
  // flag selects the +1/-1/no-change finish branch; the count alone does not.
  result->buff_invisible = buff_invisible_flag != 0;
  (void)kBuffComponentType;
  return true;
}

// Android 126-170 (finish). Exact count accounting: an invisible apply adds
// exactly one, an invisible remove subtracts exactly one, a non-invisible
// mutation leaves the counter unchanged.
//
// Platform divergence (recorded, not exact parity): Android :131 requires
// before.component != nullptr. The iOS observation boundary has no component
// pointer, so the component==0 branch below consumes the post count measured
// by the same collect() pass. The native branch keeps the Android precondition.
bool visibility_finish_buff_transition(const VisibilityMutationContext &before, VisibilityTransitionFact *result) {
  if (result == nullptr) return false;
  *result = VisibilityTransitionFact{};
  if (!before.validated) return false;
  std::int32_t after = -1;
  if (before.component != 0) {
    if (!visibility_runtime_vtable_is(before.component, kBuffComponentVtableOffset)) return false;
    std::uint32_t after_raw = 0;
    if (!read_u32(before.component + kBuffInvisibleCountOffset, &after_raw)) return false;
    after = static_cast<std::int32_t>(after_raw);
  } else {
    // Observation context: the post count was measured by the same collect()
    // pass and carries the exact pre/post pair (no component pointer exists).
    after = before.invisible_count_after;
  }
  if (after < 0) return false;
  if (before.buff_invisible) {
    if (before.kind == VisibilityMutationKind::Apply) {
      if (after != before.invisible_count_before + 1 || after > before.active_entry_count) return false;
    } else if (before.invisible_count_before < 1 || after != before.invisible_count_before - 1 ||
               after > before.active_entry_count || before.invisible_count_before > before.active_entry_count + 1) {
      return false;
    }
  } else if (after != before.invisible_count_before) {
    return false;
  }
  result->validated = true;
  result->kind = before.kind;
  result->edge = before.buff_invisible ? classify_visibility_transition(before.invisible_count_before, after) : 0;
  result->hook_offset = before.hook_offset;
  result->subject = before.subject;
  result->component = before.component;
  result->entry = before.entry;
  result->buff_asset = before.buff_asset;
  result->active_entry_count = before.active_entry_count;
  result->invisible_count_before = before.invisible_count_before;
  result->invisible_count_after = after;
  result->buff_global_id = before.buff_global_id;
  result->buff_invisible = before.buff_invisible;
  return true;
}

// Observation adapter for the ledger prepare/finish pair: the measured
// invisibility edge supplies the same before/after counts and Buff id.
bool visibility_prepare_observed(std::int32_t before, std::int32_t after, std::uint32_t buff_global_id,
                                 VisibilityMutationContext *result) {
  if (result == nullptr || before < 0 || after < 0 || buff_global_id == 0) return false;
  // Mutation validation at the observation boundary: only an exact single
  // buff mutation is admitted, so classify_visibility_transition is never
  // reached from a multi-count or no-op change.
  VisibilityMutationKind kind;
  if (after == before + 1) {
    kind = VisibilityMutationKind::Apply;
  } else if (before >= 1 && after == before - 1) {
    kind = VisibilityMutationKind::Remove;
  } else {
    return false;
  }
  *result = VisibilityMutationContext{};
  result->validated = true;
  result->kind = kind;
  result->hook_offset = kind == VisibilityMutationKind::Apply ? kBuffApplyOffset : kBuffRemoveOffset;
  result->active_entry_count = before > after ? before : after;
  result->invisible_count_before = before;
  result->invisible_count_after = after;
  result->buff_global_id = buff_global_id;
  result->buff_invisible = true;
  return true;
}

// Android 222-225.
std::uint64_t visibility_caller_offset(std::uint64_t address, std::uint64_t image_base) {
  return address == 0 || image_base == 0 || address < image_base ? 0 : address - image_base;
}

// Android 227-230.  The Android constant is relative to libg and is not an
// address in this image, so the expected return offset is the attested iOS
// only-call anchor + 4.  An unresolved anchor returns 0 and can never equal
// a measured non-zero caller (fail-closed).
std::uint64_t visibility_expected_caller_offset(VisibilityMutationKind kind) {
  const char *anchor =
      kind == VisibilityMutationKind::Apply ? "kBuffApplyOnlyCallOffset" : "kBuffRemoveOnlyCallOffset";
  std::uint64_t call_site = 0;
  if (!telemetry_anchor_value(anchor, &call_site) || call_site == 0) return 0;
  return call_site + 4;
}

// Android 232-251. Refresh the visibility ring epoch; the lock is only taken
// at a generation/epoch change.
void visibility_refresh_epoch(std::uint64_t generation, std::uint64_t state_epoch) {
  if (observationEvents().visibility_ring.identity(generation, state_epoch)) return;
  while (observationEvents().visibility_ring.epoch_lock.test_and_set(std::memory_order_acquire)) {
    observationEvents().visibility_ring.rejected.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  if (!observationEvents().visibility_ring.identity(generation, state_epoch)) {
    const std::uint64_t first = observationEvents().visibility_ring.next_sequence.load(std::memory_order_acquire);
    observationEvents().visibility_ring.generation.store(generation, std::memory_order_release);
    observationEvents().visibility_ring.state_epoch.store(state_epoch, std::memory_order_release);
    observationEvents().visibility_ring.epoch_first.store(first, std::memory_order_release);
    observationEvents().visibility_ring.oldest_retained.store(first, std::memory_order_release);
    observationEvents().visibility_ring.overflow.store(0, std::memory_order_release);
    observationEvents().visibility_ring.rejected.store(0, std::memory_order_release);
    // TelemetryRing::identity() requires active; Android's identity compare
    // has no separate flag, so the epoch commit must arm the ring.
    observationEvents().visibility_ring.active.store(true, std::memory_order_release);
  }
  observationEvents().visibility_ring.epoch_lock.clear(std::memory_order_release);
}

// Android 253-256.
void visibility_reject_capture(std::uint64_t generation, std::uint64_t state_epoch) {
  visibility_refresh_epoch(generation, state_epoch);
  observationEvents().visibility_ring.rejected.fetch_add(1, std::memory_order_relaxed);
}

// Android 258-275. iOS replaces the native ObjectManager walk with the same
// capture's object vector (the observation already proved membership).
bool visibility_subject_is_committed(const Capture &capture, std::int32_t native_object_id,
                                     bool *object_vector_valid) {
  if (object_vector_valid == nullptr) return false;
  *object_vector_valid = true;
  for (std::uint32_t index = 0; index < capture.count; ++index) {
    if (capture.objects[index].native_object_id == native_object_id) return true;
  }
  return false;
}

// Android 277-296.
std::uint64_t publish_visibility_runtime_record(TelemetryVisibilityEvent record) {
  // The commits verify the measured iOS return address. Encode the matching
  // Android v1 caller identity at the shared publication boundary.
  const bool applied = record.kind == 1 && record.hook_offset == kBuffApplyOffset;
  const bool removed = record.kind == 2 && record.hook_offset == kBuffRemoveOffset;
  if (applied || removed) {
    const VisibilityMutationKind kind = applied ? VisibilityMutationKind::Apply : VisibilityMutationKind::Remove;
    const std::uint64_t native_caller = visibility_expected_caller_offset(kind);
    if (native_caller != 0 && record.caller_offset == native_caller) {
      record.caller_offset = (applied ? kBuffApplyOnlyCallOffset : kBuffRemoveOnlyCallOffset) + 4;
    }
  }
  visibility_refresh_epoch(record.generation, record.state_epoch);
  const std::uint64_t sequence = observationEvents().visibility_ring.next_sequence.fetch_add(1, std::memory_order_acq_rel);
  record.sequence = sequence;
  const std::uint64_t first = observationEvents().visibility_ring.epoch_first.load(std::memory_order_acquire);
  if (sequence >= first + kVisibilityRingCapacity) observationEvents().visibility_ring.overflow.fetch_add(1, std::memory_order_relaxed);
  const std::uint32_t index = static_cast<std::uint32_t>((sequence - 1) % kVisibilityRingCapacity);
  observationEvents().visibility_ring.published_sequence[index].store(0, std::memory_order_relaxed);
  observationEvents().visibility_ring.records[index] = record;
  observationEvents().visibility_ring.published_sequence[index].store(sequence, std::memory_order_release);
  return sequence;
}

// Android 299-349. On iOS the native mutation already happened before the
// observation; the measured fact is validated and published under the same
// committed-subject / complete-context guard. This fallback is allowed only
// while its observation anchors are bound, independently of B04's native
// callbacks. A false gate publishes no record and increments no reject count.
void visibility_commit_buff_transition(const Capture &capture, const VisibilityMutationContext &before,
                                       const TelemetryFact &subject, std::int32_t after_count,
                                       std::uint64_t caller_offset) {
  if (!visibility_transition_lane_ready()) return;
  if (!before.validated || before.buff_global_id == 0) {
    visibility_reject_capture(static_cast<std::uint64_t>(capture.generation),
                              static_cast<std::uint64_t>(capture.state_epoch));
    return;
  }
  if (caller_offset != visibility_expected_caller_offset(before.kind)) {
    visibility_reject_capture(static_cast<std::uint64_t>(capture.generation),
                              static_cast<std::uint64_t>(capture.state_epoch));
    return;
  }
  VisibilityTransitionFact fact;
  VisibilityMutationContext measured = before;
  measured.invisible_count_after = after_count;
  if (!visibility_finish_buff_transition(measured, &fact) || !fact.validated) {
    visibility_reject_capture(static_cast<std::uint64_t>(capture.generation),
                              static_cast<std::uint64_t>(capture.state_epoch));
    return;
  }
  if (fact.edge == 0) return;  // Android 316-318: no transition, no record
  if (!subject.present || !subject.visibility_validated) {
    bool vector_valid = false;
    const bool committed = visibility_subject_is_committed(capture, subject.native_object_id, &vector_valid);
    if (vector_valid && !committed) return;
    visibility_reject_capture(static_cast<std::uint64_t>(capture.generation),
                              static_cast<std::uint64_t>(capture.state_epoch));
    return;
  }
  TelemetryVisibilityEvent record;
  record.generation = static_cast<std::uint64_t>(capture.generation);
  record.state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  record.tick = capture.tick;
  record.kind = fact.edge;
  record.hook_offset = fact.hook_offset;
  record.caller_offset = caller_offset;
  record.subject = subject;
  record.buff_global_id = fact.buff_global_id;
  record.before = fact.invisible_count_before;
  record.after = fact.invisible_count_after;
  publish_visibility_runtime_record(record);
}

// Android 351-358. The remove hook collapses to the observation adapter: the
// caller passes the measured pre/post counters instead of a native entry.
[[maybe_unused]] bool visibility_buff_removed_hook(const Capture &capture, const TelemetryFact &subject, std::int32_t before_count,
                                  std::int32_t after_count, std::uint32_t buff_global_id, std::uint64_t caller_offset) {
  VisibilityMutationContext before;
  if (!visibility_prepare_observed(before_count, after_count, buff_global_id, &before)) return false;
  before.hook_offset = kBuffRemoveOffset;
  VisibilityTransitionFact fact;
  if (!visibility_finish_buff_transition(before, &fact) || fact.edge == 0) {
    visibility_reject_capture(static_cast<std::uint64_t>(capture.generation),
                              static_cast<std::uint64_t>(capture.state_epoch));
    return false;
  }
  TelemetryVisibilityEvent record;
  record.generation = static_cast<std::uint64_t>(capture.generation);
  record.state_epoch = static_cast<std::uint64_t>(capture.state_epoch);
  record.tick = capture.tick;
  record.kind = fact.edge;
  record.hook_offset = fact.hook_offset;
  record.caller_offset = caller_offset;
  record.subject = subject;
  record.buff_global_id = fact.buff_global_id;
  record.before = fact.invisible_count_before;
  record.after = fact.invisible_count_after;
  publish_visibility_runtime_record(record);
  return true;
}

// Android 464-501. Android pins the libg SHA-256 and build id and compares
// three 16-byte prologues. iOS has no libg: the exact-build identity is the
// pinned main-image LC_UUID (probe_eta_image_pin_v2.h:13, the same pin the
// phase/action/remaining/special/tower verifiers use), and the structural
// anchor attestation covers the four apply/remove entry and call anchors.
// Android's 16-byte prologues have no pinned iOS byte table and are not
// compared; the pinned __text sha in probe_eta_image_pin_v2.h is the byte-level
// build pin for the whole image.
bool verify_visibility_runtime_transition_fingerprints() {
  // Anchors are image-relative RVAs; address_region_facts() takes absolute
  // addresses. Resolve the image once, as
  // probe_character_state_runtime_telemetry_runtime.inc:94-100 does.
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  // Android :464-471 exact-build gate (SHA-256 + build id). iOS equivalent:
  // the loaded image must be the pinned build.
  if (std::strcmp(image.uuid, "106634aaa96e4e05946af30a92b1ef84") != 0) return false;
  static const struct {
    const char *offset_anchor;
    const char *call_anchor;
  } kValues[] = {
      {"kBuffApplyOffset", "kBuffApplyOnlyCallOffset"},
      {"kBuffRemoveOffset", "kBuffRemoveOnlyCallOffset"},
  };
  for (const auto &value : kValues) {
    std::uint64_t offset = 0, caller = 0;
    if (!telemetry_anchor_value(value.offset_anchor, &offset) ||
        !telemetry_anchor_value(value.call_anchor, &caller) || offset == 0 || caller == 0) {
      return false;
    }
    bool mapped = false, readable = false, executable = false;
    if (!address_region_facts(image.base + offset, &mapped, &readable, nullptr, &executable) || !mapped ||
        !readable || !executable) {
      return false;
    }
    if (!address_region_facts(image.base + caller, &mapped, &readable, nullptr, &executable) || !mapped ||
        !readable || !executable) {
      return false;
    }
  }
  return true;
}

// Android 503-508.
void visibility_refresh_installed_state() {
  const bool installed = g_visibility_runtime_hooks_attested.load(std::memory_order_acquire) &&
                         g_visibility_runtime_shared_add_hook_bound.load(std::memory_order_acquire) &&
                         g_visibility_runtime_remove_hook_installed.load(std::memory_order_acquire);
  g_visibility_runtime_transition_hooks_installed.store(installed, std::memory_order_release);
}

// Site 16 of the frozen telemetry-3 carrier: entry+4 is a 4-byte b into the
// visibility remove cave. Both the stub word and the decoded branch target are
// pinned; any mismatch fails closed. This reads __TEXT only and never writes.
bool visibility_buff_remove_recorder_installed(const EngineImage &image) {
  if (!image.located || image.base == 0) return false;
  std::uint32_t stub_word = 0;
  if (!read_u32(image.base + kBuffRemoveRecorderEntryOffset + 4, &stub_word)) return false;
  if (stub_word != kBuffRemoveRecorderStubWord) return false;
  // AArch64 b: imm26 is a signed word count relative to the branch PC.
  std::int64_t imm26 = static_cast<std::int64_t>(stub_word & 0x03ffffffu);
  if ((imm26 & 0x02000000) != 0) imm26 -= 0x04000000;
  const std::uint64_t branch_pc = image.base + kBuffRemoveRecorderEntryOffset + 4;
  const std::uint64_t target =
      static_cast<std::uint64_t>(static_cast<std::int64_t>(branch_pc) + imm26 * 4);
  return target == image.base + kBuffRemoveRecorderCaveOffset;
}

// Android 510-538. The shared Buff-add callback is owned by phase; the
// visibility installer separately verifies its remove entry after both B04
// callback pairs have been published. Observation fallback remains bound
// independently of the native transition status.
bool install_visibility_runtime_hooks(bool shared_add_hook_installed, bool anchors_located) {
  const bool attested =
      shared_add_hook_installed && anchors_located && verify_visibility_runtime_transition_fingerprints();
  EngineImage image{};
  engine_image(&image);
  const bool recorder_installed = visibility_buff_remove_recorder_installed(image);
  g_visibility_runtime_hooks_attested.store(attested, std::memory_order_release);
  g_visibility_runtime_shared_add_hook_bound.store(attested, std::memory_order_release);
  g_visibility_runtime_remove_hook_installed.store(attested && recorder_installed, std::memory_order_release);
  visibility_refresh_installed_state();
  return g_visibility_runtime_transition_hooks_installed.load(std::memory_order_acquire);
}
