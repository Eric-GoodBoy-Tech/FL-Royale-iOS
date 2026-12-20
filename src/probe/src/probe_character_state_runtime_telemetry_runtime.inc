// Includes code adapted from FL Royale and FirstLight CR (Apache-2.0).
// Modified for the FL Royale iOS port.

// iOS port of Android native_runner/probe/character_state_runtime_telemetry.inc
// (45-214). The iOS producer measures LogicCharacter state at object+0x11c
// after the object vptr proves the LogicCharacter vtable; the ledger units
// below keep the exact allowlist, epoch and identity contract.
//
// The pinned image exposes no callback-slot ABI at the setter entry and the
// platform forbids runtime __TEXT patching, so the setter body runs on the
// measured observation edge. Its admission order is the Android one: target
// identity -> allowlist/class -> entity continuity -> state bounds -> state
// change. The differences are recorded in the CU-000448 row: the edge has no
// setter argument (requestedState is the observed committed value), and
// Android's tick/caller/PF_X terms are not measurable here.
//
// Included inside probe_observe_telemetry.inc's anonymous namespace, after
// telemetry_character_card(), telemetry_make_fact() and the ring helpers.

constexpr std::int32_t kCharacterStateMinimum = 0;
constexpr std::int32_t kCharacterStateMaximum = 16;

// Android 45-60. Delegate to the aggregator's canonical nine-card predicate
// (probe_observe_telemetry.inc: telemetry_character_card). Keeping one table
// removes the duplicate switch that could drift (CU-000442).
bool character_state_card_is_allowlisted(std::int32_t card_id) {
  return telemetry_character_card(card_id);
}

// Android 62-65. Null/outside-image inputs map to 0; the arithmetic is the
// same unsigned subtraction the Android g_libg_base form performs.
[[maybe_unused]] std::uint64_t character_state_caller_offset(std::uint64_t address, std::uint64_t image_base) {
  if (address == 0 || image_base == 0 || address < image_base) return 0;
  return address - image_base;
}

// Android 67-69.
void begin_character_state_runtime_epoch(std::uint64_t generation, std::uint64_t state_epoch) {
  observationEvents().character_ring.begin(generation, state_epoch);
}

// Android 71-73.
void reject_character_state_record(std::uint64_t generation, std::uint64_t state_epoch) {
  observationEvents().character_ring.reject(generation, state_epoch);
}

// Android 75-77.
[[maybe_unused]] std::uint64_t publish_character_state_record(TelemetryCharacterEvent record) {
  return telemetry_ring_publish_record(observationEvents().character_ring, record.generation, record.state_epoch, record);
}

// Android 79-84. Android requires `validated && present` on both sides. The
// iOS TelemetryFact now carries both flags: telemetry_make_fact() sets
// validated for every ObjectView the collector already validated, so this is
// the same identity test rather than a presence/nonzero-id proxy.
[[maybe_unused]] bool same_character_state_entity(const TelemetryFact &before, const TelemetryFact &after) {
  return before.validated && before.present && after.validated && after.present &&
         before.native_object_id == after.native_object_id && before.owner == after.owner &&
         before.object_index == after.object_index && before.secondary_index == after.secondary_index &&
         before.card_id == after.card_id && before.object_kind == after.object_kind;
}

// Android 86-163 (exact admission). The edge is admitted only when every
// Android `exact` term that is measurable from two consecutive observations
// holds: active capture context (the caller only invokes this from
// telemetry_observe_capture), allowlisted card, object_kind 5, the same entity
// on both sides and bounded previous/requested states. `validated` on the
// facts is the collector's validation, the same byte Android reads.
// A reused native id whose card/owner/index changed fails entity continuity
// and is rejected instead of inheriting stale state (CU-000447/CU-000448).
//
// Recorded divergences from Android rather than hidden ones: Android also
// requires `context.tick >= 0`, `caller != 0` and PF_X on the caller address.
// This edge receives neither a capture tick nor a return address, so those
// three terms are dropped (disclosed in the CU-000448 row). Android's
// post-call commit equality is vacuous here: the sole caller passes
// `requested_state = object.character_state`, so no separate check is made.
bool character_state_admission_holds(const ObjectView &object, const TelemetryPreviousObject &previous,
                                     std::int32_t requested_state) {
  if (!object.character_state_known || !previous.state_ok) return false;
  if (!character_state_card_is_allowlisted(object.card_id) || object.object_kind != 5) return false;
  // Android requires `native_object_id != 0` over a std::int32_t, so negative
  // ids are admissible there; `== 0` keeps that parity (`<= 0` would not).
  if (object.native_object_id == 0 || object.owner < 0 || object.owner > 1) return false;
  if (!same_character_state_entity(previous.last_fact, telemetry_make_fact(object))) return false;
  if (previous.character_state < kCharacterStateMinimum || previous.character_state > kCharacterStateMaximum ||
      requested_state < kCharacterStateMinimum || requested_state > kCharacterStateMaximum) {
    return false;
  }
  return true;
}

// Android :135-139: after a successful exact admission, a request that equals
// the committed state returns from f18654 without consuming a sequence and is
// NOT counted as rejected. Every other failed admission is rejected.
bool character_state_is_no_transition(const ObjectView &object, const TelemetryPreviousObject &previous) {
  return character_state_admission_holds(object, previous, object.character_state) &&
         previous.character_state == object.character_state;
}

