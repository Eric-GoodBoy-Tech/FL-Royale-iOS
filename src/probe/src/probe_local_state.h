#pragma once

// ============================================================================
// Probe-local offline state store.
//
// This is the iOS counterpart of the Android probe's local-state layer:
//   local_app_scene.inc    (identity, scene requests, deck export)
//   local_deck_storage.inc (deck persistence)
//   local_cosmetics.inc    (cosmetics persistence / unlock)
//   cold_home_scene.inc    (cold Home data paths)
//
// The Android files persist engine-owned binary streams through libg codecs
// (fb448c/fb46f0, fc34d4/fc37cc, ...). Those are engine functions and none of
// them has a located iOS anchor, so this store persists a probe-owned, fully
// specified text codec instead. What is preserved is the part that is portable:
//
//   * the JSON documents handed to the runtime keep the Android field names and
//     shapes (`cards/forms/active/names/choices/slot/tower/cosmetics`,
//     `{"em":..,"sk":..,"bn":{"bg":..,"fg":..}}`);
//   * the on-disk envelope keeps the Android semantics: 8-byte magic, 8-byte
//     payload size, 8-byte FNV-1a digest, size bounds, digest comparison, write
//     only on change, temp file + fsync + rename;
//   * the identity/clan/rename/LongID decisions and the deck/cosmetics
//     validation rules are the Android rules, not a new policy.
//
// No app/UI/UIKit/JVM dependency and no engine call happens here. Engine
// application is the bridge's job (it has the anchor table); this module only
// answers "what is the local data" and "where does it live".
//
// Cite map:
//   local_app_scene.inc:5-22    clan text override
//   local_app_scene.inc:100-152 current_local_deck_json
//   local_app_scene.inc:154-246 process_local_scene_requests
//   local_app_scene.inc:174-184 rename block
//   local_deck_storage.inc:1-58 deck file envelope
//   local_cosmetics.inc:1-141   cosmetics file envelope + unlock
//   cold_home_scene.inc:45-121  cold Home deck/proxy/saved data paths
//   cold_home_scene.inc:123-233 cold Home profile/collection/restrictions
//   cold_home_scene.inc:213-218 LongID allocation
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <string>
#include "probe_host_requests.h"

