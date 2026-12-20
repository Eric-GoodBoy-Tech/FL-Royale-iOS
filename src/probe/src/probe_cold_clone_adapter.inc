// ============================================================================
// Cold-clone research adapter -- iOS body.
//
// Faithful port of FL-Royale/baseline/native_runner/probe/cold_clone_adapter.inc
//   namespace clone_adapter       :3-172
//   run_cold_clone_on_frame       :186-258
//   cold_clone_owner_update       :262-282
//   install_cold_clone_owner_hook :283-301
//
// INCLUSION CONTEXT (integration dependency, recorded in report_cold.md):
//   include inside `namespace crprobe` in probe_engine_bridge.cpp, after the
//   primitive block and after the two sibling headers, e.g.
//       #include "probe_cold_clone_adapter.h"     // global scope
//       ...
//       namespace crprobe {
//       #include "probe_cold_player_scene.inc"
//       #include "probe_cold_home_scene.inc"
//       #include "probe_cold_clone_adapter.inc"
//       ...
//   Required symbols (all already in probe_engine_bridge.cpp / .h):
//     read_bytes read_u8 read_u32 read_u64 address_region_facts
//     address_executable engine_image engine_identity engine_match_state
//     offset_lookup offset_kind offset_status g_probe_dt_zero
//     probe_resolve_hand_request probe_format_deploy probe_inject_command_json
//     kProbeCommandAgeTicks buildtime_patch::* CRPROBE_LOGI/CRPROBE_LOGE
//     crprobe_call5 crprobe_call_x8_arg crprobe_call_x8_arg3
//   Required sibling units (same deliverable):
//     crprobe::cold_player::sample_cold_player_scene()
//     crprobe::cold_player::start_cold_player_scene()
//     crprobe::cold_player::install_cold_scene_authority()
//     crprobe::cold_home::start_cold_home_scene()
//     crprobe::cold_home::install_cold_home_update()
//
// Platform statement: the Android block is a one-shot research build that runs
// on a disposable render-owner thread with a watchdog. iOS cannot write
// __TEXT at runtime; the canonical build tool instead redirects the owner


// the adapter; the unarmed stub always runs the stock body exactly once.
// Every admission failure is a logged, fail-closed `false`; nothing is
// fabricated.
// ============================================================================

// PRE-INCLUDED BY THE HOST TU (never include here: this file is textually
// included inside `namespace crprobe`): <atomic> <cstdio> <cstdlib>
// <cstring> <ctime> <pthread.h> <unistd.h>. probe_engine_bridge.cpp already
// provides all of them.

namespace resident_host {
bool validate_empty_match_streams(const char *json_text);  
}