bool character_state_setter_hook(const ObjectView &object, const TelemetryPreviousObject &previous,
                                 std::int32_t requested_state) {
  if (!character_state_admission_holds(object, previous, requested_state)) return false;
  // Android then re-checks `committed == requested` after the original setter.
  // On this edge requested_state is passed in as the already-observed committed
  // value (probe_observe_telemetry.inc:783), so that term is a tautology and is
  // not restated as evidence.
  return previous.character_state != object.character_state;
}

// One anchor of the Android hook table. `function`/`code_site` anchors must be
// executable code; base-relative `vtable_offset` anchors must be mapped data;
// only a known object-relative `field_offset` anchor is accepted as numeric
// (not an image address, so only its value is attested). Unknown kinds -- `""`
// for an unresolved anchor, `scan_result`, `nullptr` -- are rejected instead of
// defaulting to numeric-only. Prologue bytes are deliberately not compared:
// the generated offset table states that Android prologue fingerprints are not
// an iOS criterion.
bool character_state_anchor_is_usable(const char *anchor) {
  std::uint64_t offset = 0;
  if (anchor == nullptr || !telemetry_anchor_value(anchor, &offset) || offset == 0) return false;
  const char *kind = offset_kind(anchor);
  const bool is_code = kind != nullptr && (std::strcmp(kind, "function") == 0 || std::strcmp(kind, "code_site") == 0);
  const bool is_image_data = kind != nullptr && std::strcmp(kind, "vtable_offset") == 0;
  const bool is_field = kind != nullptr && std::strcmp(kind, "field_offset") == 0;
  if (!is_code && !is_image_data) return is_field;
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  bool mapped = false, readable = false, executable = false;
  if (!address_region_facts(image.base + offset, &mapped, &readable, nullptr, &executable)) return false;
  if (!mapped || !readable) return false;
  return !is_code || executable;
}

// Android 201-205. Android pins the libg SHA-256/build-id and verifies the
// 16-byte setter prologue of the hook table at that exact build. There is no
// libg on iOS: the engine is the main executable, so the same two layers are
// built from the pinned iOS evidence (the accepted CU-000440 pattern):
//   * build identity: the main executable LC_UUID 106634aa...;
//   * hook table: kStateSetterOffset resolves to the pinned iOS RVA 0x60bb58
//     and its first 16 bytes equal the prologue measured in the pinned image.
// The prologue below was read from the pinned executable at file offset
// 0x60bb58 (__TEXT fileoff == 0, i.e. link-time offset); the stock and the
// g7-visible-play images carry identical bytes.
//
// The four structural anchors remain as an additional iOS layer: each must
// resolve with a known evidence kind and its image address must sit in a
// readable (and, for code, executable) region.
//
// Coverage note: the publish path requires `kCanonicalCharacterStateHook`
// (probe_observe_telemetry.inc:785) but that anchor is absent from
// `kCharacterStateAnchors` (:1151-1156) and from this four-anchor list, so
// ring attestation can pass while admitted edges are rejected. Recorded as a
// B-36/B-39 integration item (CU-000450/CU-000451).
bool verify_character_state_hook_fingerprint() {
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  if (std::strcmp(image.uuid, "106634aaa96e4e05946af30a92b1ef84") != 0) return false;
  std::uint64_t setter_offset = 0;
  if (!telemetry_anchor_value("kStateSetterOffset", &setter_offset) || setter_offset == 0) return false;
  const std::uint64_t setter = image.base + setter_offset;
  bool mapped = false, readable = false, executable = false;
  if (!address_region_facts(setter, &mapped, &readable, nullptr, &executable)) return false;
  if (!mapped || !readable || !executable) return false;
  static constexpr std::uint8_t kStateSetterPrologue[16] = {
      0xff, 0x03, 0x03, 0xd1, 0x09, 0x6d, 0x35, 0x14,
      0xfa, 0x67, 0x07, 0xa9, 0xf8, 0x5f, 0x08, 0xa9,
  };
  std::uint8_t observed[16] = {};
  if (!read_bytes(setter, observed, sizeof(observed))) return false;
  // telemetry-3 SITES[30] rewrites [4,8) into the build-time `b state cave`.
  // [0,4) and [8,16) stay exact; the stale [4,8) constant is not compared.
  for (std::size_t index = 0; index < sizeof(observed); ++index) {
    if (index >= 4 && index < 8) continue;
    if (observed[index] != kStateSetterPrologue[index]) return false;
  }
  static const char *const kAnchors[] = {
      "kStateSetterOffset",
      "kChangeGameObjectDataExecuteOffset",
      "kChangeGameObjectDataVtableOffset",
      "kCharacterStateFieldOffset",
  };
  for (const char *anchor : kAnchors) {
    if (!character_state_anchor_is_usable(anchor)) return false;
  }
  return true;
}

// CU-000451: the installed bit is the SITES[30] build-time recorder stamp
// (entry 0x60bb58, stub 0x14356ce9 -> cave 0x1366f00), not attestation alone.
bool install_character_state_runtime_hook_leg() {
  if (!verify_character_state_hook_fingerprint()) return false;
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  std::uint32_t stub_word = 0;
  if (!read_u32(image.base + 0x60bb58 + 4, &stub_word) || stub_word != 0x14356ce9u) return false;
  std::int64_t imm26 = static_cast<std::int64_t>(stub_word & 0x03ffffffu);
  if ((imm26 & 0x02000000) != 0) imm26 -= 0x04000000;
  const std::uint64_t branch_pc = image.base + 0x60bb58 + 4;
  const std::uint64_t target =
      static_cast<std::uint64_t>(static_cast<std::int64_t>(branch_pc) + imm26 * 4);
  return target == image.base + 0x1366f00;
}
