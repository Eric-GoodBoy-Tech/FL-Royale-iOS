// Includes code adapted from FL Royale and FirstLight CR (Apache-2.0).
// Modified for the FL Royale iOS port.

// ============================================================================
// Cold Home scene -- iOS body.
//
// Faithful port of FL-Royale/baseline/native_runner/probe/cold_home_scene.inc
//   cold_home_update          :8-35
//   install_cold_home_update  :36-44
//   fill_cold_home_deck       :45-62
//   fill_cold_home_deck_proxy :64-74
//   fill_cold_saved_decks     :76-121
//   start_cold_home_scene     :123-233
//
// INCLUSION CONTEXT (integration dependency, report_cold.md): include inside
// `namespace crprobe` in probe_engine_bridge.cpp AFTER
//   * probe_local_state.h (crprobe::localstate catalog/deck/cosmetics API),
//   * the primitive block (read_bytes/read_u{8,32,64}/offset_lookup/
//     address_region_facts/address_executable/engine_image),
//   * original_hero::read_bounded_libg_string_utf8 (probe_engine_bridge.cpp:2762).
// Required Android-site -> iOS binding: supplied through Engine::call by the
// integration (each site carries the Android offset and its iOS evidence status
// in report_cold.md). A site without a binding fails closed with the site name.
//
// The Android Home object layout (0x570), collection (0x48), deck (0x1c8/0x1b0)
// and storage (0x4c0) is the SAME engine class family the iOS bridge already
// reads (manager 0x230, view +0xa8), so the field offsets below are the Android
// block's own constants, applied only after a readability check. No engine
// address is written into __TEXT; heap writes go through a writable-region gate.
// ============================================================================

// PRE-INCLUDED BY THE HOST TU (never include here): <cstdio> <cstring>
// and <string> (localstate API). probe_engine_bridge.cpp already provides them.