namespace crprobe {
namespace localstate {

struct LongId {
  std::uint32_t high = 0;
  std::uint32_t low = 0;
};

struct CardEntry {
  int id = 0;
  int level = 0;
  int forms = 0;
};

// The pinned competitive catalog (local_card_catalog.inc) and the support
// towers (local_cosmetics.inc:5). Read-only; no allocation.
const CardEntry *catalog(std::size_t *count);
const CardEntry *support_catalog(std::size_t *count);
const char *card_name(int id);

// ---- storage ---------------------------------------------------------------

// Creates/loads the probe-local state directory and the three state files.
// Idempotent. On failure, *error names the operation; the in-memory defaults
// stay usable so a verb can still answer with local (non-persisted) data.
bool initialize(std::string *error);
bool initialized();
const std::string &root_path();
const char *codec_name();
const char *decks_file_name();
const char *cosmetics_file_name();
const char *identity_file_name();


// These are the same 3-word envelope {magic, size, FNV-1a digest} and the same
// temp+fsync+rename commit the Android loaders/writers use; they are declared
// because the engine codec itself lives in the TU that owns the engine call
// gate. `local_state_path` is the port's app-private state directory (the
// Android role of /data/data/<pkg>/files).
std::string local_state_path(const char *file_name);

std::uint64_t local_deck_digest(const std::uint8_t *data, std::size_t size);
bool read_state_envelope(const char *file_name, std::uint64_t magic, std::uint64_t minimum,
                         std::uint64_t maximum, std::string *payload, std::uint64_t *digest,
                         std::string *error);
bool write_state_envelope(const char *file_name, std::uint64_t magic, const std::string &payload,
                          std::uint64_t *digest_io, bool *changed, std::string *error);

// ---- identity --------------------------------------------------------------

struct Identity {
  std::string clan_text = "Firstlight CR";
  std::string player_name;
  LongId long_id;
  bool long_id_present = false;
  bool name_chosen = false;
  int tutorial_matches = 0;
  int arena = 0;
  int trophies = 0;
  int level = 0;
  int scene_kind = 0;
  bool identity_source_bound = false;
};

Identity identity_snapshot();
bool set_clan_text(const std::string &value, std::string *error);
bool set_player_name(const std::string &value, std::string *error);
// Allocates {0,1} exactly once (cold_home_scene.inc:213-218) and persists it.
bool ensure_long_id(LongId *out, std::string *error);
bool set_long_id(const LongId &value, std::string *error);
bool set_profile(bool name_chosen, int tutorial_matches, int arena, int trophies, int level, std::string *error);
// cold_home_scene.inc:219-221: the source snapshot's profile slot is cleared
// after Home takes ownership. The local mirror drops the binding flag.
bool clear_identity_source(std::string *error);
bool set_scene_kind(int value, std::string *error);

// {"clanText":..,"playerName":..,"longId":{"high":..,"low":..},
//  "longIdAllocated":true,"sceneKind":..,"identitySourceBound":..}
std::string identity_json();
// cold_home_scene.inc:137-145 / :123-141 profile document.
std::string profile_json();

// ---- scene requests --------------------------------------------------------

struct SceneState {
  bool home_requested = false;
  bool running = false;
  std::string pending_name;
  std::string pending_fixture;
  std::string pending_ai_id;
  std::uint64_t expected_request = 0;
  std::uint64_t generation = 0;
  unsigned publish_frames = 0;
  bool ready_pending = false;
  std::uint64_t ready_request = 0;
  std::string ready_ai_id;
  std::string published_deck;
};

bool queue_host_request(LocalHostRequestKind kind, int arg, std::uint64_t *request_id,
                        std::string *error, std::uint64_t source_request = 0);
bool take_host_request(LocalHostRequest *request);
std::size_t host_request_pending();

SceneState scene_snapshot();
bool request_home(std::string *error);
// Returns true only for the first caller after request_home(); clears the flag
// (local_app_scene.inc:155 `exchange(false)`).
bool consume_home_request();
bool set_running(bool running, std::string *error);
bool submit_rename(const std::string &value, std::string *error);
// local_app_jni.inc:20-26 nativeRenamePlayer: a null/empty name or one longer
// than 128 bytes is silently ignored; a valid name becomes the pending rename.
void native_rename_player(const char *value);
std::string take_rename();
// local_app_scene.inc:185-202: a 30-frame publish boundary.
bool publish_boundary();
// Records the deck that would be handed to updatePlayerDeck. Returns true when
// the document differs from the last published one (Android only pushes then).
bool note_published_deck(const std::string &deck, std::string *error);
bool queue_ready(std::uint64_t request_id, const std::string &ai_id, std::string *error);
struct Ready {
  bool pending = false;
  std::uint64_t request_id = 0;
  std::string ai_id;
  std::string deck_json;
};
Ready take_ready();

struct FixtureCheck {
  bool ok = false;
  const char *error = "";
  int location = 0;
  bool battle_present = false;
  bool commands_empty = false;
  bool events_empty = false;
};
// local_app_scene.inc:219-224 / cr_replay_probe.cpp:1769-1783
// (validate_empty_match_streams + extract_location_id). The Android predicate
// is `battle != null && inspect_pointer_array(cmd).count == 0 &&
// inspect_pointer_array(evt).count == 0`; all three terms are required here.
FixtureCheck check_fixture(const std::string &fixture);
bool queue_fixture(const std::string &fixture, std::string *error);
std::string take_fixture();
void begin_generation();
std::string scene_json();

// ---- decks -----------------------------------------------------------------

struct Deck {
  int slot = 1;             // 1-based UI slot (Android publishes index+1)
  int selected_index = 0;   // index inside the mode's deck vector
  std::string mode_key;
  int tower = 159000000;
  int cards[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  int selected_form[8] = {0, 0, 0, 0, 0, 0, 0, 0};
};

std::size_t deck_count();
const Deck *selected_deck();
bool select_deck(int slot, std::string *error);
bool set_selected_deck(const Deck &deck, std::string *error);
// Validates and stores one deck. `cards` must be 8 distinct catalog cards and
// `tower` a support tower (local_app_scene.inc:117-149).
bool set_deck(int slot, const int *cards, std::size_t count, int tower, std::string *error);
bool set_deck_form(int card_index, int form, std::string *error);
// Exact Android shape, or an error when the deck cannot be serialised.
bool current_deck_json(std::string *json, std::string *error);
// local_app_scene.inc:100-152 signature: returns {} instead of an error when
// the selected deck cannot be serialised or when the Home owner's deck
// storage is not bound (Android returns {} when g_local_deck_storage is
// null; E19 forbids inventing a current selection from an old document).
std::string current_local_deck_json();
bool save_local_decks(std::string *error);
bool load_local_decks(std::string *error);

// load_local_decks(void* storage)` to its engine owner
// (cold_home::load_local_decks in probe_cold_home_scene.h), which decodes the

// original bool; the caller owns the default-fill branch.
std::string decks_status_json();
// cold_home_scene.inc:202-208 default path: default deck + one proxy + four
// saved modes.
bool seed_default_decks(std::string *error);


// owner's live deck storage. cold_home_scene.inc:202-209 loads the deck
// storage and falls back to the default fill when the restore fails; the
// local store is the iOS codec substitute, so it is initialized and seeded
// at that same point. `restored` reports the original load_local_decks()
// result so the caller takes the same default-fill branch.
bool bind_home_deck_storage(void *storage, bool *restored, std::string *error);
// local_app_scene.inc:159-160: Home teardown drops the owner before the
// reboot fixture rebuilds it; the saved document itself is retained.
void clear_home_deck_storage();
bool home_deck_storage_bound();

// ---- cosmetics -------------------------------------------------------------

struct Cosmetics {
  bool seeded = false;
  int emote_owned[16] = {0};
  int emote_owned_count = 0;
  int emote_equipped[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
  int skin_owned[16] = {0};
  int skin_owned_count = 0;
  int skin_selected = -1;
  int banner_background = 0;
  int banner_foreground = 0;
  int banner_owned[16] = {0};
  int banner_owned_count = 0;
  int unread_reward_badges = 0;
};

Cosmetics cosmetics_snapshot();
bool current_cosmetics_json(std::string *json);
// local_cosmetics.inc:9-19 portable half: the Android helper serialises one
// live Home cosmetics object through an engine JSON codec. On iOS the source is
// the probe Cosmetics snapshot; kind 0=emotes, 1=skins, 2=banners.
std::string local_cosmetic_object_json(const Cosmetics &cosmetics, int kind);
// local_cosmetics.inc:22-32 signature. Returns {} when cosmetics are not seeded.
std::string current_local_cosmetics_json();
bool load_local_cosmetics(std::string *error);
// local_home_navigation.inc:33-47: the equip button hands (source,target) to
// the engine and the local selection must survive the synchronous refresh.
// The local mirror of that selection is the equipped slot this mutates; a
// negative id clears the slot. The caller persists through save_local_cosmetics
// on the same 60-frame boundary the Android Home update uses.
bool equip_emote(int slot, int emote_id, std::string *error);
bool save_local_cosmetics(std::string *error);
// Local part of unlock_local_cosmetics (local_cosmetics.inc:85-141): applies
// the available/default/collectable/enabled rules to the local model. The
// engine catalog is not invented here; the bridge reports the missing anchors.
bool unlock_local_cosmetics(const int *available_emotes, std::size_t emote_count,
                            const int *default_emotes, std::size_t default_count,
                            const int *collectable_skins, std::size_t skin_count,
                            const int *enabled_banners, std::size_t banner_count, std::string *error);

// unlock_local_cosmetics(void* home, void* context)` to its engine owner
// (cold_home::unlock_local_cosmetics in probe_cold_home_scene.h): restore the

// Home +0x2f0/+0x2f8/+0x428. An empty result stays the original allowed
// state, never a fabricated owned set.
std::string cosmetics_status_json();

// ---- local Home navigation -------------------------------------------------
//
// local_home_navigation.inc:1-176. The Android file installs 12 inline hooks
// into the pinned libg Home bodies. iOS must not write __TEXT at runtime, so
// the S-D build-time carrier (patch_app_buildtime.py) writes one 4-byte branch
// per located entry into a __TEXT cave and reserves one writable __DATA slot;
// this module owns the decision bodies and the truthful install report.
enum class LocalHomeSettingsAction { forward, show_rename, blocked };

// The iOS Home dispatcher compare chains in STOCK ORDER. Each entry is the
// view field the stock body loads and compares against the clicked pointer.
// The Android chain is recorded position-for-position (chain index), not by
// matching branch deltas; the blocked positions are the ones
// local_home_navigation.inc:100-151 names on the Android chain. The full chains
// are recorded here because a partial extraction drops the fields loaded into
// x0 (menu 0x230/0x228/0x220 and header/settings load some fields into x0 too).
inline constexpr std::size_t kLocalHomeHeaderChain[] = {
    0x260, 0x248, 0x250, 0x1e0, 0x258, 0x228, 0x210,
    0x238, 0x240, 0x220, 0x290, 0x1f0, 0x208};
inline constexpr bool kLocalHomeHeaderChainBlocked[] = {
    true,  false, false, false, false, true,  true,
    false, false, true,  true,  false, false};
inline constexpr std::size_t kLocalHomeMenuChain[] = {
    0x1f0, 0x1f8, 0x200, 0x208, 0x230, 0x218, 0x228,
    0x210, 0x220, 0x240, 0x238};
inline constexpr bool kLocalHomeMenuChainBlocked[] = {
    false, true,  true,  true,  false, false, true,
    true,  true,  true,  false};

// local_home_navigation.inc:73-89. The real body owns the clamp decision and
// the 1.5 s notice throttle; `now_ns` is the CLOCK_MONOTONIC nanosecond input
// the Android body reads inside the same function. `notice` is the host call
// the caller delivers through queue_host_request().
struct LocalHomePageDecision {
  int index = 0;
  bool notice = false;
};
LocalHomePageDecision local_home_page(int requested, bool deck_storage_live,
                                      bool pager_owned_by_scene, long long now_ns);
bool local_home_header_click_blocked(int field);
bool local_home_menu_click_blocked(int field);
bool local_home_arena_click_blocked(int field);
LocalHomeSettingsAction local_home_settings_action(int field, bool offline_session_active);
bool local_home_support_click_blocked(int field, bool deck_storage_live, bool group_matches);

// (view+0x268/0x270/0x278/0x280); iOS Select (view+0x260) is retained.
bool local_home_card_info_blocked(int field);
bool local_home_emote_click_target(int field);
// Truthful BUILT-IN install report. Android install_local_home_navigation()
// installs 12 entries; the iOS build-time carrier installs only the entries
// with a located anchor. `installed`/`expected` are published by
// install_local_engine_bindings() after it verifies every branch and the cave
// stamp. Without that publication the report says so instead of claiming an
// install owner.
void note_local_home_navigation_install(unsigned installed, unsigned expected, const char *detail);
unsigned local_home_navigation_installed_sites();
unsigned local_home_navigation_expected_sites();
const char *local_home_navigation_install_detail();
bool install_local_home_navigation(std::string *error);

// ---- cold Home data paths --------------------------------------------------

// cold_home_scene.inc:45-62 / :64-74 / :76-121 / :137-145 / :154-169 /
// :170-183 / :184-199. Every document below is the exact payload the Android
// code would hand to the corresponding engine entry; the bridge decides whether
// that entry has an iOS anchor.
std::string cold_home_deck_doc(std::string *error);
std::string cold_home_proxy_doc(int count, std::string *error);
std::string cold_home_saved_decks_doc(std::string *error);
std::string cold_home_collection_doc(std::string *error);
std::string cold_home_restrictions_doc(std::string *error);
std::string cold_home_support_doc(std::string *error);

// cr_replay_probe.cpp:1769-1783 (validate_empty_match_streams) portable
// counterpart: parse the fixture once and apply the Android three-term
// predicate (battle present/non-null, cmd empty array, evt empty array).
bool validate_empty_match_streams(const std::string &json_text, FixtureCheck *result);

}  // namespace localstate
}  // namespace crprobe
