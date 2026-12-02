#pragma once

// ============================================================================
// Cold Home scene units -- public contract.
//
// Android source of truth:
//   FL-Royale/baseline/native_runner/probe/cold_home_scene.inc:1-233
//     cold_home_update          :8-35
//     install_cold_home_update  :36-44
//     fill_cold_home_deck       :45-62
//     fill_cold_home_deck_proxy :64-74
//     fill_cold_saved_decks     :76-121
//     start_cold_home_scene     :123-233
//
// Bodies live in probe_cold_home_scene.inc, included INSIDE `namespace crprobe`
// in probe_engine_bridge.cpp. See the .inc header for the required context and
// for the exact Android-site -> iOS-anchor mapping used by the Engine gate.
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <string>

namespace crprobe {
namespace cold_home {


inline constexpr std::size_t kHomeTermsAckField = 0x48a;

// One gate for every stock entry the Android block calls directly. `site` is

// integration binds it to the located iOS entry. Returning false means the
// iOS anchor is absent, so the caller fails closed instead of guessing.
struct Engine {
  void *(*allocate)(std::size_t) = nullptr;
  void (*deallocate)(void *) = nullptr;
  void *(*parse_json)(const char *) = nullptr;
  void (*release_json)(void *) = nullptr;
  bool (*call)(const char *site, std::uint64_t a0, std::uint64_t a1, std::uint64_t a2, std::uint64_t a3,
               std::uint64_t a4, std::uint64_t a5, std::uint64_t a6, std::uint64_t a7, std::uint64_t a8,
               std::uint64_t *result) = nullptr;
};

bool bind_engine(const Engine &engine);
bool engine_bound();

// Android cold_home_scene.inc:8-35.
void cold_home_update(void *scene, float first, float second);

// Android cold_home_scene.inc:36-44. Android returns void; the port returns the
// verification outcome (failure still only logs).
bool install_cold_home_update(std::uintptr_t base);

// Android cold_home_scene.inc:45-62 / :64-74 / :76-121.
void fill_cold_home_deck(void *deck, void *collection, void *context);
void fill_cold_home_deck_proxy(void *proxy, int count, void *collection, void *context);
void fill_cold_saved_decks(void *storage, void *context);

// local_app_scene.inc:100-152 current_local_deck_json body. D18/E19: the
// document is generated from the live engine deck storage/rule/deck objects
// (the Home owner bound by start_cold_home_scene), never from the local
// codec. Returns false on any unreadable field / unmapped stock entry, which
// is the original's empty-document branch.
bool engine_deck_document(std::string *out);

// Android cold_home_scene.inc:123-233.
bool start_cold_home_scene(void *parsed, void *context_a, void *context_b);

// Bound original Home update (the Android inline-hook trampoline target).
bool bind_original_home_update(void (*original)(void *, float, float));

// Module-owned Android globals (no iOS counterparts exist):
//   g_local_cosmetic_home / g_local_deck_storage / g_local_home_initializing /
//   g_local_decks_restoring / g_offline_control_session_active.
void set_cosmetic_home(void *home);
// Android cr_replay_probe.cpp:290 owns one module-wide `std::atomic<bool>`:
// 6965/6985 (native-render/configure), 9416 (JNI_OnLoad under LOCAL_APP),
// cold_home_scene.inc:222 and cold_player_scene.inc:119 store true; 2343/
// 7076/8086 and cold_home_scene.inc:9/:32 load it. The port keeps that one
// atomic owner here and exposes the same acquire/release accessors.
void set_offline_control_session_active(bool active);
// cr_replay_probe.cpp:9413-9417 (JNI_OnLoad, FIRSTLIGHT_LOCAL_APP): process
// start arms the session. probe_bootstrap.cpp calls this before initialization.
void initialize_offline_control_session();
// local_app_scene.inc:159-160: Home teardown unbinds both module-owned globals
// before the boot fixture rebuilds them (`g_local_deck_storage=nullptr;
// g_local_cosmetic_home=nullptr;`).
void clear_cold_home_bindings();
void *home_deck_storage();
bool local_decks_restoring();
bool home_update_installed();

// local_app_scene.inc:172-184: apply the pending player name to the live
// client profile (client getter -> profile getter -> the name field setter).
// The Android body swaps the name out of g_local_pending_name first; the
// caller keeps that order. False means the field target is absent (the
// original logs the same "target unavailable" outcome and changes nothing).
bool apply_player_name(const std::string &name);


//
// Original signatures and ownership. The bodies live in
// probe_cold_home_scene.inc, the TU that owns the Home/deck-storage objects and
// the engine call gate:
//   local_deck_storage.inc:12-34   bool load_local_decks(void* storage)
//   local_deck_storage.inc:36-58   void save_local_decks()
//   local_cosmetics.inc:36-58      bool load_local_cosmetics(void* home)
//   local_cosmetics.inc:60-83      void save_local_cosmetics()
//   local_cosmetics.inc:85-141     void unlock_local_cosmetics(void* home, void* context)
//
// Save writes only when the FNV-1a digest of the encoded engine stream changed;
// the commit is temp + fsync + rename, so a failure keeps the previous file.
bool load_local_decks(void *storage);
void save_local_decks();
bool load_local_cosmetics(void *home);
void save_local_cosmetics();
void unlock_local_cosmetics(void *home, void *context);

// Port-only evidence surface for the original void writers (their contract
// stays void). `detail` is a static literal and names the last outcome.
struct LocalPersistStatus {
  bool ok = false;
  bool wrote = false;
  int bytes = 0;
  std::uint64_t digest = 0;
  const char *detail = "none";
};
LocalPersistStatus local_deck_persist_status();
LocalPersistStatus local_cosmetic_persist_status();

// The real session gate (Android g_offline_control_session_active), read by
// the Home dispatch bodies. The probe deck model is never this gate.
bool offline_session_active();

struct StartEvidence {
  bool identity_synced = false;
  bool source_constructed = false;
  bool profile_updated = false;
  bool home_constructed = false;
  bool collection_built = false;
  bool restrictions_built = false;
  bool supports_built = false;
  bool decks_built = false;
  bool long_id_attached = false;
  bool scene_kind_written = false;
  bool setup_called = false;
  bool scene_set = false;
  bool controller_transitioned = false;
  const char *blocked = "";
};
StartEvidence start_evidence();

}  // namespace cold_home
}  // namespace crprobe