namespace cold_home {

// ---- module-owned Android globals (no iOS counterparts) -------------------
// Android cr_replay_probe.cpp:290: ONE module-wide atomic flag. Writers:
// 6965/6985 (native-render/configure), 9416 (JNI_OnLoad under LOCAL_APP),
// cold_home_scene.inc:222 and cold_player_scene.inc:119; readers: 2343/
// 7076/8086 and cold_home_scene.inc:9/:32. The port keeps that single
// owner here and every writer/reader uses the accessors below.
static std::atomic<bool> g_offline_control_session_active{false};
static bool g_local_home_initializing = false;
static bool g_local_decks_restoring = false;
static void *g_local_cosmetic_home = nullptr;
static void *g_local_deck_storage = nullptr;
static Engine g_engine{};
static void (*g_original_cold_home_update)(void *, float, float) = nullptr;
static StartEvidence g_start_evidence{};

// D18/E19 K05 object/field anchors (probe_offsets_generated.h rows with the
// same names; evidence in tools/local-anchors-static.json). These are the
// client's own deck-storage/deck layouts, proven by the client deserializer
// 0x6946cc and the client deck selection 0x694bd8.
constexpr std::size_t kDeckStorageModesField = 0x10;
constexpr std::size_t kDeckStorageDeckMapField = 0x28;
constexpr std::size_t kDeckStorageSelectionMapField = 0x50;
constexpr std::size_t kMapNodeValueField = 0x20;
constexpr std::size_t kDeckCardCountField = 0x148;
constexpr std::size_t kDeckCardsField = 0x8;
constexpr std::size_t kDeckSupportsField = 0x150;
constexpr std::size_t kDeckSupportCountField = 0x15c;
constexpr std::size_t kDeckFormSlotCountField = 0x16c;
constexpr std::size_t kAssetIdField = 0x40;
constexpr std::size_t kAssetNameField = 0x28;
// C03-D D2: one cadence value only.  The bridge owns the probe-tick copy
// (probe_engine_bridge.cpp kLocalHomeSaveFrames); assert they are the same
// value so the Home carrier and the verb cannot drift.
constexpr int kLocalHomeSaveFrames = 60;
static_assert(kLocalHomeSaveFrames == static_cast<int>(::crprobe::kLocalHomeSaveFrames),
              "cold-home 60-frame cadence must match the bridge constant");

// ---- guarded engine object helpers ---------------------------------------
bool home_readable(const void *pointer, std::size_t bytes) {
  if (pointer == nullptr || bytes == 0) return false;
  std::uint8_t buffer[512] = {};
  for (std::size_t offset = 0; offset < bytes;) {
    const std::size_t chunk = bytes - offset < sizeof(buffer) ? bytes - offset : sizeof(buffer);
    if (!read_bytes(reinterpret_cast<std::uint64_t>(pointer) + offset, buffer, chunk)) return false;
    offset += chunk;
  }
  return true;
}

template <class T>
T home_field(const void *object, std::size_t offset) {
  T value{};
  if (object == nullptr) return value;
  if (!read_bytes(reinterpret_cast<std::uint64_t>(object) + offset, &value, sizeof(value))) return value;
  return value;
}

// Heap writes only, gated on the VM region being writable. __TEXT is never a
// target (region facts reject it: not writable).
bool home_write(const void *object, std::size_t offset, const void *source, std::size_t bytes) {
  if (object == nullptr || source == nullptr || bytes == 0) return false;
  const std::uint64_t address = reinterpret_cast<std::uint64_t>(object) + offset;
  bool mapped = false, writable = false;
  if (!address_region_facts(address, &mapped, nullptr, &writable, nullptr) || !mapped || !writable) return false;
  std::memcpy(reinterpret_cast<void *>(address), source, bytes);
  return true;
}

template <class T>
bool home_store(const void *object, std::size_t offset, T value) {
  return home_write(object, offset, &value, sizeof(value));
}

bool engine_alloc(std::size_t size, void **out) {
  if (g_engine.allocate == nullptr || out == nullptr) return false;
  *out = g_engine.allocate(size);
  return *out != nullptr;
}

// Calls one stock entry by its Android site label. Arguments are the engine ABI
// registers x0..x8; the last pointer (if any) captures x0. A missing binding is
// a fail-closed false, never an Android-offset call on iOS.
bool site(const char *name, std::uint64_t a0, std::uint64_t a1, std::uint64_t a2, std::uint64_t a3,
          std::uint64_t a4, std::uint64_t a5, std::uint64_t a6, std::uint64_t a7, std::uint64_t a8,
          std::uint64_t *result) {
  if (g_engine.call == nullptr) return false;
  return g_engine.call(name, a0, a1, a2, a3, a4, a5, a6, a7, a8, result);
}

void *parse_json(const char *text) {
  if (g_engine.parse_json == nullptr || text == nullptr) return nullptr;
  return g_engine.parse_json(text);
}

void release_json(void *object) {
  if (g_engine.release_json != nullptr && object != nullptr) g_engine.release_json(object);
}

// The Android deck card ids (cold_home_scene.inc:50/81) and the support tower
// ids (local_cosmetics.inc:5). Both tables are also exported by the iOS local
// store (localstate::catalog/support_catalog); the literals below are the
// Android block's own constants and stay authoritative for the engine path.
constexpr int kDeckCards[8] = {26000000, 26000001, 26000005, 28000001,
                               28000000, 26000003, 26000014, 26000018};

// ---- row CU-000231: fill_cold_home_deck (:45-62) --------------------------
void fill_cold_home_deck(void *deck, void *collection, void *context) {
  if (deck == nullptr || collection == nullptr) return;
  const int count = 8;
  (void)home_store(deck, 0x20, count);  // matches the first decoded count in fb07d0
  void *const collection_vtable = home_field<void *>(collection, 0);
  if (collection_vtable == nullptr) return;
  std::uint64_t card_fn = 0;
  if (!read_u64(reinterpret_cast<std::uint64_t>(collection_vtable) + 0x20, &card_fn) ||
      !address_executable(card_fn))
    return;
  for (int slot = 0; slot != count; ++slot) {
    // collection_vtable[0x20/8](collection, logic_data_by_global_id(context, cards[slot]))
    // ABI: the Android entry 0xdd1340 is the two-argument form; it fixes the
    // third register w2=1 before dispatching (0xdd139c). The iOS body 0x507BFC
    // takes (context, id, flag) and its own two-argument entry 0x507BF4 is
    // `mov w2,#1; b 0x507BFC`; the client caller 0x50AF38 passes the same 1.
    // Pass the flag explicitly so the ported call matches both live callers.
    std::uint64_t asset = 0;
    (void)site("0x507bfc logic data by id", reinterpret_cast<std::uint64_t>(context), static_cast<std::uint64_t>(kDeckCards[slot]), 1, 0, 0, 0, 0, 0, 0, &asset);
    const std::uint64_t card = crprobe_call5(card_fn, reinterpret_cast<std::uint64_t>(collection), asset, 0, 0, 0);
    std::uint64_t clone = 0;
    // cold_home_scene.inc:52-54 has no asset/card/clone null branch: the clone
    // and set calls run for every slot. Match that call/return shape instead of
    // a port-only early exit; an invalid id is undefined in the original too.
    (void)site("0xfef7ac card clone", card, 0, 0, 0, 0, 0, 0, 0, 0, &clone);
    (void)site("0xfb2950 deck set card", reinterpret_cast<std::uint64_t>(deck), static_cast<std::uint64_t>(slot), clone, 0, 0, 0, 0, 0, 0, nullptr);
  }
  void *support = nullptr;
  if (!engine_alloc(0x30, &support)) return;
  (void)site("0xff10bc support ctor", reinterpret_cast<std::uint64_t>(support), reinterpret_cast<std::uint64_t>(context), 0, 0, 0, 0, 0, 0, 0, nullptr);
  void *json = parse_json("{\"d\":159000000,\"l\":10,\"t\":0,\"c\":0,\"newu\":false,\"newf\":false}");
  (void)site("0xff15e8 support deserialize", reinterpret_cast<std::uint64_t>(support), reinterpret_cast<std::uint64_t>(json), 0, 0, 0, 0, 0, 0, 0, nullptr);
  release_json(json);
  (void)site("0xfb2ac8 deck set support", reinterpret_cast<std::uint64_t>(deck), 0, reinterpret_cast<std::uint64_t>(support), 0, 0, 0, 0, 0, 0, nullptr);
}

// ---- row CU-000232: fill_cold_home_deck_proxy (:64-74) -------------------
void fill_cold_home_deck_proxy(void *proxy, int count, void *collection, void *context) {
  if (proxy == nullptr || count < 0) return;
  (void)site("0xfcc2c8 proxy resize", reinterpret_cast<std::uint64_t>(proxy) + 8, static_cast<std::uint64_t>(count), 0, 0, 0, 0, 0, 0, 0, nullptr);
  void *slots = home_field<void *>(proxy, 8);
  if (slots == nullptr) return;
  for (int i = 0; i != count; ++i) {
    void *deck = nullptr;
    if (!engine_alloc(0x1b0, &deck)) return;
    (void)site("0xfafe48 deck ctor", reinterpret_cast<std::uint64_t>(deck), reinterpret_cast<std::uint64_t>(context), 0, 0, 0, 0, 0, 0, 0, nullptr);
    fill_cold_home_deck(deck, collection, context);
    home_write(slots, static_cast<std::size_t>(i) * sizeof(void *), &deck, sizeof(deck));
  }
  (void)home_store(proxy, 0x14, count);
}

// ---- row CU-000233: fill_cold_saved_decks (:76-121) ----------------------
void fill_cold_saved_decks(void *storage, void *context) {
  if (storage == nullptr) return;
  // Android passes the map end-node sentinel g_libg_base+0x33f9b2; the iOS
  // equivalent is the client's own end-node global (0x1011FC7AC), located as
  // kColdDeckMapSentinelOffset. Never apply the Android offset on iOS.
  std::uint64_t sentinel = 0;
  {
    const char *gap = "";
    if (!offset_lookup("kColdDeckMapSentinelOffset", &sentinel, &gap)) return;
  }
  EngineImage image = {};
  engine_image(&image);
  if (!image.located) return;
  const std::uint64_t base = image.base;
  void *modes = home_field<void *>(storage, 0x10);
  const int count = home_field<int>(modes, 0xc);
  void *const items = home_field<void *>(modes, 0);
  CRPROBE_LOGI("cold-home native deck modes=%d", count);
  for (int i = 0; i < count && i < 64; ++i) {
    void *rule = nullptr;
    void *const item = home_field<void *>(items, static_cast<std::size_t>(i) * sizeof(void *));
    if (!site("0xff24f8 saved deck rule", reinterpret_cast<std::uint64_t>(item), 0, 0, 0, 0, 0, 0, 0, 0,
                                            reinterpret_cast<std::uint64_t *>(&rule)) ||
        !rule)
      continue;
    void *const vtable = home_field<void *>(rule, 0);
    if (vtable == nullptr) continue;
    std::uint64_t key_fn = 0, selected_fn = 0;
    if (!read_u64(reinterpret_cast<std::uint64_t>(vtable) + 0x88, &key_fn) ||
        !read_u64(reinterpret_cast<std::uint64_t>(vtable) + 0x90, &selected_fn))
      continue;
    void *key =
        reinterpret_cast<void *>(crprobe_call5(key_fn, reinterpret_cast<std::uint64_t>(rule), 0, 0, 0, 0));
    void *selected_key =
        reinterpret_cast<void *>(crprobe_call5(selected_fn, reinterpret_cast<std::uint64_t>(rule), 0, 0, 0, 0));
    char name[129] = {};
    std::size_t length = 0;
    (void)original_hero::read_bounded_libg_string_utf8(key, name, sizeof(name), &length);
    std::uint64_t existing = 0;
    (void)site("0xfc6b28 deck map find", reinterpret_cast<std::uint64_t>(storage) + 0x28, reinterpret_cast<std::uint64_t>(key), 0, 0, 0, 0, 0, 0, 0, &existing);
    CRPROBE_LOGI("cold-home mode=%d deckKey=%s existing=%d", i, name, existing != 0 ? 1 : 0);
    if (existing != 0) continue;
    void *deck = nullptr;
    if (!engine_alloc(0x1c8, &deck)) return;
    (void)site("0xf8beac saved deck ctor", reinterpret_cast<std::uint64_t>(deck), reinterpret_cast<std::uint64_t>(context), reinterpret_cast<std::uint64_t>(rule), 0, 0, 0, 0, 0, 0, nullptr);
    const int card_count = 8;
    (void)home_store(deck, 0x148, card_count);
    for (int slot = 0; slot != 8; ++slot) {
      std::uint64_t asset = 0;
      (void)site("0x507bfc logic data by id", reinterpret_cast<std::uint64_t>(context), static_cast<std::uint64_t>(kDeckCards[slot]), 1, 0, 0, 0, 0, 0, 0, &asset);
      (void)home_store(deck, 8 + static_cast<std::size_t>(slot) * 8, asset);
    }
    void *const supports = home_field<void *>(deck, 0x150);
    if (supports != nullptr && home_field<int>(deck, 0x15c) > 0) {
      std::uint64_t support_asset = 0;
      (void)site("0x507bfc logic data by id", reinterpret_cast<std::uint64_t>(context), 159000000, 1, 0, 0, 0, 0, 0, 0, &support_asset);
      home_store(supports, 0, support_asset);
    }
    void *vector = nullptr;
    void *data = nullptr;
    if (!engine_alloc(0x10, &vector) || !engine_alloc(8, &data)) return;
    home_store(data, 0, deck);
    home_store(vector, 0, data);
    const int one = 1;
    (void)home_store(vector, 8, one);
    (void)home_store(vector, 12, one);
    std::uint64_t key_pointer = reinterpret_cast<std::uint64_t>(key);
    std::uint8_t inserted = 0;
    std::uint64_t node = 0;
    if (!site("0xfc7b38 deck map insert", reinterpret_cast<std::uint64_t>(storage) + 0x28, reinterpret_cast<std::uint64_t>(key), base + sentinel, reinterpret_cast<std::uint64_t>(&key_pointer), reinterpret_cast<std::uint64_t>(&inserted), 0, 0, 0, 0, &node))
      return;
    (void)home_store(reinterpret_cast<void *>(node), 0x20, vector);
    key_pointer = reinterpret_cast<std::uint64_t>(selected_key);
    node = 0;
    if (!site("0xc9f290 selection map insert", reinterpret_cast<std::uint64_t>(storage) + 0x50, reinterpret_cast<std::uint64_t>(selected_key), base + sentinel, reinterpret_cast<std::uint64_t>(&key_pointer), reinterpret_cast<std::uint64_t>(&inserted), 0, 0, 0, 0, &node))
      return;
    const int selected = 0;
    (void)home_store(reinterpret_cast<void *>(node), 0x20, selected);
  }
}

// ---- CU-000259 cosmetics segment (local_cosmetics.inc:9-34) ----------------
// The original document's cosmetics field reads the engine Home object, not the
// local model: Home+0x2f0 (emote collection) and +0x2f8 (skin collection) are
// serialized by the client's own JSON builders, and +0x428 (banner object)
// exposes its layout at +0x10 with bg=int+8 / fg=int+0xc.
// iOS evidence: the Home deserializer 0x673DC8/0x673E0C and the container
// serializer 0x692DD8 call the same builders; the rows
// kColdHome{Emote,Skin}CollectionFieldOffset / kColdHomeBannerFieldOffset /
// kColdBanner*FieldOffset and kColdCosmetics*JsonOffset in
// tools/local-anchors-static.json carry the instruction windows.
constexpr std::size_t kHomeEmoteCollectionField = 0x2f0;
constexpr std::size_t kHomeSkinCollectionField = 0x2f8;
constexpr std::size_t kHomeBannerField = 0x428;
constexpr std::size_t kBannerLayoutField = 0x10;
constexpr std::size_t kBannerBackgroundField = 0x8;
constexpr std::size_t kBannerForegroundField = 0xc;

// local_cosmetics.inc:9-20 local_cosmetic_object_json: encode the engine
// object to a JSON object, write it into a {length, capacity, data}
// StringBuilder with the engine writer, copy the text (the length includes the
// NUL terminator), free the buffer with the same stub the writer's growth path
// uses, then release the JSON object. The original returns "{}" when the
// encoded text is empty; a null/empty member is therefore the allowed empty
// branch, not a whole-document failure. Only an unlocated codec anchor (a real
// mapping gap) fails closed, and no owned id is ever fabricated.
bool engine_cosmetic_object_json(void *object, const char *encode_anchor, std::string *out) {
  if (out == nullptr || encode_anchor == nullptr) return false;
  if (object == nullptr) {
    // local_cosmetics.inc:15-19: an empty encoded result is "{}".
    *out = "{}";
    return true;
  }
  EngineImage image = {};
  engine_image(&image);
  if (!image.located) return false;
  std::uint64_t encode_rva = 0, write_rva = 0, free_rva = 0;
  const char *gap = "";
  if (!offset_lookup(encode_anchor, &encode_rva, &gap) ||
      !offset_lookup("kColdJsonWriteOffset", &write_rva, &gap) ||
      !offset_lookup("kColdJsonBufferFreeOffset", &free_rva, &gap) ||
      !address_executable(image.base + encode_rva) || !address_executable(image.base + write_rva) ||
      !address_executable(image.base + free_rva))
    return false;
  const std::uint64_t json =
      crprobe_call5(image.base + encode_rva, reinterpret_cast<std::uint64_t>(object), 0, 0, 0, 0);
  if (json == 0) {
    // The client builder produced no object: the original's empty-result
    // branch is "{}", not a failed document.
    CRPROBE_LOGE("cold-home cosmetics: %s produced no JSON object; empty branch", encode_anchor);
    *out = "{}";
    return true;
  }
  struct StringBuilder {
    std::int32_t length = 1;
    std::int32_t capacity = 0;
    char *data = nullptr;
  } text;
  (void)crprobe_call5(image.base + write_rva, json, reinterpret_cast<std::uint64_t>(&text), 0, 0, 0);
  const bool ok = text.data != nullptr && text.length >= 3 && text.length <= 32768;
  if (ok) out->assign(text.data, static_cast<std::size_t>(text.length - 1));
  else *out = "{}";
  if (text.data != nullptr)
    (void)crprobe_call5(image.base + free_rva, reinterpret_cast<std::uint64_t>(text.data), 0, 0, 0, 0);
  release_json(reinterpret_cast<void *>(json));
  return true;
}

bool engine_cosmetics_json(std::string *out) {
  if (out == nullptr) return false;
  void *const home = g_local_cosmetic_home;
  if (home == nullptr) {
    // local_cosmetics.inc:23: no Home owner -> the document still publishes
    // with the empty cosmetics object.
    *out = "{}";
    return true;
  }
  // local_cosmetics.inc:24-33 reads +0x2f0/+0x2f8/+0x428 and the banner
  // layout +0x10. A constructor-allocated Home always has them; guarded reads
  // yield 0 for an absent/zeroed field exactly as the original raw read of
  // that field would, without turning the allowed branch into a rejection.
  void *const banners = home_field<void *>(home, kHomeBannerField);
  void *const layout = home_field<void *>(banners, kBannerLayoutField);
  std::string emotes, skins;
  if (!engine_cosmetic_object_json(home_field<void *>(home, kHomeEmoteCollectionField),
                                   "kColdCosmeticsEmoteJsonOffset", &emotes) ||
      !engine_cosmetic_object_json(home_field<void *>(home, kHomeSkinCollectionField),
                                   "kColdCosmeticsSkinJsonOffset", &skins)) {
    // Only an unlocated client codec anchor remains a hard mapping gap; the
    // stock unlock body that fills the collections is B11/CU-000265.
    CRPROBE_LOGE("cold-home cosmetics: codec anchor unavailable; document stays empty");
    return false;
  }
  *out = "{\"em\":" + emotes + ",\"sk\":" + skins + ",\"bn\":{\"bg\":" +
         std::to_string(home_field<int>(layout, kBannerBackgroundField)) + ",\"fg\":" +
         std::to_string(home_field<int>(layout, kBannerForegroundField)) + "}}";
  return true;
}

// ---- row CU-000259: current_local_deck_json (:100-152) ------------------
// D18/E19: the document is built from the live engine deck storage that the
// Home owner bound (Android g_local_deck_storage). Every object/accessor step
// is the original Android division: storage+0x10 modes, the rule key/selected
// key getters, the two storage maps and the deck card/support fields. The
// local codec is NOT used as a substitute. Any unreadable/unmapped step is
// the original's empty-document return.
bool engine_deck_document(std::string *out) {
  if (out == nullptr) return false;
  void *storage = home_deck_storage();
  if (storage == nullptr) return false;
  void *modes = home_field<void *>(storage, kDeckStorageModesField);
  if (modes == nullptr || home_field<int>(modes, 0xc) < 1) return false;
  void *mode = home_field<void **>(modes, 0)[0];
  std::uint64_t rule_value = 0;
  if (!site("0xff24f8 saved deck rule", reinterpret_cast<std::uint64_t>(mode), 0, 0, 0, 0, 0, 0, 0, 0, &rule_value))
    return false;
  void *rule = reinterpret_cast<void *>(rule_value);
  void *const rule_vtable = home_field<void *>(rule, 0);
  std::uint64_t key_fn = 0, selected_fn = 0;
  if (rule_vtable == nullptr ||
      !read_u64(reinterpret_cast<std::uint64_t>(rule_vtable) + 0x88, &key_fn) ||
      !read_u64(reinterpret_cast<std::uint64_t>(rule_vtable) + 0x90, &selected_fn) ||
      !address_executable(key_fn) || !address_executable(selected_fn))
    return false;
  void *const key = reinterpret_cast<void *>(crprobe_call5(key_fn, reinterpret_cast<std::uint64_t>(rule), 0, 0, 0, 0));
  void *const selected_key =
      reinterpret_cast<void *>(crprobe_call5(selected_fn, reinterpret_cast<std::uint64_t>(rule), 0, 0, 0, 0));
  std::uint64_t node_value = 0;
  if (!site("0xfc6b28 deck map find", reinterpret_cast<std::uint64_t>(storage) + kDeckStorageDeckMapField,
            reinterpret_cast<std::uint64_t>(key), 0, 0, 0, 0, 0, 0, 0, &node_value))
    return false;
  void *const node = reinterpret_cast<void *>(node_value);
  if (node == nullptr) return false;
  void *const decks = home_field<void *>(node, kMapNodeValueField);
  if (decks == nullptr) return false;
  std::uint64_t selected_value = 0;
  (void)site("0xc9f138 selection map find", reinterpret_cast<std::uint64_t>(storage) + kDeckStorageSelectionMapField,
             reinterpret_cast<std::uint64_t>(selected_key), 0, 0, 0, 0, 0, 0, 0, &selected_value);
  const int index = selected_value != 0 ? home_field<int>(reinterpret_cast<void *>(selected_value), kMapNodeValueField) : 0;
  const int deck_count = home_field<int>(decks, 0xc);
  if (index < 0 || index >= deck_count) return false;
  void *const deck = home_field<void **>(decks, 0)[index];
  if (deck == nullptr) return false;
  if (home_field<int>(deck, kDeckCardCountField) != 8) return false;
  if (home_field<int>(deck, kDeckFormSlotCountField) < 8) return false;
  void *const deck_vtable = home_field<void *>(deck, 0);
  std::uint64_t form_fn = 0;
  if (deck_vtable == nullptr || !read_u64(reinterpret_cast<std::uint64_t>(deck_vtable) + 0x168, &form_fn) ||
      !address_executable(form_fn))
    return false;
  std::size_t catalog_count = 0;
  const localstate::CardEntry *catalog = localstate::catalog(&catalog_count);
  if (catalog == nullptr || catalog_count == 0) return false;
  int ids[8] = {};
  std::string cards = "[", forms = "[", active = "[", names = "[", choices = "{";
  for (int slot = 0; slot != 8; ++slot) {
    void *const asset = home_field<void *>(deck, kDeckCardsField + static_cast<std::size_t>(slot) * sizeof(void *));
    if (asset == nullptr) return false;
    const int id = home_field<int>(asset, kAssetIdField);
    int availability = -1;
    for (std::size_t i = 0; i < catalog_count; ++i) {
      if (catalog[i].id == id) availability = catalog[i].forms;
    }
    if (availability < 0) return false;
    for (int earlier = 0; earlier < slot; ++earlier) {
      if (id == ids[earlier]) return false;
    }
    ids[slot] = id;
    // Android local_app_scene.inc:137 calls libg+0xdc25ec(asset), the class
    // getter that returns the address of the inline name String member
    // (`add x0,x0,#0x28; ret`); the reader below expects that object address,
    // not a loaded word. iOS twin 0x5EC13C is byte-identical (and sits in the
    // accessor run whose +0x40 entry is `ldr w0,[x0,#0x40]; ret`); the client
    // deserializer 0x5EB764 stores the String at +0x28 and the int32 id at
    // +0x40 on the same object. Call the same getter the original calls.
    std::uint64_t name_getter = 0;
    const char *name_gap = "";
    EngineImage name_image = {};
    engine_image(&name_image);
    if (!name_image.located || !offset_lookup("kColdAssetNameGetterOffset", &name_getter, &name_gap) ||
        !address_executable(name_image.base + name_getter))
      return false;
    const void *const native_name = reinterpret_cast<const void *>(
        crprobe_call5(name_image.base + name_getter, reinterpret_cast<std::uint64_t>(asset), 0, 0, 0, 0));
    if (native_name == nullptr) return false;
    char name[129] = {};
    std::size_t length = 0;
    if (!original_hero::read_bounded_libg_string_utf8(native_name, name, sizeof(name), &length)) return false;
    for (std::size_t i = 0; i < length; ++i) {
      if (name[i] == '"' || name[i] == '\\' || static_cast<unsigned char>(name[i]) < 32) return false;
    }
    const int form = static_cast<int>(crprobe_call5(form_fn, reinterpret_cast<std::uint64_t>(deck),
                                                  static_cast<std::uint64_t>(slot), 0, 0, 0));
    const int enabled = ((form == 1 && (availability & 1)) || (form == 2 && (availability & 2))) ? form : 0;
    if (slot != 0) {
      cards += ",";
      forms += ",";
      active += ",";
      names += ",";
      choices += ",";
    }
    cards += std::to_string(ids[slot]);
    forms += std::to_string(availability);
    active += std::to_string(enabled);
    names += "\"" + std::string(name, length) + "\"";
    choices += "\"" + std::string(name, length) + "\":" + std::to_string(form == 2 ? 2 : 1);
  }
  void *const supports = home_field<void *>(deck, kDeckSupportsField);
  const int support_count = home_field<int>(deck, kDeckSupportCountField);
  if (supports == nullptr || support_count != 1) return false;
  void *const tower = home_field<void *>(supports, 0);
  if (tower == nullptr) return false;
  const int tower_id = home_field<int>(tower, kAssetIdField);
  std::size_t support_catalog_count = 0;
  const localstate::CardEntry *support_catalog = localstate::support_catalog(&support_catalog_count);
  bool supported = false;
  if (support_catalog != nullptr) {
    for (std::size_t i = 0; i < support_catalog_count; ++i) {
      if (support_catalog[i].id == tower_id) supported = true;
    }
  }
  if (!supported) return false;
  std::string cosmetics;
  if (!engine_cosmetics_json(&cosmetics)) return false;
  *out = "{\"cards\":" + cards + "],\"forms\":" + forms + "],\"active\":" + active + "],\"names\":" + names +
         "],\"choices\":" + choices + "},\"slot\":" + std::to_string(index + 1) + ",\"tower\":" +
         std::to_string(tower_id) + ",\"cosmetics\":" + cosmetics + "}";
  return true;
}


// ===========================================================================
// K05/B11 -- engine persistence: local_deck_storage.inc + local_cosmetics.inc
//
// The Android block owns g_local_deck_storage / g_local_decks_restoring /
// g_local_deck_digest and g_local_cosmetic_home / g_local_cosmetic_digest.
// The bodies below are the original ones: the same 3-word envelope
// (magic, size, FNV-1a), the same engine byte-stream codec per member, the
// same write-on-change plus temp+fsync+rename commit, and the same failure
// side effects. The only substituted mechanism is how each engine entry is
// reached (generated build-time anchors instead of a libg base offset).
// ===========================================================================

// local_deck_storage.inc:2-4 / local_cosmetics.inc:2-3.
static std::uint64_t g_local_deck_digest = 0;
static std::uint64_t g_local_cosmetic_digest = 0;

// local_deck_storage.inc:1 / local_cosmetics.inc:5 file names; :16-17 and
// :41-42 stream magic and size bounds. The Android directory is the
// app-private files dir; localstate::local_state_path() is the port's
// app-private state directory (same role, mechanism substitution).
constexpr const char *kLocalDeckFileName = "firstlight-decks-v1.bin";
constexpr const char *kLocalCosmeticFileName = "firstlight-cosmetics-v1.bin";
constexpr std::uint64_t kLocalDeckMagic = 0x3144434c46313535ull;
constexpr std::uint64_t kLocalCosmeticMagic = 0x31534f434c463135ull;
constexpr int kLocalDeckMinBytes = 16;
constexpr int kLocalDeckMaxBytes = 2097152;
constexpr int kLocalCosmeticMinBytes = 8;
constexpr int kLocalCosmeticMaxBytes = 262144;

// local_cosmetics.inc:6-7 member -> encoder/decoder table.
struct LocalCosmeticCodec {
  std::size_t member;
  const char *encode;
  const char *decode;
};
constexpr LocalCosmeticCodec kLocalCosmeticCodecs[] = {
    {0x2f0, "0xfb448c cosmetic emote encode", "0xfb46f0 cosmetic emote decode"},
    {0x2f8, "0x1155864 cosmetic skin encode", "0x11559b0 cosmetic skin decode"},
    {0x428, "0xf81018 banner encode", "0xf811ec banner decode"},
};

// Port-only evidence surface for the original void writers (their contract
// stays void; the probe verbs read this instead of inventing a return value).
static LocalPersistStatus g_local_deck_persist_status;
static LocalPersistStatus g_local_cosmetic_persist_status;
LocalPersistStatus local_deck_persist_status() { return g_local_deck_persist_status; }
LocalPersistStatus local_cosmetic_persist_status() { return g_local_cosmetic_persist_status; }

namespace {

// g_game_state_new(0x80) .. 0x1212088 .. g_game_state_delete: the stream
// ownership pair both loaders and both writers use.
void *open_byte_stream() {
  void *stream = nullptr;
  if (!engine_alloc(0x80, &stream)) return nullptr;
  return stream;
}

void close_byte_stream(void *stream) {
  if (stream == nullptr) return;
  (void)site("0x1212088 byte stream dtor", reinterpret_cast<std::uint64_t>(stream), 0, 0, 0, 0, 0, 0, 0, 0,
             nullptr);
  g_engine.deallocate(stream);
}

}  // namespace

// local_cosmetics.inc:36-58: decode the saved member streams into the live
// Home collections. Missing anchors fail closed after the stream is released;
// the collections are never filled from the probe model.
bool load_local_cosmetics(void *home) {
  g_local_cosmetic_digest = 0;
  LocalPersistStatus status;
  status.detail = "no-save";
  if (home == nullptr) {
    status.detail = "home-null";
    g_local_cosmetic_persist_status = status;
    return false;
  }
  std::string payload;
  std::uint64_t digest = 0;
  std::string error;
  if (!localstate::read_state_envelope(kLocalCosmeticFileName, kLocalCosmeticMagic, kLocalCosmeticMinBytes,
                                       kLocalCosmeticMaxBytes, &payload, &digest, &error)) {
    status.detail = error == "invalid-header" ? "invalid-header"
                    : error == "invalid-checksum" ? "invalid-checksum"
                                                  : "no-save";
    g_local_cosmetic_persist_status = status;
    return false;
  }
  void *stream = open_byte_stream();
  if (stream == nullptr) {
    status.detail = "stream-alloc";
    g_local_cosmetic_persist_status = status;
    return false;
  }
  int consumed = 0;
  bool decoded = site("0x1211f58 byte stream assign", reinterpret_cast<std::uint64_t>(stream),
                      reinterpret_cast<std::uint64_t>(payload.data()),
                      static_cast<std::uint64_t>(payload.size()), 0, 0, 0, 0, 0, 0, nullptr);
  if (decoded) {
    for (const LocalCosmeticCodec &codec : kLocalCosmeticCodecs) {
      void *member = home_field<void *>(home, codec.member);
      if (!site(codec.decode, reinterpret_cast<std::uint64_t>(member), reinterpret_cast<std::uint64_t>(stream),
                0, 0, 0, 0, 0, 0, 0, nullptr)) {
        decoded = false;
        break;
      }
    }
  }
  if (decoded) consumed = home_field<int>(stream, 0x14);
  close_byte_stream(stream);
  if (!decoded) {
    status.detail = "decode-anchor";
    g_local_cosmetic_persist_status = status;
    CRPROBE_LOGE("local-cosmetics: engine decode anchor unavailable; restored=false");
    return false;
  }
  const bool restored = consumed == static_cast<int>(payload.size());
  if (restored) g_local_cosmetic_digest = digest;
  status.ok = true;
  status.bytes = static_cast<int>(payload.size());
  status.digest = digest;
  status.detail = restored ? "restored" : "short-read";
  g_local_cosmetic_persist_status = status;
  CRPROBE_LOGI("local-cosmetics restored=%d bytes=%zu consumed=%d", restored, payload.size(), consumed);
  return restored;
}

// local_deck_storage.inc:12-34.
bool load_local_decks(void *storage) {
  // local_deck_storage.inc:12-34 does NOT clear the digest/restore flag at
  // entry. Only a valid envelope updates :31-32; a missing/corrupt/decode-
  // failed read leaves the previous state in place (the caller still takes
  // the default-fill branch on the false return).
  LocalPersistStatus status;
  status.detail = "no-save";
  if (storage == nullptr) {
    status.detail = "storage-null";
    g_local_deck_persist_status = status;
    return false;
  }
  std::string payload;
  std::uint64_t digest = 0;
  std::string error;
  if (!localstate::read_state_envelope(kLocalDeckFileName, kLocalDeckMagic, kLocalDeckMinBytes, kLocalDeckMaxBytes,
                                       &payload, &digest, &error)) {
    status.detail = error == "invalid-header" ? "invalid-header"
                    : error == "invalid-checksum" ? "invalid-checksum"
                                                  : "no-save";
    g_local_deck_persist_status = status;
    return false;
  }
  void *stream = open_byte_stream();
  if (stream == nullptr) {
    status.detail = "stream-alloc";
    g_local_deck_persist_status = status;
    return false;
  }
  int consumed = 0;
  bool decoded =
      site("0x1211f58 byte stream assign", reinterpret_cast<std::uint64_t>(stream),
           reinterpret_cast<std::uint64_t>(payload.data()), static_cast<std::uint64_t>(payload.size()), 0, 0,
           0, 0, 0, 0, nullptr) &&
      site("0xfc37cc deck storage decode", reinterpret_cast<std::uint64_t>(storage),
           reinterpret_cast<std::uint64_t>(stream), 0, 0, 0, 0, 0, 0, 0, nullptr);
  if (decoded) consumed = home_field<int>(stream, 0x14);
  close_byte_stream(stream);
  if (!decoded) {
    status.detail = "decode-anchor";
    g_local_deck_persist_status = status;
    CRPROBE_LOGE("local-decks: engine decode anchor unavailable; using default fill");
    return false;
  }
  // :30-33 keeps the digest of the bytes it read even on a short consume; the
  // return value and the restore flag report the mismatch.
  g_local_deck_digest = digest;
  g_local_decks_restoring = consumed == static_cast<int>(payload.size());
  status.ok = true;
  status.bytes = static_cast<int>(payload.size());
  status.digest = digest;
  status.detail = g_local_decks_restoring ? "restored" : "short-read";
  g_local_deck_persist_status = status;
  CRPROBE_LOGI("local-decks restored bytes=%zu consumed=%d digest=%llu", payload.size(), consumed,
               static_cast<unsigned long long>(digest));
  return g_local_decks_restoring;
}

// local_deck_storage.inc:36-58.
void save_local_decks() {
  LocalPersistStatus status;
  status.detail = "not-bound";
  if (g_local_deck_storage == nullptr) {
    g_local_deck_persist_status = status;
    return;
  }
  void *stream = open_byte_stream();
  if (stream == nullptr) {
    status.detail = "stream-alloc";
    g_local_deck_persist_status = status;
    return;
  }
  status.detail = "encode-anchor";
  std::uint64_t digest = 0;
  bool encoded = site("0x1211ef4 byte stream ctor", reinterpret_cast<std::uint64_t>(stream), 4096, 0, 0, 0, 0, 0,
                      0, 0, nullptr) &&
                 site("0xfc34d4 deck storage encode", reinterpret_cast<std::uint64_t>(g_local_deck_storage),
                      reinterpret_cast<std::uint64_t>(stream), 0, 0, 0, 0, 0, 0, 0, nullptr);
  if (encoded) {
    const int size = home_field<int>(stream, 0x14);
    const std::uint8_t *data = home_field<const std::uint8_t *>(stream, 0x30);
    status.bytes = size;
    if (size >= kLocalDeckMinBytes && size <= kLocalDeckMaxBytes && data != nullptr &&
        process_range_is_readable(data, static_cast<std::size_t>(size))) {
      digest = localstate::local_deck_digest(data, static_cast<std::size_t>(size));
      status.digest = digest;
      status.ok = true;
      status.detail = "unchanged";
      if (digest != g_local_deck_digest) {
        bool changed = false;
        std::string write_error;
        if (localstate::write_state_envelope(
                                             kLocalDeckFileName, kLocalDeckMagic,
                                             std::string(reinterpret_cast<const char *>(data),
                                                         static_cast<std::size_t>(size)),
                                             &g_local_deck_digest, &changed, &write_error)) {
          status.wrote = changed;
          status.detail = changed ? "written" : "unchanged";
        } else {
          status.ok = false;
          status.detail = "write-failed";
        }
      }
    } else {
      status.ok = false;
      status.detail = "size-rejected";
    }
  }
  close_byte_stream(stream);
  g_local_deck_persist_status = status;
  CRPROBE_LOGI("local-decks saved=%d bytes=%d digest=%llu", status.wrote, status.bytes,
               static_cast<unsigned long long>(digest));
}

// local_cosmetics.inc:60-83.
void save_local_cosmetics() {
  LocalPersistStatus status;
  status.detail = "not-bound";
  if (g_local_deck_storage == nullptr || g_local_cosmetic_home == nullptr) {
    g_local_cosmetic_persist_status = status;
    return;
  }
  void *stream = open_byte_stream();
  if (stream == nullptr) {
    status.detail = "stream-alloc";
    g_local_cosmetic_persist_status = status;
    return;
  }
  status.detail = "encode-anchor";
  std::uint64_t digest = 0;
  bool encoded = site("0x1211ef4 byte stream ctor", reinterpret_cast<std::uint64_t>(stream), 8192, 0, 0, 0, 0, 0,
                      0, 0, nullptr);
  if (encoded) {
    for (const LocalCosmeticCodec &codec : kLocalCosmeticCodecs) {
      void *member = home_field<void *>(g_local_cosmetic_home, codec.member);
      if (!site(codec.encode, reinterpret_cast<std::uint64_t>(member), reinterpret_cast<std::uint64_t>(stream),
                0, 0, 0, 0, 0, 0, 0, nullptr)) {
        encoded = false;
        break;
      }
    }
  }
  if (encoded) {
    const int size = home_field<int>(stream, 0x14);
    const std::uint8_t *data = home_field<const std::uint8_t *>(stream, 0x30);
    status.bytes = size;
    if (size >= kLocalCosmeticMinBytes && size <= kLocalCosmeticMaxBytes && data != nullptr &&
        process_range_is_readable(data, static_cast<std::size_t>(size))) {
      digest = localstate::local_deck_digest(data, static_cast<std::size_t>(size));
      status.digest = digest;
      status.ok = true;
      status.detail = "unchanged";
      if (digest != g_local_cosmetic_digest) {
        bool changed = false;
        std::string write_error;
        if (localstate::write_state_envelope(
                                             kLocalCosmeticFileName, kLocalCosmeticMagic,
                                             std::string(reinterpret_cast<const char *>(data),
                                                         static_cast<std::size_t>(size)),
                                             &g_local_cosmetic_digest, &changed, &write_error)) {
          status.wrote = changed;
          status.detail = changed ? "written" : "unchanged";
        } else {
          status.ok = false;
          status.detail = "write-failed";
        }
      }
    } else {
      status.ok = false;
      status.detail = "size-rejected";
    }
  }
  close_byte_stream(stream);
  g_local_cosmetic_persist_status = status;
  CRPROBE_LOGI("local-cosmetics saved=%d bytes=%d digest=%llu", status.wrote, status.bytes,
               static_cast<unsigned long long>(digest));
}

// local_cosmetics.inc:85-141.
void unlock_local_cosmetics(void *home, void *context) {
  // :86 restore first; :87 clears the digest before the read (in the loader).
  const bool restored = load_local_cosmetics(home);
  void *emotes = home_field<void *>(home, kHomeEmoteCollectionField);
  int available = 0;
  int defaults = 0;
  std::uint64_t catalog_value = 0;
  // :89-90 the catalog getter, then entry[0] (array) and +0xc (count). The
  // catalog loop needs the live collection; a null member is the constructor's
  // own missing state and is left alone (the original raw read would fault).
  if (emotes != nullptr &&
      site("0xdd3348 cosmetic emote catalog", reinterpret_cast<std::uint64_t>(context), 0, 0, 0, 0, 0, 0, 0, 0,
           &catalog_value)) {
    void *catalog = home_field<void *>(reinterpret_cast<void *>(catalog_value), 0);
    void *entries = home_field<void *>(catalog, 0);
    const int count = home_field<int>(catalog, 0xc);
    for (int index = 0; index < count && index < 4096; ++index) {
      std::uint64_t entry_value = 0;
      if (entries == nullptr ||
          !read_u64(reinterpret_cast<std::uint64_t>(entries) +
                        static_cast<std::size_t>(index) * sizeof(void *),
                    &entry_value) ||
          entry_value == 0)
        continue;
      void *entry = reinterpret_cast<void *>(entry_value);
      // :91-92 the Collection also lists two offer emotes whose Available
      // flag is off (0x99/0x9a).
      if (home_field<std::uint8_t>(entry, 0x99) == 0 && home_field<std::uint8_t>(entry, 0x9a) == 0) continue;
      ++available;
      std::uint64_t owned = 0;
      if (!site("0xfb4c98 cosmetic emote owned", reinterpret_cast<std::uint64_t>(emotes), entry_value, 0, 0, 0,
                0, 0, 0, 0, &owned)) {
        // Fail closed: without the ownership test the port must not invent an
        // owned id. The catalog anchor stays the recorded mapping gap.
        CRPROBE_LOGE("local-cosmetics: emote ownership anchor unavailable; owned set left empty");
        continue;
      }
      if (owned == 0) {
        // :95-104 the owned vector owns cloned Long ids (no reward/analytics
        // callback).
        void *vector = static_cast<std::uint8_t *>(emotes) + 0x40;
        const int used = home_field<int>(vector, 0xc);
        const int capacity = home_field<int>(vector, 8);
        if (used >= capacity) {
          const int grown = used * 2 > 8 ? used * 2 : 8;
          (void)site("0xeec3f8 vector reserve", reinterpret_cast<std::uint64_t>(vector),
                     static_cast<std::uint64_t>(grown), 0, 0, 0, 0, 0, 0, 0, nullptr);
        }
        std::uint64_t clone = 0;
        if (!site("0x121aa5c cosmetic entry clone", entry_value, 0, 0, 0, 0, 0, 0, 0, 0, &clone)) {
          CRPROBE_LOGE("local-cosmetics: emote clone anchor unavailable; owned set left empty");
          continue;
        }
        void *items = home_field<void *>(vector, 0);
        if (items == nullptr) continue;
        home_write(items, static_cast<std::size_t>(used) * sizeof(void *), &clone, sizeof(clone));
        const int next = used + 1;
        home_store(vector, 0xc, next);
      }
      // :105-108 first-Home defaults: only when nothing was restored.
      if (!restored && defaults < 8 && home_field<std::uint8_t>(entry, 0x98) != 0) {
        void *slot = home_field<void *>(emotes, 0x50 + static_cast<std::size_t>(defaults) * sizeof(void *));
        // local_cosmetics.inc:108-109: memcpy(slot, entry, 8) copies the
        // entry object's first 8 bytes (the Long id), never the stack
        // address of the entry variable.
        if (slot != nullptr) home_write(slot, 0, entry, sizeof(void *));
        ++defaults;
      }
    }
  } else {
    CRPROBE_LOGE("local-cosmetics: emote catalog anchor unavailable; collections stay empty");
  }
  // :110-124 collectable skins: entry+0x68 vtable 0x70 predicate, 0x30 id.
  void *skins = home_field<void *>(home, kHomeSkinCollectionField);
  int collectable = 0;
  void *skin_entries = home_field<void *>(skins, 0x10);
  const int skin_count = home_field<int>(skins, 0x1c);
  for (int index = 0; index < skin_count && index < 4096; ++index) {
    std::uint64_t entry_value = 0;
    if (skin_entries == nullptr ||
        !read_u64(reinterpret_cast<std::uint64_t>(skin_entries) +
                      static_cast<std::size_t>(index) * sizeof(void *),
                  &entry_value) ||
        entry_value == 0)
      continue;
    void *item = reinterpret_cast<void *>(entry_value + 0x68);
    std::uint64_t vtable = 0;
    if (!read_u64(reinterpret_cast<std::uint64_t>(item), &vtable) || vtable == 0) continue;
    std::uint64_t collectable_fn = 0;
    std::uint64_t id_fn = 0;
    if (!read_u64(vtable + 0x70, &collectable_fn) || !address_executable(collectable_fn)) continue;
    if (!read_u64(vtable + 0x30, &id_fn) || !address_executable(id_fn)) continue;
    if (crprobe_call5(collectable_fn, reinterpret_cast<std::uint64_t>(item), 0, 0, 0, 0) == 0) continue;
    const int id = static_cast<int>(crprobe_call5(id_fn, reinterpret_cast<std::uint64_t>(item), 0, 0, 0, 0));
    if (site("0x11563ec cosmetic skin collect", reinterpret_cast<std::uint64_t>(skins),
             static_cast<std::uint64_t>(id), 0, 0, 0, 0, 0, 0, 0, nullptr))
      ++collectable;
  }
  // :125-126 no unread reward badges after a local unlock.
  home_store(skins, 0x3c, 0);
  // :127-136 enabled banners (entry+0xc flag).
  void *banners = home_field<void *>(home, kHomeBannerField);
  int enabled = 0;
  std::uint64_t banner_catalog_value = 0;
  if (site("0xdd3350 cosmetic banner catalog", reinterpret_cast<std::uint64_t>(context), 0, 0, 0, 0, 0, 0, 0,
           0, &banner_catalog_value)) {
    void *banner_catalog = home_field<void *>(reinterpret_cast<void *>(banner_catalog_value), 0);
    const int banner_count = home_field<int>(banner_catalog, 0xc);
    void *banner_entries = home_field<void *>(banner_catalog, 0);
    for (int index = 0; index < banner_count && index < 8192; ++index) {
      std::uint64_t entry_value = 0;
      if (banner_entries == nullptr ||
          !read_u64(reinterpret_cast<std::uint64_t>(banner_entries) +
                        static_cast<std::size_t>(index) * sizeof(void *),
                    &entry_value) ||
          entry_value == 0)
        continue;
      void *entry = reinterpret_cast<void *>(entry_value);
      if (home_field<std::uint8_t>(entry, 0xc) == 0) continue;
      if (site("0xf802e4 banner enable", reinterpret_cast<std::uint64_t>(banners), entry_value, 0, 0, 0, 0, 0, 0,
               0, nullptr))
        ++enabled;
    }
  } else {
    CRPROBE_LOGE("local-cosmetics: banner catalog anchor unavailable; banners stay empty");
  }
  home_store(banners, 0x34, 0);
  // :139 the owner is published last, exactly like the original.
  g_local_cosmetic_home = home;
  CRPROBE_LOGI("local-cosmetics unlocked emotes=%d/%d skins=%d/%d banners=%d/%d", available,
               home_field<int>(home_field<void *>(reinterpret_cast<void *>(catalog_value), 0), 0xc),
               collectable, skin_count, enabled,
               home_field<int>(home_field<void *>(reinterpret_cast<void *>(banner_catalog_value), 0), 0xc));
}

// The Android gate g_offline_control_session_active, exposed so the Home
// dispatch bodies read the real session state instead of the probe model.
bool offline_session_active() {
  return g_offline_control_session_active.load(std::memory_order_acquire);
}

// Android cr_replay_probe.cpp:9413-9417 JNI_OnLoad under FIRSTLIGHT_LOCAL_APP:
// the product arms the offline-control session before the engine starts.
// probe_bootstrap.cpp calls this at process start (the iOS equivalent).
void initialize_offline_control_session() {
  g_offline_control_session_active.store(true, std::memory_order_release);
}

// ---- row CU-000229: cold_home_update (:8-35) -----------------------------
void cold_home_update(void *scene, float first, float second) {
  if (offline_session_active() && scene != nullptr) {
    // Skip the online terms prompt without accepting terms or sending a command.
    const std::uint8_t ack = 1;
    if (home_readable(static_cast<std::uint8_t *>(scene) + kHomeTermsAckField, 1))
      home_write(scene, kHomeTermsAckField, &ack, sizeof(ack));
  }
  if (g_original_cold_home_update != nullptr) g_original_cold_home_update(scene, first, second);
  if (g_local_home_initializing && g_local_cosmetic_home != nullptr) {
    // First-Home setup grants the default Princess again after the constructor;
    // normalize that native grant only after setup, alongside restored decks.
    void *collection_owner = home_field<void *>(g_local_cosmetic_home, 0x28);
    void *collection = home_field<void *>(collection_owner, 0);
    void *const supports = home_field<void *>(collection, 0x20);
    const int count = home_field<int>(collection, 0x2c);
    std::size_t support_count = 0;
    const localstate::CardEntry *support_cards = localstate::support_catalog(&support_count);
    if (supports != nullptr && support_cards != nullptr) {
      for (int i = 0; i < count && i < 16; ++i) {
        void *support = static_cast<void **>(supports)[i];
        void *asset = home_field<void *>(support, 0x18);
        const int asset_id = home_field<int>(asset, 0x40);
        for (std::size_t k = 0; k < support_count; ++k) {
          if (support_cards[k].id != asset_id) continue;
          CRPROBE_LOGI("local-home fixed tower id=%d level=%d -> %d", support_cards[k].id,
                       home_field<int>(support, 0x20), support_cards[k].level);
          const int level = support_cards[k].level;
          home_store(support, 0x20, level);
        }
      }
    }
    g_local_home_initializing = false;
  }
  g_local_decks_restoring = false;
  static unsigned save_frames = 0;
  if (offline_session_active() && ++save_frames % kLocalHomeSaveFrames == 0) {
    save_local_decks();
    save_local_cosmetics();
  }
}

// ---- row CU-000230: install_cold_home_update (:36-44) --------------------
//
// Decision A (C03-D): the iOS Home update entry is redirected ON DISK by
// patch_app_buildtime.py (site 0x36EBC8 -> cave stub).  This runtime never
// writes __TEXT: it verifies the build-time artefact and publishes one
// function pointer into the writable __crprobe_slots entry.
//
// Order matters (A5/A6): the stock trampoline MUST be bound before the slot
// is published.  The wrapper calls g_original_cold_home_update, and the
// trampoline is the cave trampoline that replays the displaced entry word
// and branches to site+4.  Binding site+4 instead would skip the displaced
// `sub sp, sp, #0x170` and corrupt the stock frame.
namespace {

bool cold_home_cave_stamp_ok(std::uintptr_t base) {
  std::uint8_t header[16] = {};
  const std::uint64_t stamp = base + buildtime_patch::kColdHomeCaveOffset +
                              buildtime_patch::kColdHomeCaveStampOffset;
  if (!read_bytes(stamp, header, sizeof(header))) return false;
  if (std::memcmp(header, buildtime_patch::kColdHomeCaveMagic,
                  sizeof(buildtime_patch::kColdHomeCaveMagic)) != 0)
    return false;
  std::uint32_t schema = 0;
  std::uint32_t crc = 0;
  std::memcpy(&schema, header + 8, sizeof(schema));
  std::memcpy(&crc, header + 12, sizeof(crc));
  if (schema != buildtime_patch::kSchema) return false;
  std::uint8_t code[static_cast<std::size_t>(buildtime_patch::kColdHomeCaveCodeSize)] = {};
  if (!read_bytes(base + buildtime_patch::kColdHomeCaveOffset, code, sizeof(code))) return false;
  std::uint32_t value = 0x811C9DC5u;
  for (std::size_t index = 0; index < sizeof(code); ++index) {
    value ^= code[index];
    value *= 0x01000193u;
  }
  return value == crc && crc == buildtime_patch::kColdHomeCaveCodeFnv1a32;
}

}  // namespace

bool install_cold_home_update(std::uintptr_t base) {
  // A2: the site RVA is an evidence-table anchor, not a value this batch may
  // invent.  It is registered by evidence JSON -> gen_offsets.py.
  std::uint64_t site_offset = 0;
  const char *gap = "";
  if (!offset_lookup("kColdHomeUpdateHookOffset", &site_offset, &gap)) {
    CRPROBE_LOGE("cold-home update hook not installed: kColdHomeUpdateHookOffset %s",
                 gap != nullptr && gap[0] != '\0' ? gap : "absent");
    return false;
  }
  if (site_offset != buildtime_patch::kColdHomeUpdateSiteOffset) {
    CRPROBE_LOGE("cold-home update hook not installed: site 0x%llx != build-time 0x%llx",
                 static_cast<unsigned long long>(site_offset),
                 static_cast<unsigned long long>(buildtime_patch::kColdHomeUpdateSiteOffset));
    return false;
  }
  // The site must already carry the emitted branch word (patched app).
  std::uint32_t site_word = 0;
  if (!read_u32(base + site_offset, &site_word) ||
      site_word != buildtime_patch::kColdHomeUpdateSiteWord) {
    CRPROBE_LOGE("cold-home update hook not installed: site word 0x%08x != 0x%08x",
                 site_word, buildtime_patch::kColdHomeUpdateSiteWord);
    return false;
  }
  // The cave stub/trampoline stamp must match the generated FNV.
  if (!cold_home_cave_stamp_ok(base)) {
    CRPROBE_LOGE("cold-home update hook not installed: kColdHomeCaveCodeFnv1a32 mismatch");
    return false;
  }
  const std::uint64_t slot = base + buildtime_patch::kColdHomeUpdateSlotOffset;
  bool mapped = false, writable = false;
  if (!address_region_facts(slot, &mapped, nullptr, &writable, nullptr) || !mapped || !writable) {
    CRPROBE_LOGE("cold-home update hook not installed: kColdHomeUpdateSlotOffset not writable");
    return false;
  }
  if (slot % alignof(std::uint64_t) != 0) return false;
  const auto adapter = reinterpret_cast<std::uint64_t>(&cold_home_update);
  auto trampoline = reinterpret_cast<void (*)(void *, float, float)>(
      base + buildtime_patch::kColdHomeUpdateStockTrampolineOffset);
  std::uint64_t existing = __atomic_load_n(reinterpret_cast<const std::uint64_t *>(slot), __ATOMIC_ACQUIRE);
  if (existing != 0) {
    return existing == adapter && g_original_cold_home_update == trampoline;
  }
  // A4/A5: bind the STOCK TRAMPOLINE (cave), never the continuation, and
  // only then publish.  A failed bind leaves the slot zero.
  if (!bind_original_home_update(trampoline)) {
    CRPROBE_LOGE("cold-home update hook not installed: kColdHomeUpdateStockTrampolineOffset bind failed");
    return false;
  }
  if (!__atomic_compare_exchange_n(reinterpret_cast<std::uint64_t *>(slot), &existing,
                                   adapter, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    return existing == adapter && g_original_cold_home_update == trampoline;
  }
  CRPROBE_LOGI("cold-home update hook installed via build-time site 0x%llx slot 0x%llx",
               static_cast<unsigned long long>(site_offset),
               static_cast<unsigned long long>(buildtime_patch::kColdHomeUpdateSlotOffset));
  return true;
}

// ---- row CU-000234: start_cold_home_scene (:123-233) ---------------------
// Android identity-sync constant: libg+0x19b3ba8 holds the messaging object and
// 0xad9478(messaging,0,1) is the stock identity setter. The iOS twins are the
// documented constants in probe_engine_bridge.cpp:6100 (0x15C0330 global,
// 0x2C64A0 setter); they are used only through executable/readable gates.
constexpr std::uint64_t kIosIdentityGlobal = 0x15C0330ull;
constexpr std::uint64_t kIosIdentitySetter = 0x2C64A0ull;

bool start_cold_home_scene(void *parsed, void *context_a, void *context_b) {
  g_start_evidence = {};
#if !defined(FIRSTLIGHT_LOCAL_APP)
  // cold_home_scene.inc:123-126 rechecks the live window at the Home entry.
  if (!cold_clone::adapter::isolated()) {
    g_start_evidence.blocked = "admission-isolation";
    return false;
  }
#endif
  if (!engine_bound()) {
    g_start_evidence.blocked = "engine-unbound";
    return false;
  }
  EngineImage image = {};
  engine_image(&image);
  if (!image.located) {
    g_start_evidence.blocked = "engine-not-located";
    return false;
  }
  const std::uint64_t base = image.base;
  std::uint64_t singleton_offset = 0;
  const char *gap = "";
  if (!offset_lookup("kLiveSingletonGlobalOffset", &singleton_offset, &gap)) {
    g_start_evidence.blocked = "singleton-global-absent";
    return false;
  }
  std::uint64_t singleton_root = 0;
  if (!read_u64(base + singleton_offset, &singleton_root) || singleton_root == 0) {
    g_start_evidence.blocked = "singleton-null";
    return false;
  }
  void *singleton = reinterpret_cast<void *>(singleton_root);
  std::uint64_t messaging = 0;
  if (!read_u64(base + kIosIdentityGlobal, &messaging) || messaging == 0) {
    g_start_evidence.blocked = "messaging-identity-unavailable";
    return false;
  }
  // cold_home_scene.inc:129: the stock body requires the messaging object to
  // be readable for 0x40 before the identity setter. Keep the same
  // fail-closed branch instead of calling the setter on an unverified pointer.
  if (!home_readable(reinterpret_cast<void *>(messaging), 0x40)) {
    g_start_evidence.blocked = "messaging-unreadable";
    return false;
  }
  if (!address_executable(base + kIosIdentitySetter)) {
    g_start_evidence.blocked = "identity-setter-not-executable";
    return false;
  }
  (void)crprobe_call5(base + kIosIdentitySetter, messaging, 0, 1, 0, 0);
  g_start_evidence.identity_synced = true;

  void *source = nullptr;
  if (!engine_alloc(0x230, &source)) {
    g_start_evidence.blocked = "source-allocation";
    return false;
  }
  if (!site("0x710d18 manager ctor", reinterpret_cast<std::uint64_t>(source), 1, reinterpret_cast<std::uint64_t>(context_a), reinterpret_cast<std::uint64_t>(context_b), 0, 0, 0, 0, 0, nullptr) ||
      !site("0x710f90 manager setup", reinterpret_cast<std::uint64_t>(source), 1, 0, 0, 0, 0, 0, 0, 0, nullptr) ||
      !site("0x711808 manager load", reinterpret_cast<std::uint64_t>(source), reinterpret_cast<std::uint64_t>(parsed), 0, 0, 0, 0, 0, 0, 0, nullptr)) {
    g_start_evidence.blocked = "source-construct-load";
    return false;
  }
  g_start_evidence.source_constructed = true;
  void *profile = home_field<void *>(source, 0xd8);
  if (!home_readable(profile, 0x208)) {
    g_start_evidence.blocked = "profile-unreadable";
    return false;
  }
  // Profile name/tutorial update (Android 0xce15c0, 0x1160c7c, 0xce386c, 0xce65e4).
  std::uint64_t tutorial_matches = 0;
  if (!site("0xce15c0 name chosen", reinterpret_cast<std::uint64_t>(profile), 1, 0, 0, 0, 0, 0, 0, 0, nullptr) ||
      !site("0x1160c7c tutorial matches", reinterpret_cast<std::uint64_t>(context_a), static_cast<std::uint64_t>(home_field<int>(profile, 0x188)), 0, 0, 0, 0, 0, 0, 0, &tutorial_matches) ||
      !site("0xce386c profile tutorial", reinterpret_cast<std::uint64_t>(profile), tutorial_matches, 0, 0, 0, 0, 0, 0, 0, nullptr) ||
      !site("0xce65e4 profile finalize", reinterpret_cast<std::uint64_t>(profile), 0, 0, 0, 0, 0, 0, 0, 0, nullptr)) {
    g_start_evidence.blocked = "profile-update";
    return false;
  }
  g_start_evidence.profile_updated = true;
  CRPROBE_LOGI("cold-home named profile tutorialMatches=%d", static_cast<int>(tutorial_matches));
  {
    void *arena = home_field<void *>(profile, 0x160);
    std::uint64_t tutorial_done = 0;
    (void)site("0xce77bc tutorial done", reinterpret_cast<std::uint64_t>(profile), 0, 0, 0, 0, 0, 0, 0, 0, &tutorial_done);
    CRPROBE_LOGI("cold-home profile arena=%d tutorialDone=%d trophies=%d level=%d",
                 arena != nullptr ? home_field<int>(arena, 0x40) : -1, static_cast<int>(tutorial_done),
                 home_field<int>(profile, 0x88), home_field<int>(profile, 0xe8));
  }
  void *home = nullptr;
  if (!engine_alloc(0x570, &home)) {
    g_start_evidence.blocked = "home-allocation";
    return false;
  }
  if (!site("0xf948a4 home ctor", reinterpret_cast<std::uint64_t>(home), reinterpret_cast<std::uint64_t>(context_a), reinterpret_cast<std::uint64_t>(context_b), 0, 0, 0, 0, 0, 0, nullptr)) {
    g_start_evidence.blocked = "home-ctor-site";
    return false;
  }
  g_start_evidence.home_constructed = true;
  (void)site("0xf9cbbc account promotion dismiss", reinterpret_cast<std::uint64_t>(home), 11, 1, 0, 0, 0, 0, 0, 0, nullptr);
  CRPROBE_LOGI("cold-home constructed home=1 profile=1 homeId=%d", home_field<void *>(home, 0x20) != nullptr ? 1 : 0);

  // Owned collection (Android 0xfcc3f0 ctor, 0xf8f1f0 attach, 0xfeedb8 decode,
  // 0xfcc634 insert). The catalog is the pinned local_card_catalog.inc table,
  // exported by the iOS local store.
  void *collection = nullptr;
  if (!engine_alloc(0x48, &collection) ||
      !site("0xfcc3f0 collection ctor", reinterpret_cast<std::uint64_t>(collection), reinterpret_cast<std::uint64_t>(context_a), 0, 0, 0, 0, 0, 0, 0, nullptr)) {
    g_start_evidence.blocked = "collection-ctor-site";
    return false;
  }
  void *collection_owner = home_field<void *>(home, 0x28);
  (void)site("0xf8f1f0 collection attach", reinterpret_cast<std::uint64_t>(collection_owner), reinterpret_cast<std::uint64_t>(collection), 0, 0, 0, 0, 0, 0, 0, nullptr);
  std::size_t catalog_count = 0;
  const localstate::CardEntry *catalog = localstate::catalog(&catalog_count);
  if (catalog == nullptr || catalog_count == 0) {
    g_start_evidence.blocked = "card-catalog";
    return false;
  }
  for (std::size_t index = 0; index < catalog_count; ++index) {
    const localstate::CardEntry &entry = catalog[index];
    char text[192] = {};
    std::snprintf(text, sizeof(text), "{\"d\":%d,\"t\":0,\"l\":%d,\"el\":%d,\"c\":0}", entry.id, entry.level,
                  entry.forms);
    void *json = parse_json(text);
    std::uint64_t card = 0;
    if (!site("0xfeedb8 card decode", reinterpret_cast<std::uint64_t>(context_a), reinterpret_cast<std::uint64_t>(json), 0, 0, 0, 0, 0, 0, 0, &card)) {
      release_json(json);
      g_start_evidence.blocked = "card-decode-site";
      return false;
    }
    release_json(json);
    std::uint64_t inserted = 0;
    if (card == 0 ||
        !site("0xfcc634 collection insert", reinterpret_cast<std::uint64_t>(collection), card, 0, 0, 0, 0, 0, 0, 0, &inserted) ||
        inserted == 0) {
      CRPROBE_LOGE("cold-home card creation failed id=%d", entry.id);
      g_start_evidence.blocked = "card-decode-insert";
      return false;
    }
  }
  g_start_evidence.collection_built = true;
  CRPROBE_LOGI("cold-home collection cards=%d", home_field<int>(collection, 0x1c));

  // Seven absent restriction documents build the native neutral rule objects.
  void *stream = nullptr;
  if (!engine_alloc(0x80, &stream) ||
      !site("0x1211ef4 byte stream ctor", reinterpret_cast<std::uint64_t>(stream), 128, 0, 0, 0, 0, 0, 0, 0, nullptr)) {
    g_start_evidence.blocked = "restriction-stream";
    return false;
  }
  void *stream_vtable = home_field<void *>(stream, 0);
  std::uint64_t write_bool = 0;
  if (stream_vtable == nullptr || !read_u64(reinterpret_cast<std::uint64_t>(stream_vtable) + 0x40, &write_bool) ||
      !address_executable(write_bool)) {
    g_start_evidence.blocked = "restriction-stream-writer";
    return false;
  }
  for (int i = 0; i != 7; ++i) (void)crprobe_call5(write_bool, reinterpret_cast<std::uint64_t>(stream), 0, 0, 0, 0);
  std::uint64_t flip = 0;
  if (!offset_lookup("kByteStreamFlipReadOffset", &flip, &gap) || !address_executable(base + flip)) {
    g_start_evidence.blocked = "restriction-flip";
    return false;
  }
  (void)crprobe_call5(base + flip, reinterpret_cast<std::uint64_t>(stream), 0, 0, 0, 0);
  void *restrictions = home_field<void *>(home, 0x1f8);
  if (!site("0xec9520 restrictions decode", reinterpret_cast<std::uint64_t>(restrictions), reinterpret_cast<std::uint64_t>(stream), 0, 0, 0, 0, 0, 0, 0, nullptr)) {
    g_start_evidence.blocked = "restriction-decode-site";
    return false;
  }
  close_byte_stream(stream);
  g_start_evidence.restrictions_built = true;
  CRPROBE_LOGI("cold-home neutral rule objects=%d", home_field<int>(restrictions, 0x14));

  // Support towers (Android collection vtable slot 0x28 + 0xff10bc/0xff15e8/0xfcc79c).
  {
    std::size_t support_count = 0;
    const localstate::CardEntry *support_cards = localstate::support_catalog(&support_count);
    void *const table = home_field<void *>(collection, 0);
    if (table == nullptr || support_cards == nullptr) {
      g_start_evidence.blocked = "support-table";
      return false;
    }
    std::uint64_t support_get = 0;
    if (!read_u64(reinterpret_cast<std::uint64_t>(table) + 0x28, &support_get) || !address_executable(support_get)) {
      g_start_evidence.blocked = "support-getter";
      return false;
    }
    for (std::size_t index = 0; index < support_count; ++index) {
      const localstate::CardEntry &entry = support_cards[index];
      // cold_home_scene.inc:186: the collection's 0x28 getter receives the
      // resolved logic-data object (g_logic_data_by_global_id(context_a,id)),
      // never the raw id. Resolve through the same canonical entry the deck
      // fill uses (0x507bfc takes context, id and the fixed w2=1).
      std::uint64_t support_asset = 0;
      (void)site("0x507bfc logic data by id", reinterpret_cast<std::uint64_t>(context_a),
                 static_cast<std::uint64_t>(entry.id), 1, 0, 0, 0, 0, 0, 0, &support_asset);
      void *support = reinterpret_cast<void *>(
          crprobe_call5(support_get, reinterpret_cast<std::uint64_t>(collection), support_asset, 0, 0, 0));
      const bool existing = support != nullptr;
      if (!existing) {
        if (!engine_alloc(0x30, &support) ||
            !site("0xff10bc support ctor", reinterpret_cast<std::uint64_t>(support), reinterpret_cast<std::uint64_t>(context_a), 0, 0, 0, 0, 0, 0, 0, nullptr)) {
          g_start_evidence.blocked = "support-ctor-site";
          return false;
        }
      }
      char text[128] = {};
      std::snprintf(text, sizeof(text), "{\"d\":%d,\"l\":%d,\"t\":0,\"c\":0,\"newu\":false,\"newf\":false}", entry.id,
                    entry.level);
      void *json = parse_json(text);
      (void)site("0xff15e8 support deserialize", reinterpret_cast<std::uint64_t>(support), reinterpret_cast<std::uint64_t>(json), 0, 0, 0, 0, 0, 0, 0, nullptr);
      release_json(json);
      if (!existing)
        (void)site("0xfcc79c support insert", reinterpret_cast<std::uint64_t>(collection), reinterpret_cast<std::uint64_t>(support), 0, 0, 0, 0, 0, 0, 0, nullptr);
    }
    g_start_evidence.supports_built = true;
    CRPROBE_LOGI("cold-home support cards=%d", home_field<int>(collection, 0x2c));
  }

  // cold_home_scene.inc:200 `unlock_local_cosmetics(home,context_a)` is the
  // original call, BEFORE the deck-storage read/decode. It is void and owns
  // the engine catalog/owned-vector/banner body (CU-000265). The Home owner
  // g_local_cosmetic_home is published at the END of that body, exactly like
  // local_cosmetics.inc:139, so a document read during the unlock sees the
  // previous owner as in the original.
  unlock_local_cosmetics(home, context_a);
  void *deck_storage = home_field<void *>(home, 0x4c0);
  // cold_home_scene.inc:202-209: decode the saved envelope into the engine
  // deck storage (CU-000267 body); only a false return takes the
  // default-fill branch. The Android call has no null guard; the port keeps
  // one so an absent storage cannot fault where the original would crash.
  bool deck_restored = false;
  if (deck_storage != nullptr) deck_restored = load_local_decks(deck_storage);
  if (deck_storage != nullptr && !deck_restored) {
    fill_cold_home_deck(home_field<void *>(deck_storage, 0x20), collection, context_a);
    fill_cold_home_deck_proxy(home_field<void *>(deck_storage, 0xa0), 1, collection, context_a);
    void *four_decks = home_field<void *>(deck_storage, 0xa8);
    fill_cold_home_deck_proxy(home_field<void *>(four_decks, 0x18), 4, collection, context_a);
    fill_cold_saved_decks(deck_storage, context_a);
  }
  // E19: the document owner follows the engine storage unconditionally (the
  // original :208 assigns g_local_deck_storage after the branch). This also
  // seeds the probe text model; it no longer decides the restore branch.
  std::string deck_error;
  (void)localstate::bind_home_deck_storage(deck_storage, nullptr, &deck_error);
  g_local_deck_storage = deck_storage;
  g_local_home_initializing = true;
  g_start_evidence.decks_built = true;
  CRPROBE_LOGI("cold-home default and four-deck UI slots populated");

  // Home's Long ID is owned and deleted by its stock destructor.
  if (home_field<void *>(home, 0x20) == nullptr) {
    void *identity = nullptr;
    if (!engine_alloc(8, &identity)) {
      g_start_evidence.blocked = "long-id-allocation";
      return false;
    }
    const std::uint32_t words[2] = {0, 1};
    if (!home_write(identity, 0, words, sizeof(words)) ||
        !home_store(home, 0x20, reinterpret_cast<std::uint64_t>(identity))) {
      g_start_evidence.blocked = "long-id-attach";
      return false;
    }
    localstate::LongId long_id;
    std::string identity_error;
    (void)localstate::ensure_long_id(&long_id, &identity_error);
  }
  g_start_evidence.long_id_attached = home_field<void *>(home, 0x20) != nullptr;
  const std::uint64_t empty = 0;
  if (!home_store(source, 0xd8, empty)) {
    g_start_evidence.blocked = "detach-profile";
    return false;
  }
  (void)site("0x71107c manager destroy", reinterpret_cast<std::uint64_t>(source), 0, 0, 0, 0, 0, 0, 0, 0, nullptr);
  (void)site("0x1be824 manager base destroy", reinterpret_cast<std::uint64_t>(source), 0, 0, 0, 0, 0, 0, 0, 0, nullptr);
  g_engine.deallocate(source);
  // cold_home_scene.inc:222: the product stores the ONE offline-control
  // flag AFTER the source release and BEFORE writing scene kind 3/Setup/
  // set-scene/controller. A later failure therefore leaves the stock Home
  // frame's ack/save gates armed exactly as on the reference.
  set_offline_control_session_active(true);
  // Android writes scene kind 3 at singleton+8. The generated anchor row for
  // that field is kColdSceneKindFieldOffset (field_offset=8; iOS writer
  // 0x2C329C stores w8=3 at [singleton+8] after getter 0x4102D8). Production
  // must consume that exact row name: offset_lookup is an exact strcmp, so a
  // second spelling would block the start even when the anchor is present.
  std::uint64_t scene_kind = 0;
  if (!offset_lookup("kColdSceneKindFieldOffset", &scene_kind, &gap)) {
    g_start_evidence.blocked = "scene-kind-field-absent";
    CRPROBE_LOGE("cold-home: kColdSceneKindFieldOffset %s; setup/transition not called",
                 gap != nullptr && gap[0] != '\0' ? gap : "absent");
    return false;
  }
  const std::int32_t home_mode = 3;
  if (!home_store(singleton, scene_kind, home_mode)) {
    g_start_evidence.blocked = "scene-kind-write";
    return false;
  }
  g_start_evidence.scene_kind_written = true;
  std::uint64_t home_slot = reinterpret_cast<std::uint64_t>(home);
  std::uint64_t profile_slot = reinterpret_cast<std::uint64_t>(profile);
  if (!site("0xc8e054 home/profile setup", reinterpret_cast<std::uint64_t>(singleton), reinterpret_cast<std::uint64_t>(&home_slot), reinterpret_cast<std::uint64_t>(&profile_slot), 0, 1, 0, 0, 0, 0, nullptr)) {
    g_start_evidence.blocked = "setup-site";
    return false;
  }
  g_start_evidence.setup_called = true;
  if (!site("0xc8dfd0 set scene 3", reinterpret_cast<std::uint64_t>(singleton), 3, 0, 0, 0, 0, 0, 0, 0, nullptr)) {
    g_start_evidence.blocked = "set-scene-site";
    return false;
  }
  g_start_evidence.scene_set = true;
  CRPROBE_LOGI("cold-home starting stock mode=3");
  // cold_home_scene.inc:229: same synchronous stock transition as the battle
  // start, after pending kind 3 is written and before the singleton+0x20 read.
  // The bound B13/CU-000164 trampoline is used when installed; otherwise the
  // raw stock body is the original (this branch installs no hook at 0x411680).
  if (!cold_player::start_controller_transition(singleton)) {
    g_start_evidence.blocked = "controller-transition";
    CRPROBE_LOGE("cold-home: controller transition unavailable");
    return false;
  }
  g_start_evidence.controller_transitioned = true;
  // The transition replaced singleton+0x20 (old controller destroyed) with the
  // new Home controller; publish that same object, as the reference does.
  cold_player::publish_scene_controller(home_field<void *>(singleton, 0x20));
  CRPROBE_LOGI("cold-home controller created");
  // The :222 store above already armed the per-frame save gate; this tail
  // only completes kind/Setup/set-scene/controller.
  return true;
}

// ---- bindings / evidence -------------------------------------------------
bool bind_engine(const Engine &engine) {
  if (engine.allocate == nullptr || engine.deallocate == nullptr ||
      engine.parse_json == nullptr || engine.release_json == nullptr ||
      engine.call == nullptr)
    return false;
  g_engine = engine;
  return true;
}

bool engine_bound() { return g_engine.allocate != nullptr; }

bool bind_original_home_update(void (*original)(void *, float, float)) {
  if (original == nullptr) return false;
  if (g_original_cold_home_update != nullptr) return g_original_cold_home_update == original;
  g_original_cold_home_update = original;
  return true;
}

void set_cosmetic_home(void *home) { g_local_cosmetic_home = home; }
void clear_cold_home_bindings() {
  // local_app_scene.inc:159-160: both module-owned globals are dropped before
  // the boot fixture rebuilds Home; a failed rebuild therefore keeps them null.
  // The document source follows the same owner (E19): a later publish cannot
  // read a deck selected in the torn-down Home.
  g_local_deck_storage = nullptr;
  g_local_cosmetic_home = nullptr;
  localstate::clear_home_deck_storage();
}
void *home_deck_storage() { return g_local_deck_storage; }
// Android cold_player_scene.inc:119 stores the ONE module flag that
// cold_home_update:9/:32 consume; the port exposes the same write to the
// player start instead of keeping a second, unconsumed copy.
void set_offline_control_session_active(bool active) {
  g_offline_control_session_active.store(active, std::memory_order_release);
}
bool local_decks_restoring() { return g_local_decks_restoring; }
bool home_update_installed() {
  // A6: installed means the site carries the emitted branch word, the slot is
  // published, the stock trampoline is bound and the cave stamp verifies.
  EngineImage image = {};
  engine_image(&image);
  if (!image.located) return false;
  std::uint64_t site_offset = 0;
  const char *gap = "";
  if (!offset_lookup("kColdHomeUpdateHookOffset", &site_offset, &gap)) return false;
  if (site_offset != buildtime_patch::kColdHomeUpdateSiteOffset) return false;
  std::uint32_t word = 0;
  if (!read_u32(image.base + site_offset, &word) ||
      word != buildtime_patch::kColdHomeUpdateSiteWord)
    return false;
  const std::uint64_t slot = image.base + buildtime_patch::kColdHomeUpdateSlotOffset;
  bool mapped = false, writable = false;
  if (!address_region_facts(slot, &mapped, nullptr, &writable, nullptr) || !mapped || !writable)
    return false;
  if (__atomic_load_n(reinterpret_cast<const std::uint64_t *>(slot), __ATOMIC_ACQUIRE) ==
      reinterpret_cast<std::uint64_t>(&cold_home_update)) {
    return g_original_cold_home_update != nullptr && cold_home_cave_stamp_ok(image.base);
  }
  return false;
}

StartEvidence start_evidence() { return g_start_evidence; }

}  // namespace cold_home