namespace cold_clone {
namespace adapter {

// ---- Android constants (cold_clone_adapter.inc:4-9, :210, :221) ------------
constexpr std::int64_t kAdmissionWindowNs = 15000000000LL;
#if !defined(FIRSTLIGHT_LOCAL_APP)
constexpr std::size_t kMaxReplayConfigBytes = 64 * 1024;
constexpr std::size_t kMaxRequestFileBytes = 32u * 1024u * 1024u;
constexpr const char *kRequestFile = "cold_clone_steps.txt";
constexpr const char *kFixtureFile = "cold_clone.json";
#endif
// max(deadline) is not a policy here: the Android host runner force-stops the
// disposable process; iOS has no such watchdog, so the deadline is advisory and
// only reported (never used to terminate the client).

// The one admission latch. Its only writer is the owner-carrier thread that
// runs run_on_frame(); atomic keeps the read-only evidence path defined.
std::atomic<bool> admitted{false};
std::atomic<bool> resources_verified{false};
std::atomic<long> owner_tid{0};
std::atomic<std::int64_t> deadline_ns{0};

static Pins g_pins{};
static std::atomic<bool> g_pins_bound{false};
static pthread_mutex_t g_pins_bind_mutex = PTHREAD_MUTEX_INITIALIZER;
static RunFn g_runner = nullptr;
static void (*g_original_cold_owner_update)(void *, float) = nullptr;
static Pacing g_pacing{};

// ---- Android-thread / clock primitives ------------------------------------
// Android: syscall(__NR_gettid) and process_monotonic_now_ns().
long cold_thread_id() { return static_cast<long>(pthread_mach_thread_np(pthread_self())); }

std::int64_t cold_monotonic_now_ns() {
  struct timespec now = {};
  if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;
  return static_cast<std::int64_t>(now.tv_sec) * 1000000000LL + static_cast<std::int64_t>(now.tv_nsec);
}

// ---- iOS equivalents of the Android runner globals ------------------------
// g_replay_manager_getter(): the client's replay-manager root. On iOS that is
// the live singleton global (same +0x20 controller slot the bridge already
// uses); the root is not an engine call.
void *cold_singleton() {
  EngineImage image = {};
  engine_image(&image);
  std::uint64_t global_offset = 0;
  const char *gap = "";
  if (!image.located || !offset_lookup("kLiveSingletonGlobalOffset", &global_offset, &gap)) return nullptr;
  std::uint64_t root = 0;
  if (!read_u64(image.base + global_offset, &root)) return nullptr;
  return reinterpret_cast<void *>(root);
}

// g_native_worker_running: an owned/registered manager is stepping. The iOS
// probe owns a manager only after `configure`; engine_match_state() is that
// exact state and is read-only.
bool cold_worker_running() {
  MatchState state = {};
  return engine_match_state(&state) && state.valid;
}

// g_resident_mode_active / g_controlled_manager: resident multi-match and
// controlled-manager are Android runner build variants. The iOS probe never
// registers one, so the admission term is constant false -- this is a platform
// fact, not a missing read (no engine address is involved).
bool cold_resident_mode_active() { return false; }
bool cold_controlled_manager() { return false; }

// g_native_render_manager: native-render is a retained runner responsibility
// on iOS, not an absent build variant. The stock load hook publishes the real
// manager (probe_engine_bridge.cpp:20806, release under
// g_native_render_mutex), and the reference isolated() refuses admission
// while that manager is active (cold_clone_adapter.inc:11-16). Read the same
// latch: zero at process start, then non-zero from the native load; the
// reference never clears it, so a later teardown/re-entry stays refused until
// a new process. Acquire pairs with the release store; taking no lock here
// adds no lock-order edge to the admission predicate.
bool cold_native_render_manager_active() {
  return g_native_render_manager.load(std::memory_order_acquire) != 0;
}

// Admission fields: Android reads the replay-manager root at +0x30 (mode) and
// +0x48 (battle context) (cold_clone_adapter.inc:18-20). There is no generated
// anchor for those two *field* offsets, but the identical root and the same two
// fields are already decoded by the bridge for the same object graph:
//   probe_engine_bridge.cpp:4876  read_u32(singleton + 0x30)   // mode
//   probe_engine_bridge.cpp:4889  read_u64(singleton + 0x48)   // battle context
//   Android authority: cr_replay_probe.cpp:2095-2169 read_player_local_scene
// They are therefore literals here (like 0xa8/0x40/0x7c/0x80 elsewhere in this
// file), not invented offset-table entries. Failing closed on a *missing table
// name* made the predicate permanently false, which the Android body is not.
struct AdmissionFields {
  std::uint64_t mode = 0;
  std::uint64_t context = 0;
};

bool resolve_admission_fields(AdmissionFields *fields, const char **gap) {
  static const char *kNoGap = "";
  if (gap == nullptr) gap = &kNoGap;
  *gap = "";
  if (fields == nullptr) return false;
  fields->mode = 0x30;
  fields->context = 0x48;
  return true;
}

// ---- guarded object reads (Android read_object_field/process_range_is_readable)
template <class T>
T cold_field(const void *object, std::size_t offset) {
  T value{};
  if (object == nullptr) return value;
  if (!read_bytes(reinterpret_cast<std::uint64_t>(object) + offset, &value, sizeof(value))) return value;
  return value;
}

bool cold_readable(const void *pointer, std::size_t bytes) {
  if (pointer == nullptr || bytes == 0) return false;
  std::uint8_t buffer[1024] = {};
  for (std::size_t offset = 0; offset < bytes;) {
    const std::size_t chunk = bytes - offset < sizeof(buffer) ? bytes - offset : sizeof(buffer);
    if (!read_bytes(reinterpret_cast<std::uint64_t>(pointer) + offset, buffer, chunk)) return false;
    offset += chunk;
  }
  return true;
}

struct ColdVector {
  void *data = nullptr;
  std::int32_t capacity = 0;
  std::int32_t count = 0;
};

bool cold_read_vector(const void *object, std::size_t offset, std::int32_t maximum_capacity, ColdVector *out) {
  if (object == nullptr || out == nullptr || maximum_capacity < 0) return false;
  out->data = cold_field<void *>(object, offset);
  out->capacity = cold_field<std::int32_t>(object, offset + 0x08);
  out->count = cold_field<std::int32_t>(object, offset + 0x0c);
  return out->count >= 0 && out->capacity >= out->count && out->capacity <= maximum_capacity &&
         (out->count == 0 || out->data != nullptr);
}

bool cold_address_readable(std::uint64_t address) {
  bool mapped = false, readable = false;
  return address_region_facts(address, &mapped, &readable, nullptr, nullptr) && mapped && readable;
}


bool isolated() {
  if (!resources_verified || cold_thread_id() != owner_tid || cold_monotonic_now_ns() >= deadline_ns ||
      cold_worker_running() || cold_resident_mode_active() || cold_controlled_manager() ||
      cold_native_render_manager_active())
    return false;
  void *singleton = cold_singleton();
  if (!cold_readable(singleton, 0x50)) return false;
  adapter::AdmissionFields fields = {};
  const char *gap = "";
  if (!resolve_admission_fields(&fields, &gap)) return false;
  const std::int32_t mode = cold_field<std::int32_t>(singleton, fields.mode);
  return mode != 3 && mode != 4 && mode != 8 && mode != 9 &&
         cold_field<void *>(singleton, fields.context) == nullptr;
}


// point (cold_clone_adapter.inc:214-219) and retains nothing between
// attempts. engine_content_identity() is that same producer (real bundle
// bytes plus the live content predicate), so evaluate_admission() calls it
// directly. A process-wide cache would be a shorter span, not a variant.

// Android cold_clone_adapter.inc:210-221 admission comparison. The pins are
// the expected identity supplied by a host; an unbound pin is a hard failure,
// never a wildcard. This computes the predicate but does NOT arm the window
// (arm_admission_window) so callers decide when the run starts.
//

// SHA-256, which signing never rewrites. On iOS the engine is the app's main
// executable and the bundle seal rewrites its embedded signature, so the
// fixed expectation is the signature-excluded digest of the same image
// (probe_image_digest.h) - the same bytes the original covers, minus only the
// bytes code signing replaces by design. A real content change still fails
// closed; an unparsable/absent image yields no digest and stays false.
bool evaluate_admission() {
  if (!g_pins_bound.load(std::memory_order_acquire)) {
    resources_verified = false;
    return false;
  }
  EngineIdentity identity{};
  (void)engine_content_identity(&identity);
  char image_digest[65] = {};
  const bool image_digest_ok = engine_image_normalized_digest(image_digest);
  const bool engine_image_match =
      image_digest_ok && std::strcmp(image_digest, g_pins.libg_sha256) == 0;
  const bool verified = identity.content_ready && identity.content_assets_mapped && engine_image_match &&
                        std::strcmp(identity.content_fingerprint_sha256, g_pins.content_fingerprint_sha256) == 0 &&
                        std::strcmp(identity.content_assets_sha256, g_pins.content_assets_sha256) == 0;
  resources_verified.store(verified, std::memory_order_release);
  if (!verified) {
    const char *reason = !image_digest_ok ? "engine-image-digest-unavailable"
                          : !engine_image_match ? "engine-image-digest-mismatch"
                          : !identity.content_ready ? "content-not-ready"
                          : !identity.content_assets_mapped ? "content-assets-unmapped"
                          : "content-digest-mismatch";
    CRPROBE_LOGE("cold-clone admission failed: %s", reason);
  }
  return verified;
}

void arm_admission_window() {
  owner_tid = cold_thread_id();
  deadline_ns = cold_monotonic_now_ns() + kAdmissionWindowNs;
}


bool copy(const void *from, void *to, std::size_t bytes) {
  if (!cold_readable(from, bytes)) return false;
  std::memcpy(to, from, bytes);
  return true;
}


// Android: cr_call_state_snapshot(manager, result, g_state_snapshot). The iOS
// factory anchor is kStateSnapshotOffset and its ABI is the same hidden-x8
// return used by probe_create_snapshot (probe_engine_bridge.cpp:4107-4128).
void snapshot(void *manager, void **result) {
  if (result == nullptr) return;
  *result = nullptr;
  std::uint64_t factory = 0;
  const char *gap = "";
  EngineImage image = {};
  engine_image(&image);
  if (!image.located || !offset_lookup("kStateSnapshotOffset", &factory, &gap) ||
      std::strcmp(offset_kind("kStateSnapshotOffset"), "function") != 0 ||
      !address_executable(image.base + factory)) {
    CRPROBE_LOGE("cold-clone snapshot factory unavailable (%s)", gap != nullptr ? gap : "not-located");
    return;
  }
  std::uint64_t wrapper = 0;
  (void)crprobe_call_x8_arg(image.base + factory, reinterpret_cast<std::uint64_t>(manager), 0,
                            reinterpret_cast<std::uint64_t>(&wrapper));
  *result = reinterpret_cast<void *>(wrapper);
}


// cold_clone_adapter.inc:33-42. Android validates the byte-stream vtable slot
// (PF_R) and the function (PF_X) before the indirect call; iOS uses the
// equivalent region facts. No new address is introduced: the slot offsets are
// the engine's own vtable layout, checked before use.
using ByteStreamReadValue = std::int32_t (*)(void *);

std::int32_t primitive(void *stream, std::size_t offset) {
  if (!cold_readable(stream, 8)) return -1;
  void *table = cold_field<void *>(stream, 0);
  // Android libg_address_has_segment_flags(table, offset + 8, PF_R) checks the
  // whole [table, table+offset+8) range, not the address one past the slot.
  if (!cold_readable(table, offset + 8)) return -1;
  void *fn = cold_field<void *>(table, offset);
  if (!address_executable(reinterpret_cast<std::uint64_t>(fn))) return -1;
  return reinterpret_cast<ByteStreamReadValue>(fn)(stream);
}

std::int32_t read_byte(void *stream) { return primitive(stream, 0x150); }
std::int32_t read_boolean(void *stream) { return primitive(stream, 0xe0); }


// Player geometry: the Android adapter uses the runner's PlayerStateView. The
// iOS runner field anchors are resolved by name (kLiveWorldPlayerArrayOffset,
// kLiveWorldPlayerStride, kLiveWorldIdentityArrayOffset,
// kLiveIdentityAccountIdHigh/LowOffset, kLiveWorldDeckArrayOffset,
// kLiveDeckSlotVectorOffset, kLivePlayerHandVectorOffset,
// kLivePlayerHandCountOffset, kLivePlayerElixirRawFieldOffset).
struct PlayerView {
  void *player = nullptr;
  void *identity = nullptr;
  void *deck = nullptr;
  std::uint32_t account_id_high = 0;
  std::uint32_t account_id_low = 0;
  ColdVector deck_slots{};
  ColdVector hand{};
  std::int32_t elixir_raw = 0;
};

bool read_player_view(void *world, int owner, PlayerView *out) {
  if (world == nullptr || out == nullptr || owner < 0 || owner > 1) return false;
  std::uint64_t players = 0, stride = 0, identities = 0, high = 0, low = 0, deck_array = 0,
                deck_vector = 0, hand_vector = 0, hand_count = 0, elixir = 0;
  const char *gap = "";
  if (!offset_lookup("kLiveWorldPlayerArrayOffset", &players, &gap) ||
      !offset_lookup("kLiveWorldPlayerStride", &stride, &gap) ||
      !offset_lookup("kLiveWorldIdentityArrayOffset", &identities, &gap) ||
      !offset_lookup("kLiveIdentityAccountIdHighOffset", &high, &gap) ||
      !offset_lookup("kLiveIdentityAccountIdLowOffset", &low, &gap) ||
      !offset_lookup("kLiveWorldDeckArrayOffset", &deck_array, &gap) ||
      !offset_lookup("kLiveDeckSlotVectorOffset", &deck_vector, &gap) ||
      !offset_lookup("kLivePlayerHandVectorOffset", &hand_vector, &gap) ||
      !offset_lookup("kLivePlayerHandCountOffset", &hand_count, &gap) ||
      !offset_lookup("kLivePlayerElixirRawFieldOffset", &elixir, &gap))
    return false;
  const std::uint64_t root = reinterpret_cast<std::uint64_t>(world);
  std::uint64_t player = 0, identity = 0, deck = 0;
  if (!read_u64(root + players + static_cast<std::uint64_t>(owner) * stride, &player) || player == 0) return false;
  if (!read_u64(root + identities + static_cast<std::uint64_t>(owner) * stride, &identity) || identity == 0)
    return false;
  if (!read_u64(root + deck_array + static_cast<std::uint64_t>(owner) * 8, &deck) || deck == 0) return false;
  out->player = reinterpret_cast<void *>(player);
  out->identity = reinterpret_cast<void *>(identity);
  out->deck = reinterpret_cast<void *>(deck);
  if (!read_u32(identity + high, &out->account_id_high) || !read_u32(identity + low, &out->account_id_low))
    return false;
  // Android read_player_state:3049 caps the deck vector at kMaxDeckCards=32 (not 8).
  if (!cold_read_vector(reinterpret_cast<void *>(deck), deck_vector, 32, &out->deck_slots)) return false;
  if (out->deck_slots.count != 0 && !cold_readable(out->deck_slots.data, out->deck_slots.count * sizeof(void *)))
    return false;
  /* hand vector lives on the player, Android p.hand */
  out->hand.data = cold_field<void *>(out->player, hand_vector);
  out->hand.capacity = cold_field<std::int32_t>(out->player, hand_vector + 8);
  out->hand.count = cold_field<std::int32_t>(out->player, hand_count);
  out->elixir_raw = cold_field<std::int32_t>(out->player, elixir);
  // Android read_player_state:3050 caps the hand vector at kMaxHandCards=16.
  return out->hand.count >= 0 && out->hand.capacity >= out->hand.count && out->hand.capacity <= 16 &&
         (out->hand.count == 0 || out->hand.data != nullptr);
}

// Android read_card_state(..., build_selection=true) L3092-3113: the selection

// twin documented at probe_engine_bridge.cpp:3549-3562). The builder returns
// three words through x8: {card_data, secondary_data, packed}.
struct ColdCardView {
  void *battle_deck_slot = nullptr;
  void *card_data = nullptr;
  std::int32_t card_id = 0;
  std::int32_t command_card_id = 0;
  std::int32_t card_parameter = 0;
  std::int32_t cost = 0;
  bool selection_valid = false;
};

bool read_card_selection(void *world, int owner, int slot, ColdCardView *out) {
  if (out == nullptr || slot < 0) return false;
  EngineImage image = {};
  engine_image(&image);
  std::uint64_t builder = 0;
  std::uint64_t card_id_off = 0;
  const char *gap = "";
  if (!image.located || !offset_lookup("kCardSelectionBuildOffset", &builder, &gap) ||
      !offset_lookup("kLiveCardDataCardIdOffset", &card_id_off, &gap) || !address_executable(image.base + builder))
    return false;
  PlayerView player = {};
  if (!read_player_view(world, owner, &player) || slot >= player.deck_slots.count) return false;
  void *battle_deck_slot = static_cast<void **>(player.deck_slots.data)[slot];
  if (!cold_readable(battle_deck_slot, 0x20)) return false;
  void *card_data = cold_field<void *>(battle_deck_slot, 0x10);
  if (!cold_readable(card_data, 0x44)) return false;
  out->battle_deck_slot = battle_deck_slot;
  out->card_data = card_data;
  out->card_id = cold_field<std::int32_t>(card_data, card_id_off);
  out->command_card_id = out->card_id;
  std::uint64_t selection[3] = {0, 0, 0};
  (void)crprobe_call_x8_arg3(image.base + builder, reinterpret_cast<std::uint64_t>(battle_deck_slot),
                             reinterpret_cast<std::uint64_t>(player.player), 0,
                             reinterpret_cast<std::uint64_t>(selection));
  if (reinterpret_cast<void *>(selection[0]) != card_data) return false;
  const std::uint32_t packed = static_cast<std::uint32_t>(selection[2] & 0xffffffffu);
  const std::int32_t encoded_slot = static_cast<std::int32_t>((packed >> 22) & 0x3fU) - 1;
  if (encoded_slot != slot) return false;
  const std::int32_t form_code = static_cast<std::int32_t>(packed & 0x0fU);
  if (form_code == 0 && selection[1] != 0) {
    if (!cold_readable(reinterpret_cast<void *>(selection[1]), 0x44)) return false;
    const std::int32_t secondary = cold_field<std::int32_t>(reinterpret_cast<void *>(selection[1]), card_id_off);
    if (secondary <= 0) return false;
    out->command_card_id = secondary;
  }
  out->card_parameter = static_cast<std::int32_t>(packed);
  out->cost = static_cast<std::int32_t>(packed >> 28);
  out->selection_valid = true;
  return true;
}

// Android read_hitpoints (cr_replay_probe.cpp:4629-4651): the hitpoint
// component is slot 2 of the object's component vector and must back-link to
// the object; hp/max are +0x10/+0x14.
bool read_hitpoints(const void *object, std::int32_t *hitpoints, std::int32_t *maximum) {
  if (object == nullptr || hitpoints == nullptr || maximum == nullptr) return false;
  const std::uint64_t components = cold_field<std::uint64_t>(object, 0x18);
  const std::int32_t capacity = cold_field<std::int32_t>(object, 0x20);
  const std::int32_t count = cold_field<std::int32_t>(object, 0x24);
  // Android read_hitpoints:4629-4651 requires the vector to hold slot 2
  // (count <= 2 is a hard failure) as well as component[2]->owner == object.
  if (components == 0 || count <= 2 || count < 0 || capacity < count || capacity > 64) return false;
  std::uint64_t slot_address = 0;
  if (!read_u64(components + 2 * 8, &slot_address) || slot_address == 0) return false;
  std::uint64_t backlink = 0;
  if (!read_u64(slot_address + 0x08, &backlink) || backlink != reinterpret_cast<std::uint64_t>(object)) return false;
  std::uint32_t hp = 0, hp_max = 0;
  std::uint64_t hp_off = 0, max_off = 0;
  const char *gap = "";
  if (!offset_lookup("kEntityHpFieldOffset", &hp_off, &gap) ||
      !offset_lookup("kEntityMaxHpFieldOffset", &max_off, &gap))
    return false;
  if (!read_u32(slot_address + hp_off, &hp) || !read_u32(slot_address + max_off, &hp_max)) return false;
  *hitpoints = static_cast<std::int32_t>(hp);
  *maximum = static_cast<std::int32_t>(hp_max);
  return *maximum >= 0;
}

bool semantic(void *manager, std::uint64_t *digest) {
  if (digest == nullptr || !cold_readable(manager, 0x230)) return false;
  void *world = cold_field<void *>(manager, 0xa8);
  if (!cold_readable(world, 0x300)) return false;
  std::uint64_t value = 1469598103934665603ULL;
  // Cold-clone_adapter.inc:50-52 -- anonymous FNV-1a mix lambda.
  const auto mix = [&](std::uint32_t word) {
    for (int i = 0; i != 4; ++i) {
      value ^= (word >> (i * 8)) & 255;
      value *= 1099511628211ULL;
    }
  };
  constexpr int expected_cards[8] = {26000000, 26000001, 26000005, 28000001,
                                     28000000, 26000003, 26000014, 26000018};
  for (int owner = 0; owner != 2; ++owner) {
    void *player = cold_field<void *>(world, 0xe0 + owner * 8);
    void *identity = cold_field<void *>(world, 0x30 + owner * 8);
    void *deck = cold_field<void *>(world, 0x88 + owner * 8);
    if (!cold_readable(player, 0x300) || !cold_readable(identity, 8) || !cold_readable(deck, 0x30)) return false;
    PlayerView p = {};
    if (!read_player_view(world, owner, &p) || p.account_id_high != 0 ||
        p.account_id_low != static_cast<unsigned>(owner + 1) || p.deck_slots.count != 8 || p.hand.count != 4 ||
        p.elixir_raw < 0 || p.elixir_raw > 10000000 || !cold_readable(p.deck_slots.data, 64) ||
        !cold_readable(p.hand.data, 16))
      return false;
    mix(p.account_id_high);
    mix(p.account_id_low);
    mix(static_cast<std::uint32_t>(p.elixir_raw));
    for (int slot = 0; slot != 8; ++slot) {
      void *card_slot = static_cast<void **>(p.deck_slots.data)[slot];
      if (!cold_readable(card_slot, 0x20)) return false;
      void *card = cold_field<void *>(card_slot, 0x10);
      if (!cold_readable(card, 0x44)) return false;
      ColdCardView c = {};
      if (!read_card_selection(world, owner, slot, &c) || c.card_id != expected_cards[slot] || !c.selection_valid)
        return false;
      mix(static_cast<std::uint32_t>(c.card_id));
      mix(static_cast<std::uint32_t>(c.command_card_id));
      mix(static_cast<std::uint32_t>(c.card_parameter));
      mix(static_cast<std::uint32_t>(c.cost));
    }
    for (int i = 0; i != 4; ++i) {
      const int slot = static_cast<int *>(p.hand.data)[i];
      if (slot < 0 || slot >= 8) return false;
      mix(static_cast<std::uint32_t>(slot));
      mix(static_cast<std::uint32_t>(expected_cards[slot]));
    }
  }
  void *objects = cold_field<void *>(manager, 0x40);
  if (!cold_readable(objects, 0x18)) return false;
  ColdVector v = {};
  if (!cold_read_vector(objects, 8, 128, &v) || v.count != 6 ||
      !cold_readable(v.data, static_cast<std::size_t>(v.count) * 8))
    return false;
  std::uint32_t seen = 0;
  std::uint64_t native_id_off = 0, owner_off = 0;
  const char *gap = "";
  if (!offset_lookup("kLiveEntityNativeObjectIdOffset", &native_id_off, &gap) ||
      !offset_lookup("kLiveEntityOwnerOffset", &owner_off, &gap))
    return false;
  for (int index = 0; index != v.count; ++index) {
    void *object = static_cast<void **>(v.data)[index];
    std::int32_t hp = 0, maximum = 0;
    if (!cold_readable(object, 0xb0)) return false;
    const std::uint32_t native_object_id = cold_field<std::uint32_t>(object, native_id_off);
    const std::int32_t entity_owner = cold_field<std::int32_t>(object, owner_off);
    if (native_object_id < 5000000 || native_object_id > 5000005 || entity_owner < 0 || entity_owner > 1 ||
        !read_hitpoints(object, &hp, &maximum) || hp <= 0 || hp != maximum)
      return false;
    const std::uint32_t bit = 1u << (native_object_id - 5000000);
    if (seen & bit) return false;
    seen |= bit;
    mix(native_object_id);
    mix(static_cast<std::uint32_t>(entity_owner));
    mix(static_cast<std::uint32_t>(hp));
    mix(static_cast<std::uint32_t>(maximum));
    mix(static_cast<std::uint32_t>(cold_field<std::int32_t>(object, 0x7c)));
    mix(static_cast<std::uint32_t>(cold_field<std::int32_t>(object, 0x80)));
  }
  if (seen != 63) return false;
  *digest = value;
  return true;
}


// Templated so the research Report (firstlight::cold_clone::Report) and the
// mirrored crprobe::cold_clone::Report both bind without a type dependency.
template <class Report>
void progress(const Report &r) {
  CRPROBE_LOGI("cold-clone stage=%u code=%u sourceTick=%d restoredTick=%d finalTick=%d sourceState=%d "
               "restoredState=%d worldState=%d bytes=%u consumed=%d aux=%d sourceDigest=%llu restoredDigest=%llu "
               "sourceDestroyed=%d cleanup=%d",
               static_cast<unsigned>(r.stage), static_cast<unsigned>(r.code), r.source_tick, r.restored_tick,
               r.final_tick, r.source_manager_state, r.restored_manager_state, r.world_state, r.payload_bytes,
               r.consumed_bytes, r.stream_aux_1c, static_cast<unsigned long long>(r.source_digest),
               static_cast<unsigned long long>(r.restored_digest), r.source_destroyed ? 1 : 0,
               r.cleaned_up ? 1 : 0);
}

// ---- engine call helpers (Android g_game_state_* globals) ------------------
std::int32_t cold_tick(void *manager) {
  std::uint64_t offset = 0;
  const char *gap = "";
  if (!offset_lookup("kManagerTickFieldOffset", &offset, &gap)) return -1;
  return cold_field<std::int32_t>(manager, offset);
}

bool cold_step_target(std::uint64_t *target) {
  std::uint64_t step = 0;
  const char *gap = "";
  EngineImage image = {};
  engine_image(&image);
  if (!image.located || !offset_lookup("kGameStateStepOffset", &step, &gap) ||
      std::strcmp(offset_kind("kGameStateStepOffset"), "function") != 0 ||
      !address_executable(image.base + step))
    return false;
  *target = image.base + step;
  return true;
}

void cold_step(void *manager) {
  std::uint64_t step = 0;
  if (!cold_step_target(&step)) return;
  (void)crprobe_call5(step, reinterpret_cast<std::uint64_t>(manager), 0, 0, 0, 0);
}


// Android resolve_hand_deploy_request / format_deploy_command /
// inject_logic_command map to the iOS runner helpers declared in
// probe_engine_bridge.cpp:1175-1179 (probe_resolve_hand_request,
// probe_format_deploy, probe_inject_command_json) and kLiveCommandAgeTicks maps
// to kProbeCommandAgeTicks (constexpr 20).
bool exercise_commands(void *manager) {
  std::uint64_t step_target = 0;
  if (!cold_step_target(&step_target)) return false;  // no step entry: never spin
  while (cold_tick(manager) < 100) {
    if (!isolated()) return false;
    cold_step(manager);
  }
  void *world = cold_field<void *>(manager, 0xa8);
  void *queue = cold_field<void *>(manager, 0x38);
  // Android cold_clone_adapter.inc:135 reads the queue count field directly
  // (queue+0x14); the count read is part of the body, not an optional anchor
  // gate, so no offset_lookup stands between the body and the original read.
  const char *gap = "";
  for (int owner = 0; owner != 2; ++owner) {
    PlayerView before = {};
    if (!read_player_view(world, owner, &before)) return false;
    ProbeDeployRequest deploy = {};
    int selected_hand = -1;
    for (int hand = 0; hand != 4; ++hand) {
      const char *reason = "";
      if (probe_resolve_hand_request(reinterpret_cast<std::uint64_t>(manager), owner, hand, 3500,
                                     owner == 0 ? 10000 : 22000, &deploy, &reason) &&
          deploy.root_card_id / 1000000 == 26 &&
          deploy.cost * 10000 <= static_cast<std::int32_t>(before.elixir_raw)) {
        selected_hand = hand;
        break;
      }
    }
    if (selected_hand < 0) return false;
    const int before_slot = static_cast<int *>(before.hand.data)[selected_hand];
    const int tick = cold_tick(manager);
    char command[1024] = {};
    if (!probe_format_deploy(deploy, tick, command, sizeof(command))) return false;
    const char *inject_reason = "";
    if (!probe_inject_command_json(reinterpret_cast<std::uint64_t>(manager), command, &inject_reason))
      return false;
    const int enqueued = cold_field<int>(queue, 0x14);
    int consumed_tick = -1;
    int hand_cycle_tick = -1;
    PlayerView after = {};
    for (int step = 0; step != 45; ++step) {
      if (!isolated()) return false;
      cold_step(manager);
      if (!read_player_view(world, owner, &after)) return false;
      if (consumed_tick < 0 && cold_field<int>(queue, 0x14) == 0 && after.elixir_raw < before.elixir_raw)
        consumed_tick = cold_tick(manager);
      if (hand_cycle_tick < 0 && static_cast<int *>(after.hand.data)[selected_hand] != before_slot)
        hand_cycle_tick = cold_tick(manager);
    }
    if (!read_player_view(world, owner, &after)) return false;
    void *objects = cold_field<void *>(manager, 0x40);
    ColdVector v = {};
    if (!cold_read_vector(objects, 8, 512, &v)) return false;
    std::uint64_t owner_off = 0;
    if (!offset_lookup("kLiveEntityOwnerOffset", &owner_off, &gap)) return false;
    int matching = 0;
    for (int index = 0; index < v.count; ++index) {
      void *object = static_cast<void **>(v.data)[index];
      if (!cold_readable(object, 0xb0)) continue;
      if (cold_field<int>(object, owner_off) != owner || cold_field<int>(object, 0xac) < 0) continue;
      if (cold_field<int>(object, 0xac) == deploy.root_card_id) ++matching;
    }
    CRPROBE_LOGI("cold-clone command owner=%d card=%d cost=%d queued=%d enqueueTick=%d consumedTick=%d "
                 "handCycleTick=%d finalTick=%d elixirBefore=%d elixirAfter=%d handChanged=%d matchingTroops=%d "
                 "queueRemaining=%d",
                 owner, deploy.root_card_id, deploy.cost, enqueued, tick, consumed_tick, hand_cycle_tick,
                 cold_tick(manager), before.elixir_raw, after.elixir_raw,
                 static_cast<int *>(after.hand.data)[selected_hand] != before_slot, matching,
                 cold_field<int>(queue, 0x14));
    if (enqueued != 1 || consumed_tick != tick + static_cast<int>(kProbeCommandAgeTicks) + 1 ||
        hand_cycle_tick < 0 || after.elixir_raw >= before.elixir_raw || matching < 1)
      return false;
  }
  CRPROBE_LOGI("cold-clone two-owner-commands passed=1");
  return true;
}

}  // namespace adapter

// C04: the live-frame admission point. Android runs this inside
// run_cold_clone_on_frame (cold_clone_adapter.inc:210-226) on the same

// start into the pump but left the predicate in the research-only branch,
// so isolated() could never be true on the live path. This does not bypass
// anything: unbound pins / missing content identity stay false.

// ---- runner / pins / pacing bindings --------------------------------------
bool bind_runner(RunFn run) {
  if (run == nullptr) return false;
  if (adapter::g_runner != nullptr) return adapter::g_runner == run;
  adapter::g_runner = run;
  return true;
}

bool bind_pins(const Pins &pins) {
  if (pins.libg_sha256[0] == '\0' || pins.content_fingerprint_sha256[0] == '\0' ||
      pins.content_assets_sha256[0] == '\0')
    return false;
  pthread_mutex_lock(&adapter::g_pins_bind_mutex);
  bool accepted = true;
  if (adapter::g_pins_bound.load(std::memory_order_relaxed)) {
    const Pins &bound = adapter::g_pins;
    accepted = std::strcmp(bound.libg_sha256, pins.libg_sha256) == 0 &&
               std::strcmp(bound.content_fingerprint_sha256, pins.content_fingerprint_sha256) == 0 &&
               std::strcmp(bound.content_assets_sha256, pins.content_assets_sha256) == 0;
  } else {
    adapter::g_pins = pins;
    adapter::g_pins_bound.store(true, std::memory_order_release);
  }
  pthread_mutex_unlock(&adapter::g_pins_bind_mutex);
  return accepted;
}



// it read from its own runner identity record; this entry validates the shape
// (64 lowercase hex) and calls bind_pins, so the process keeps one pin store and
// one admission predicate. A malformed digest is refused exactly like an empty
// field: resources_verified stays false and the cold-clone start stays blocked.
extern "C" __attribute__((visibility("default"))) int crprobe_host_local_bind_pins(
    const char *libg_sha256, const char *content_fingerprint_sha256,
    const char *content_assets_sha256) {
  auto is_lower_hex64 = [](const char *value) {
    if (value == nullptr) return false;
    for (int index = 0; index < 64; ++index) {
      const char character = value[index];
      if (!((character >= '0' && character <= '9') || (character >= 'a' && character <= 'f')))
        return false;
    }
    return value[64] == '\0';
  };
  if (!is_lower_hex64(libg_sha256) || !is_lower_hex64(content_fingerprint_sha256) ||
      !is_lower_hex64(content_assets_sha256))
    return -1;
  Pins pins{};
  std::snprintf(pins.libg_sha256, sizeof(pins.libg_sha256), "%s", libg_sha256);
  std::snprintf(pins.content_fingerprint_sha256, sizeof(pins.content_fingerprint_sha256), "%s",
                content_fingerprint_sha256);
  std::snprintf(pins.content_assets_sha256, sizeof(pins.content_assets_sha256), "%s",
                content_assets_sha256);
  return bind_pins(pins) ? 0 : -1;
}

bool bind_owner_update_original(void (*original)(void *, float)) {
  if (original == nullptr) return false;
  if (adapter::g_original_cold_owner_update != nullptr) return adapter::g_original_cold_owner_update == original;
  adapter::g_original_cold_owner_update = original;
  return true;
}

bool bind_pacing(const Pacing &pacing) {
  adapter::g_pacing = pacing;
  // Every original gate must be bound: the background clamp, the second gate's
  // running/manager/result predicates, the mailbox service and its backlog.
  return pacing.backgrounded != nullptr && pacing.queued_frames != nullptr &&
         pacing.running != nullptr && pacing.manager_present != nullptr &&
         pacing.result_shown != nullptr && pacing.process_commands != nullptr;
}

namespace adapter {

// ---- file I/O (Android read_text_file/kRequest/kFixture) -------------------
// iOS has no /data/data/<package>/files. The directory is explicitly supplied
// by the caller (canonical harness path) and never invented.
const char *cold_clone_directory() {
  const char *dir = std::getenv("CRPROBE_COLD_CLONE_DIR");
  return (dir != nullptr && dir[0] != '\0') ? dir : "/tmp/crprobe-cold-clone";
}

bool cold_path(const char *name, char *out, std::size_t capacity) {
  const int written = std::snprintf(out, capacity, "%s/%s", cold_clone_directory(), name);
  return written > 0 && static_cast<std::size_t>(written) < capacity;
}

bool read_text_file(const char *path, char **data_out, std::size_t *size_out, std::size_t maximum_size) {
  if (path == nullptr || data_out == nullptr || size_out == nullptr) return false;
  *data_out = nullptr;
  *size_out = 0;
  FILE *file = std::fopen(path, "rb");
  if (file == nullptr) return false;
  if (std::fseek(file, 0, SEEK_END) != 0) {
    std::fclose(file);
    return false;
  }
  const long length = std::ftell(file);
  if (length < 0 || static_cast<std::uint64_t>(length) > maximum_size || std::fseek(file, 0, SEEK_SET) != 0) {
    std::fclose(file);
    return false;
  }
  const std::size_t size = static_cast<std::size_t>(length);
  char *data = static_cast<char *>(std::malloc(size + 1));
  if (data == nullptr) {
    std::fclose(file);
    return false;
  }
  const std::size_t read_bytes = size == 0 ? 0 : std::fread(data, 1, size, file);
  std::fclose(file);
  if (read_bytes != size) {
    std::free(data);
    return false;
  }
  data[size] = '\0';
  *data_out = data;
  *size_out = size;
  return true;
}

bool inspect_content_runtime() {
  
  // (cr_replay_probe.cpp:913-934: holder -> +0x20 -> context+0x6e8 == 1), not
  // the attestation record.  C04 had this call point consume the cached
  // identity and AND the reported content_assets_mapped field, which made the
  // frame gate stricter than the unit it stands for.  The predicate is the
  // ported body probe_content_runtime; the reported fields stay on the
  // attestation/status surface.
  bool ready = false;
  const char *error = "ok";
  (void)probe_content_runtime(nullptr, nullptr, &ready, &error);
  return ready;
}

void release_json_object(void *object) {
  if (object == nullptr) return;
  std::uint64_t vtable = 0;
  if (!read_u64(reinterpret_cast<std::uint64_t>(object), &vtable) || vtable == 0) return;
  std::uint64_t release = 0;
  if (!read_u64(vtable + 8, &release) || !address_executable(release)) return;
  (void)crprobe_call5(release, reinterpret_cast<std::uint64_t>(object), 0, 0, 0, 0);
}

// Android g_game_state_context_a(): two-hop read of the context holder.
void *game_state_context_a() {
  EngineImage image = {};
  engine_image(&image);
  std::uint64_t holder_offset = 0, second_hop = 0;
  const char *gap = "";
  if (!image.located || !offset_lookup("kGameStateContextAHolderOffset", &holder_offset, &gap) ||
      !offset_lookup("kGameStateContextASecondHopOffset", &second_hop, &gap))
    return nullptr;
  std::uint64_t holder = 0, context = 0;
  if (!read_u64(image.base + holder_offset, &holder) || holder == 0) return nullptr;
  if (!read_u64(holder + second_hop, &context)) return nullptr;
  return reinterpret_cast<void *>(context);
}

void *game_state_context_b() {
  EngineImage image = {};
  engine_image(&image);
  std::uint64_t factory = 0;
  const char *gap = "";
  if (!image.located || !offset_lookup("kGameStateContextBOffset", &factory, &gap) ||
      std::strcmp(offset_kind("kGameStateContextBOffset"), "function") != 0 ||
      !address_executable(image.base + factory))
    return nullptr;
  return reinterpret_cast<void *>(crprobe_call5(image.base + factory, 0, 0, 0, 0, 0));
}

// Android prewarm_location_tilemap(cr_replay_probe.cpp:939-965): map the
// location's tilemap before the match is parsed so the cold source constructor
// never faults on an unwarmed table.
//

// Android sequence (data_by_id -> lookup -> ensure-if-ready -> lookup) with no
// mutex, no ensure counter and no last-pair publication. It now calls the one
// canonical bridge body, which owns those three Android pieces. The resolve
// step is the same engine entry (kLocationIntegerKeyFactoryOffset == the
// Android g_logic_data_by_global_id) with the canonical w2=1 from the
// verified create_match chain (ERRATA §82.2).
bool prewarm_location_tilemap(void *content_context, std::int32_t location_id) {
  if (content_context == nullptr || location_id <= 0) return false;
  std::uint64_t lookup = 0, ensure_return = 0;
  const char *reason = "";
  const bool ready = probe_prewarm_location_tilemap_for_id(
      reinterpret_cast<std::uint64_t>(content_context), location_id, &lookup, &ensure_return, &reason);
  CRPROBE_LOGI("cold tilemap prewarm locationId=%d lookup=%llu ensure=%llu ready=%d %s", location_id,
               static_cast<unsigned long long>(lookup), static_cast<unsigned long long>(ensure_return), ready ? 1 : 0,
               reason != nullptr ? reason : "");
  return ready;
}

}  // namespace adapter


// Android assembles Api from the research build's own engine globals
// (cold_clone_adapter.inc:236-242): g_game_state_new/constructor/setup,
// g_original_game_state_load, g_game_state_destroy/base_destroy/delete,
// g_state_snapshot_delete, g_byte_stream_flip_read/reset_read and the two
// deserializers. iOS has no such globals in the image, so each slot resolves
// the canonical anchor for that same engine entry (probe_offsets_generated.h)
// and calls it through the probe's arm64 trampoline. Nothing is installed and
// no address is invented: an unavailable anchor leaves the slot null, which is
// exactly the contract failure cold_clone_diagnostic.cpp:109-116 reports as
// InvalidApi. There is no runtime hook on GameState::loadReplay on iOS, so the
// stock load entry is by definition the Android g_original_game_state_load
// continuation.
namespace adapter {

bool engine_entry(const char *anchor, std::uint64_t *target) {
  if (anchor == nullptr || target == nullptr) return false;
  *target = 0;
  EngineImage image = {};
  engine_image(&image);
  std::uint64_t offset = 0;
  const char *gap = "";
  if (!image.located || !offset_lookup(anchor, &offset, &gap)) return false;
  if (!address_executable(image.base + offset)) return false;
  *target = image.base + offset;
  return true;
}

bool engine_entries_located() {
  static const char *const kAnchors[] = {
      "kGameStateNewOffset",
      "kGameStateConstructorOffset",
      "kGameStateSetupOffset",
      "kGameStateLoadOffset",
      "kGameStateDestroyOffset",
      "kGameStateBaseDestroyOffset",
      "kGameStateDeleteOffset",
      "kStateSnapshotDeleteOffset",
      "kByteStreamFlipReadOffset",
      "kByteStreamResetReadOffset",
      "kGameStateDeserializeHeaderOffset",
      "kGameStateDeserializeBodyOffset",
  };
  std::uint64_t target = 0;
  for (const char *anchor : kAnchors) {
    if (!engine_entry(anchor, &target)) return false;
  }
  return true;
}

void *engine_allocate(std::size_t bytes) {
  std::uint64_t fn = 0;
  if (!engine_entry("kGameStateNewOffset", &fn)) return nullptr;
  return reinterpret_cast<void *>(crprobe_call5(fn, static_cast<std::uint64_t>(bytes), 0, 0, 0, 0));
}

void engine_construct(void *manager, std::int32_t flag, void *context_a, void *context_b, std::int32_t tail) {
  std::uint64_t fn = 0;
  if (!engine_entry("kGameStateConstructorOffset", &fn)) return;
  (void)crprobe_call5(fn, reinterpret_cast<std::uint64_t>(manager), static_cast<std::uint64_t>(flag),
                      reinterpret_cast<std::uint64_t>(context_a), reinterpret_cast<std::uint64_t>(context_b),
                      static_cast<std::uint64_t>(tail));
}

void engine_setup(void *manager, std::int32_t flag) {
  std::uint64_t fn = 0;
  if (!engine_entry("kGameStateSetupOffset", &fn)) return;
  (void)crprobe_call5(fn, reinterpret_cast<std::uint64_t>(manager), static_cast<std::uint64_t>(flag), 0, 0, 0);
}

void engine_original_load(void *manager, void *json, void *owner, void *tail) {
  std::uint64_t fn = 0;
  if (!engine_entry("kGameStateLoadOffset", &fn)) return;
  (void)crprobe_call5(fn, reinterpret_cast<std::uint64_t>(manager), reinterpret_cast<std::uint64_t>(json),
                      reinterpret_cast<std::uint64_t>(owner), reinterpret_cast<std::uint64_t>(tail), 0);
}

void engine_destroy(void *manager) {
  std::uint64_t fn = 0;
  if (!engine_entry("kGameStateDestroyOffset", &fn)) return;
  (void)crprobe_call5(fn, reinterpret_cast<std::uint64_t>(manager), 0, 0, 0, 0);
}

void engine_destroy_base(void *manager) {
  std::uint64_t fn = 0;
  if (!engine_entry("kGameStateBaseDestroyOffset", &fn)) return;
  (void)crprobe_call5(fn, reinterpret_cast<std::uint64_t>(manager), 0, 0, 0, 0);
}

void engine_deallocate(void *manager) {
  std::uint64_t fn = 0;
  if (!engine_entry("kGameStateDeleteOffset", &fn)) return;
  (void)crprobe_call5(fn, reinterpret_cast<std::uint64_t>(manager), 0, 0, 0, 0);
}

void engine_delete_snapshot(void *wrapper) {
  std::uint64_t fn = 0;
  if (!engine_entry("kStateSnapshotDeleteOffset", &fn)) return;
  (void)crprobe_call5(fn, reinterpret_cast<std::uint64_t>(wrapper), 0, 0, 0, 0);
}

void engine_flip_read(void *stream) {
  std::uint64_t fn = 0;
  if (!engine_entry("kByteStreamFlipReadOffset", &fn)) return;
  (void)crprobe_call5(fn, reinterpret_cast<std::uint64_t>(stream), 0, 0, 0, 0);
}

void engine_rewind_read(void *stream) {
  std::uint64_t fn = 0;
  if (!engine_entry("kByteStreamResetReadOffset", &fn)) return;
  (void)crprobe_call5(fn, reinterpret_cast<std::uint64_t>(stream), 0, 0, 0, 0);
}

void engine_read_header(void *manager, void *stream) {
  std::uint64_t fn = 0;
  if (!engine_entry("kGameStateDeserializeHeaderOffset", &fn)) return;
  (void)crprobe_call5(fn, reinterpret_cast<std::uint64_t>(manager), reinterpret_cast<std::uint64_t>(stream),
                      0, 0, 0);
}

void engine_read_body(void *manager, void *stream, std::int32_t flag, void *tail) {
  std::uint64_t fn = 0;
  if (!engine_entry("kGameStateDeserializeBodyOffset", &fn)) return;
  (void)crprobe_call5(fn, reinterpret_cast<std::uint64_t>(manager), reinterpret_cast<std::uint64_t>(stream),
                      static_cast<std::uint64_t>(flag), reinterpret_cast<std::uint64_t>(tail), 0);
}

}  // namespace adapter


// Android's FIRSTLIGHT_LOCAL_APP branch runs sample() then
// process_local_scene_requests() every owner update.
// It applies the ordered steps the session already models; no second pump,
// registry, or state machine is created.
[[maybe_unused]] static LocalPumpReceipt local_app_pump_once() {
  LocalPumpReceipt receipt;
  receipt.callbacks_attached = localstate::session_callbacks_attached();
  receipt.engine_bound = cold_home::engine_bound();
  receipt.ran = true;
  const std::string deck = localstate::current_local_deck_json();
  // local_app_scene.inc:155-171: Home is exchanged first, then the engine
  // deck-storage gate decides whether the rest of the body runs. Reading the
  // same engine binding the original reads keeps one gate, not a copy.
  localstate::ScenePumpResult pump = localstate::session_pump_scene(
      deck, cold_home::home_deck_storage() != nullptr);
  receipt.home = pump.home;
  receipt.generation = pump.generation;
  // Android :155-170 tears the session down and re-enters Home from the boot
  // fixture. The admission/refusal path is start_cold_home_scene's own; the
  // pump never fabricates a started scene.
  if (pump.home) {
    replay::end_session();
    // cold_player_scene/local_app_scene.inc:156-169 order: the session half has
    // already stopped (running=false, native manager cleared); now unbind the
    // engine cold-scene manager, deck/cosmetic storage and end the combat epoch
    // BEFORE waking the waiters. The original keeps frames/commands/terminal
    // until the battle-start reset (:229-235), so nothing else is cleared here.
    cold_player::publish_scene_manager(nullptr);
    cold_home::clear_cold_home_bindings();
    eta_end_runtime_telemetry_epoch();
    localstate::session_notify_home_teardown();
    // local_app_scene.inc:154-171 has NO admission predicate on the Home
    // request path; the start body does not gate on one either. The original
    // admission lives only at the frame entry (cold_clone_adapter.inc:226-227),
    // implemented by local_app_boot_home_once() and the research tail.
    const char *reason = "";
    void *parsed = probe_parse_json_text(pump.home_fixture.c_str(), &reason);
    if (parsed != nullptr) {
      // D06: every stock entry label now resolves through a located iOS
      // anchor (rt03_engine_call's binding table), so the start body is no
      // longer blocked by the site map. The remaining gate is admission
      // (pins/content identity/host window), an integration input.
      receipt.home_started = cold_home::start_cold_home_scene(
          parsed, adapter::game_state_context_a(), adapter::game_state_context_b());
      probe_release_json_object(parsed);
      receipt.home_blocked = cold_home::start_evidence().blocked;
    } else {
      receipt.home_blocked = "fixture-parse-failed";
    }
    battlepicker::ForgetBattlePickerRequest();
    // :171: only a rebuild that rebound the deck storage continues this
    // frame. A failed rebuild keeps both module globals null and returns.
    // A failure after the ported start bound the storage (e.g. the absent
    // scene-kind field) is still a failed rebuild: drop the binding so the
    // next frame cannot run rename/publish/ready against a half-built Home.
    if (!receipt.home_started) {
      cold_home::clear_cold_home_bindings();
      return receipt;
    }
    if (cold_home::home_deck_storage() == nullptr) return receipt;
    // :172-245: the same pump body continues in this frame, after the Home
    // rebuild, with the freshly bound Home deck document.
    pump = localstate::session_pump_scene_continue(localstate::current_local_deck_json());
  }
  receipt.rename = pump.rename;
  receipt.publish = pump.publish;
  receipt.publish_bytes = pump.publish_deck.size();
  receipt.prepare_match = pump.prepare_match;
  receipt.show_result = pump.show_result;
  receipt.start_battle = pump.start_battle;
  receipt.home_fallback = pump.home_fallback;
  receipt.generation = pump.generation;
  // Android :219-245 validates the fixture, persists both stores, resets the
  // generation, starts the scene, then reports onNativeBattleCreated.
  if (pump.start_battle) {
    // local_app_scene.inc:219-245 likewise starts the battle without an
    // admission predicate; the same frame-entry gate above owns it.
    const char *reason = "";
    // :227-228: the two stores were saved inside the pump; unbind the engine
    // deck/cosmetic references before advancing the generation (:229-235).
    cold_home::clear_cold_home_bindings();
    receipt.generation = localstate::session_begin_generation();
    // local_app_scene.inc:230-231: the engine scene generation mirrors the
    // session generation advanced by session_begin_generation() at :229.
    cold_player::set_scene_generation(receipt.generation);
    void *parsed = probe_parse_json_text(pump.fixture.c_str(), &reason);
    if (parsed != nullptr) {
      // D06: same legal site map and same admission boundary as the Home start.
      receipt.battle_started = cold_player::start_cold_player_scene(
          parsed, adapter::game_state_context_a(), adapter::game_state_context_b());
      probe_release_json_object(parsed);
      receipt.battle_blocked = cold_player::start_evidence().blocked;
    } else {
      receipt.battle_blocked = "fixture-parse-failed";
    }
    // local_app_scene.inc:240-243: commit g_local_native_manager=g_cold_scene_manager,
    // then running=true and battleCreated(generation), all on this result.
    if (localstate::session_battle_started(
        receipt.battle_started,
        reinterpret_cast<std::uint64_t>(cold_player::scene_manager()),
        reinterpret_cast<std::uint64_t>(cold_player::scene_world()),
        static_cast<std::uint32_t>(cold_player::scene_generation()),
        reinterpret_cast<std::uint64_t>(cold_player::scene_controller()),
        receipt.generation)) {
      replay::begin(cold_player::scene_manager(), cold_player::scene_world(), receipt.generation,
                    static_cast<std::uint32_t>(localstate::session_native_epoch()));
    }
  }
  return receipt;
}

namespace {
pthread_mutex_t g_pump_receipt_mutex = PTHREAD_MUTEX_INITIALIZER;
LocalPumpReceipt g_pump_receipt;

[[maybe_unused]] void record_scene_pump(const LocalPumpReceipt &receipt) {
  pthread_mutex_lock(&g_pump_receipt_mutex);
  g_pump_receipt = receipt;
  pthread_mutex_unlock(&g_pump_receipt_mutex);
}
}  // namespace

LocalPumpReceipt last_scene_pump_receipt() {
  pthread_mutex_lock(&g_pump_receipt_mutex);
  const LocalPumpReceipt receipt = g_pump_receipt;
  pthread_mutex_unlock(&g_pump_receipt_mutex);
  return receipt;
}


// FIRSTLIGHT_LOCAL_APP branch (:186-193): reached only inside run_on_frame(),

// boot_ready + inspect_content_runtime(), parse the boot fixture once and run
// the original :226-227 isolated/location/validate/prewarm gate before
// start_cold_home_scene. The request-file tail in run_on_frame() is the
// non-LOCAL_APP research branch; the product process has no request file.
bool local_app_boot_home_once() {
  using namespace adapter;
  if (admitted.load(std::memory_order_acquire)) return false;
  // Android's expected identity is compiled in. The port receives that input
  // from the signed bundle, so wait for its binding before claiming the attempt.
  if (!localstate::session_boot_ready() || !g_pins_bound.load(std::memory_order_acquire) ||
      !inspect_content_runtime())
    return false;
  // Exactly one caller enters: the thread that flips false -> true. The owner
  // carrier is the only call site (run_on_frame); no UI-thread path exists.
  bool expected = false;
  if (!admitted.compare_exchange_strong(expected, true, std::memory_order_acq_rel,
                                        std::memory_order_acquire))
    return false;
  const std::string boot_fixture = localstate::session_boot_fixture();
  const bool verified = evaluate_admission();
  arm_admission_window();
  std::int32_t location = 0;
  void *context_a = game_state_context_a();
  void *context_b = game_state_context_b();
  CRPROBE_LOGI("cold-clone admission resources=%d isolated=%d steps=0",
               verified ? 1 : 0, isolated() ? 1 : 0);
  if (isolated() && probe_extract_location_id(boot_fixture.c_str(), &location) &&
      resident_host::validate_empty_match_streams(boot_fixture.c_str()) &&
      prewarm_location_tilemap(context_a, location)) {
    const char *parse_reason = "";
    void *parsed = probe_parse_json_text(boot_fixture.c_str(), &parse_reason);
    const bool started = cold_home::start_cold_home_scene(parsed, context_a, context_b);
    CRPROBE_LOGI("local-app offline Home bootstrap result=%d", started ? 1 : 0);
    release_json_object(parsed);
  }
  return true;
}

bool run_on_frame() {
  cold_player::sample_cold_player_scene();
  // Android install_cold_clone_owner_hook (cold_clone_adapter.inc:283-301)
  // installs local_runtime_bridge.inc:28-37 (the offline indicator) at the
  
  // equivalent at the stock show call (build-time BL 0x17E0C -> cave ->
  
  // frame-edge hide fallback: this edge runs no indicator policy, so an
  // unarmed slot (old product, install failure, rejected bytes) leaves the
  // stock show observable exactly as Android's uninstalled hook did.
  //
  
  // build-time owner carrier calls owner_update() -> run_on_frame() once per
  // stock module update. The former C18-B carrier (FLPlatformRuntime
  // -flRunLocalScenePump -> crprobe_host_local_scene_pump) has no caller
  
  // Android :187-190 runs the local-scene pump immediately after the sample;
  // the one-shot product Home boot (:186-193 + :206-233) follows in the same
  // frame. Completing a queued return to Home leaves the boot latch to its
  // own readiness gate, as on Android.
#if defined(FIRSTLIGHT_LOCAL_APP)
  const LocalPumpReceipt pump = local_app_pump_once();
  record_scene_pump(pump);
  return local_app_boot_home_once();
#else
  using namespace adapter;
  char request_path[1024] = {};
  char fixture_path[1024] = {};
  if (!cold_path(kRequestFile, request_path, sizeof(request_path)) ||
      !cold_path(kFixtureFile, fixture_path, sizeof(fixture_path)))
    return false;
  if (admitted.load(std::memory_order_acquire) || !g_pins_bound.load(std::memory_order_acquire) ||
      access(request_path, R_OK) != 0 ||
      !inspect_content_runtime())
    return false;
  admitted.store(true, std::memory_order_release);
  char *request_text = nullptr;
  std::size_t request_bytes = 0;
  char *fixture = nullptr;
  int steps = 0, phase = 0;
  if (!read_text_file(request_path, &request_text, &request_bytes, kMaxRequestFileBytes)) return false;
  std::sscanf(request_text, "%d %d", &steps, &phase);
  std::free(request_text);
  unlink(request_path);
  std::size_t fixture_bytes = 0;
  if (steps < 0 || steps > 20 || !read_text_file(fixture_path, &fixture, &fixture_bytes, kMaxReplayConfigBytes) ||
      fixture_bytes >= kMaxReplayConfigBytes) {
    std::free(fixture);
    CRPROBE_LOGE("cold-clone invalid request");
    return false;
  }
  // Android attestation (cold_clone_adapter.inc:214-219) against the pinned
  // runner identity. iOS pins are supplied by bind_pins(); an unbound pin is a
  // hard failure, never a wildcard.
  // The research request uses the same fresh, pinned identity as Home boot.
  (void)evaluate_admission();
  arm_admission_window();
  std::int32_t fixture_location = 0;
  void *context_a = game_state_context_a();
  void *context_b = game_state_context_b();
  CRPROBE_LOGI("cold-clone admission resources=%d isolated=%d steps=%d", resources_verified ? 1 : 0,
               isolated() ? 1 : 0, steps);
  if (!isolated() || !probe_extract_location_id(fixture, &fixture_location) ||
      !resident_host::validate_empty_match_streams(fixture)) {
    std::free(fixture);
    return false;
  }
  // Fail closed before the first engine mutation. Android never reaches this
  // point without a runner (cold_clone_diagnostic.cpp is linked into the same
  // research binary) and with every Api field bound; on iOS the body is the
  // same in-image runner (probe_cold_clone_runner.inc) published by
  // bind_research_runner() from the bootstrap, and the Api fields are located
  // anchors. The refusal stays ahead of prewarm/parse so a translation unit
  // that never ran the bootstrap binding still mutates nothing before Run.
  const bool engine_api_bound = engine_entries_located();
  if (g_runner == nullptr || !engine_api_bound) {
    CRPROBE_LOGE("cold-clone runner not bound (runner=%d engineApi=%d): refusing to mutate before the run",
                 g_runner != nullptr ? 1 : 0, engine_api_bound ? 1 : 0);
    std::free(fixture);
    return false;
  }
  if (!prewarm_location_tilemap(context_a, fixture_location)) {
    std::free(fixture);
    return false;
  }
  const char *parse_reason = "";
  void *parsed = probe_parse_json_text(fixture, &parse_reason);
  std::free(fixture);
  Api api;
  api.isolated = isolated;
  api.copy_readable = copy;
  // Android cold_clone_adapter.inc:239-242 binds the guarded clone readers and
  // the semantic digest through the same Api slots. Restored so the ported
  
  api.snapshot = snapshot;
  api.read_byte = read_byte;
  api.read_boolean = read_boolean;
  api.semantic_digest = semantic;
  // Android cold_clone_adapter.inc:239-242 also binds the tick/step pair, the
  // command-exercise harness and the Report logger. Restored so the Api the
  // runner receives is the same 20-slot contract as Android's, not a subset
  
  // cold_tick/cold_step are the same iOS engine entries exercise_commands
  // already drives; an absent anchor still fails closed.
  api.tick = cold_tick;
  api.original_step = cold_step;
  api.exercise_commands = exercise_commands;
  api.progress = progress;
  // Android cold_clone_adapter.inc:236-242 binds all twelve engine entry
  // points directly. iOS resolves the same canonical anchors; an unavailable
  // anchor leaves the slot null so Run() returns InvalidApi instead of calling
  // a silent no-op stub.
  if (engine_api_bound) {
    api.allocate = engine_allocate;
    api.construct = engine_construct;
    api.setup = engine_setup;
    api.original_load = engine_original_load;
    api.destroy = engine_destroy;
    api.destroy_base = engine_destroy_base;
    api.deallocate = engine_deallocate;
    api.delete_snapshot = engine_delete_snapshot;
    api.flip_read = engine_flip_read;
    api.rewind_read = engine_rewind_read;
    api.read_header = engine_read_header;
    api.read_body = engine_read_body;
  }
  Request request;
  request.enabled = true;
  request.context_a = context_a;
  request.context_b = context_b;
  request.parsed_match_json = parsed;
  request.steps_after_source_release = static_cast<std::uint32_t>(steps);
  request.exercise_commands = phase == 1;
  const Report report = g_runner(api, request);
  progress(report);
  if (phase == 2 && report.code == Code::Passed) {
    CRPROBE_LOGI("cold-scene start result=%d",
                 cold_player::start_cold_player_scene(parsed, context_a, context_b) ? 1 : 0);
  }
  if (phase == 3 && report.code == Code::Passed) {
    CRPROBE_LOGI("cold-home start result=%d",
                 cold_home::start_cold_home_scene(parsed, context_a, context_b) ? 1 : 0);
  }
  release_json_object(parsed);
  return true;
#endif
}


// noinline keeps the Android carrier a real call edge in the image
// (stock module update -> owner_update -> run_on_frame); an inlined copy would
// hide the only live route this unit has on iOS.
__attribute__((noinline)) void owner_update(void *singleton, float seconds) {
  replay::before_owner_update(singleton);
  run_on_frame();
  const Pacing &pacing = adapter::g_pacing;
  // cold_clone_adapter.inc:264-266: no server clock needs to catch up while the
  // offline app is backgrounded. The bound predicate is the original
  // g_local_boot_ready && !g_local_foreground gate.
  if (pacing.backgrounded != nullptr && pacing.backgrounded()) seconds = 0.0f;
  // :267-279: the second gate is independent of the first and only an active
  // local battle without a shown result services its action mailbox. The
  // mailbox is serviced before the frame backlog is clamped, because an AI may
  // await its queue receipt before asking for the next captured frame.
  if (pacing.running != nullptr && pacing.running() && pacing.manager_present != nullptr &&
      pacing.manager_present() && pacing.result_shown != nullptr && !pacing.result_shown()) {
    if (pacing.process_commands != nullptr) pacing.process_commands();
    const int queued = pacing.queued_frames != nullptr ? pacing.queued_frames() : 0;
    if (queued >= 2) {
      seconds = 0.0f;
      static unsigned paced_frames = 0;
      if (++paced_frames % 300 == 1) CRPROBE_LOGI("local-app pacing backlog=%d", queued);
    }
  }
  // :281: the stock continuation runs exactly once, after every clamp.
  if (adapter::g_original_cold_owner_update != nullptr) {
    adapter::g_original_cold_owner_update(singleton, seconds);
    replay::update_review_hud(singleton, seconds);
  }
}


//


// writes __TEXT: it verifies the build-time artefact against the pinned
// bytes and publishes one adapter pointer into the writable __J_W slot.
namespace {

bool owner_update_cave_stamp_ok(std::uintptr_t base) {
  std::uint8_t header[16] = {};
  const std::uint64_t stamp = base + buildtime_patch::kOwnerUpdateCaveOffset +
                              buildtime_patch::kOwnerUpdateCaveStampOffset;
  if (!read_bytes(stamp, header, sizeof(header))) return false;
  if (std::memcmp(header, buildtime_patch::kOwnerUpdateCaveMagic,
                  sizeof(buildtime_patch::kOwnerUpdateCaveMagic)) != 0)
    return false;
  std::uint32_t schema = 0;
  std::uint32_t crc = 0;
  std::memcpy(&schema, header + 8, sizeof(schema));
  std::memcpy(&crc, header + 12, sizeof(crc));
  if (schema != buildtime_patch::kSchema) return false;
  std::uint8_t code[static_cast<std::size_t>(buildtime_patch::kOwnerUpdateCaveCodeSize)] = {};
  if (!read_bytes(base + buildtime_patch::kOwnerUpdateCaveOffset, code, sizeof(code))) return false;
  std::uint32_t value = 0x811C9DC5u;
  for (std::size_t index = 0; index < sizeof(code); ++index) {
    value ^= code[index];
    value *= 0x01000193u;
  }
  return value == crc && crc == buildtime_patch::kOwnerUpdateCaveCodeFnv1a32;
}

}  // namespace

bool install_owner_update(std::uintptr_t base) {
  std::uint64_t site_offset = 0;
  const char *gap = "";
  if (!offset_lookup("kColdCloneOwnerUpdateHookOffset", &site_offset, &gap)) {
    CRPROBE_LOGE("owner update hook not installed: kColdCloneOwnerUpdateHookOffset %s",
                 gap != nullptr && gap[0] != '\0' ? gap : "absent");
    return false;
  }
  if (site_offset != buildtime_patch::kOwnerUpdateSiteOffset) {
    CRPROBE_LOGE("owner update hook not installed: site 0x%llx != build-time 0x%llx",
                 static_cast<unsigned long long>(site_offset),
                 static_cast<unsigned long long>(buildtime_patch::kOwnerUpdateSiteOffset));
    return false;
  }
  std::uint32_t site_word = 0;
  if (!read_u32(base + site_offset, &site_word) ||
      site_word != buildtime_patch::kOwnerUpdateSiteWord) {
    CRPROBE_LOGE("owner update hook not installed: site word 0x%08x != 0x%08x",
                 site_word, buildtime_patch::kOwnerUpdateSiteWord);
    return false;
  }
  // site+4 is the trampoline's continuation, never the binding target. If it
  // is not the pinned stock instruction the copy is not the pinned client.
  std::uint32_t continuation_word = 0;
  if (!read_u32(base + buildtime_patch::kOwnerUpdateContinueOffset, &continuation_word) ||
      continuation_word != buildtime_patch::kOwnerUpdateContinuationWord) {
    CRPROBE_LOGE("owner update hook not installed: continuation 0x%08x != 0x%08x",
                 continuation_word, buildtime_patch::kOwnerUpdateContinuationWord);
    return false;
  }
  if (!owner_update_cave_stamp_ok(base)) {
    CRPROBE_LOGE("owner update hook not installed: kOwnerUpdateCaveCodeFnv1a32 mismatch");
    return false;
  }
  const std::uint64_t slot = base + buildtime_patch::kOwnerUpdateSlotOffset;
  bool mapped = false, writable = false;
  if (!address_region_facts(slot, &mapped, nullptr, &writable, nullptr) || !mapped || !writable) {
    CRPROBE_LOGE("owner update hook not installed: kOwnerUpdateSlotOffset not writable");
    return false;
  }
  if (slot % alignof(std::uint64_t) != 0) return false;
  const auto adapter_fn = reinterpret_cast<std::uint64_t>(&owner_update);
  auto trampoline = reinterpret_cast<void (*)(void *, float)>(
      base + buildtime_patch::kOwnerUpdateStockTrampolineOffset);
  std::uint64_t existing = __atomic_load_n(reinterpret_cast<const std::uint64_t *>(slot), __ATOMIC_ACQUIRE);
  if (existing != 0) {
    return existing == adapter_fn && adapter::g_original_cold_owner_update == trampoline;
  }
  // The stock trampoline MUST be bound before the slot is published: the
  // adapter replays the client body through it exactly once. A failed bind
  // leaves the slot zero, so the unarmed stub keeps the stock body.
  if (!bind_owner_update_original(trampoline)) {
    CRPROBE_LOGE("owner update hook not installed: kOwnerUpdateStockTrampolineOffset bind failed");
    return false;
  }
  if (!__atomic_compare_exchange_n(reinterpret_cast<std::uint64_t *>(slot), &existing,
                                   adapter_fn, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    return existing == adapter_fn && adapter::g_original_cold_owner_update == trampoline;
  }
  CRPROBE_LOGI("owner update hook installed via build-time site 0x%llx slot 0x%llx",
               static_cast<unsigned long long>(site_offset),
               static_cast<unsigned long long>(buildtime_patch::kOwnerUpdateSlotOffset));
  return true;
}

bool owner_update_installed() {
  EngineImage image = {};
  engine_image(&image);
  if (!image.located) return false;
  std::uint64_t site_offset = 0;
  const char *gap = "";
  if (!offset_lookup("kColdCloneOwnerUpdateHookOffset", &site_offset, &gap)) return false;
  if (site_offset != buildtime_patch::kOwnerUpdateSiteOffset) return false;
  std::uint32_t word = 0;
  if (!read_u32(image.base + site_offset, &word) ||
      word != buildtime_patch::kOwnerUpdateSiteWord)
    return false;
  const std::uint64_t slot = image.base + buildtime_patch::kOwnerUpdateSlotOffset;
  bool mapped = false, writable = false;
  if (!address_region_facts(slot, &mapped, nullptr, &writable, nullptr) || !mapped || !writable)
    return false;
  if (__atomic_load_n(reinterpret_cast<const std::uint64_t *>(slot), __ATOMIC_ACQUIRE) ==
      reinterpret_cast<std::uint64_t>(&owner_update)) {
    return adapter::g_original_cold_owner_update != nullptr &&
           owner_update_cave_stamp_ok(image.base);
  }
  return false;
}

bool install_owner_hook(std::uintptr_t base) {
  // Android: install_cold_scene_authority(base); install_cold_home_update(base);
  
  // The iOS owner leg is the build-time carrier above; the composite keeps
  // the Android success contract (all three legs must hold).
  const bool authority = cold_player::install_cold_scene_authority(base);
  const bool home = cold_home::install_cold_home_update(base);
  const bool owner = install_owner_update(base);
  CRPROBE_LOGI("cold-clone owner hook: authority=%d home=%d owner=%d", authority ? 1 : 0,
               home ? 1 : 0, owner ? 1 : 0);
  return authority && home && owner;
}

AdmissionEvidence admission_evidence() {
  AdmissionEvidence evidence;
  evidence.runner_bound = adapter::g_runner != nullptr;
  evidence.pins_bound = adapter::g_pins_bound;
  evidence.resources_verified = adapter::resources_verified;
  evidence.admitted = adapter::admitted.load(std::memory_order_acquire);
  adapter::AdmissionFields fields = {};
  const char *gap = "";
  evidence.isolation_fields_located = adapter::resolve_admission_fields(&fields, &gap);
  evidence.engine_api_located = adapter::engine_entries_located();
  evidence.isolation_gap = evidence.isolation_fields_located ? "" : (gap != nullptr ? gap : "");
  std::uint64_t site = 0;
  const char *site_gap = "";
  evidence.owner_update_site_located = offset_lookup("kColdCloneOwnerUpdateHookOffset", &site, &site_gap);
  evidence.owner_update_gap = evidence.owner_update_site_located ? "" : (site_gap != nullptr ? site_gap : "");
  return evidence;
}

}  // namespace cold_clone


// One inclusion, inside the same translation unit: the runner uses no bridge
// primitive of its own (only the Api the adapter fills), and the adapter's
// bind_runner() is already defined above. The original ships it as a separate
// TU (cold_clone_diagnostic.cpp) linked into the same library; the include

// binding edge is bind_research_runner() at bootstrap.
#include "probe_cold_clone_runner.inc"
