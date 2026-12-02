#pragma once

// ============================================================================
// Local engine observers — the engine half of the Android local-app lane.
//
// Android installs five inline hooks (install_*) whose bodies mutate engine
// objects in place. iOS forbids runtime __TEXT writes (no mprotect / vm_protect
// / RWX / JIT), so the same bodies are installed by *binding* the located stock
// entries instead of patching their prologues:
//
//   Android inline hook                     iOS install site
//   --------------------------------------  -------------------------------
//   local_app_scene.inc:18-22  (0x88a1b8)   kLocalClanTextSetOffset      (0xF5568)
//   local_app_scene.inc:71-76  (0xd30a00)   kLocalCardExecuteOffset      (0x48ADE8)
//   local_app_scene.inc:71-76  (0xd32a08)   kLocalAbilityExecuteOffset   (0x48CBCC)
//   local_lifecycle.inc:14-17  (0x75a214)   kLocalClientReloadOffset     (0x17E14; carrier 0x101365F80 / slot 0x101512338)
//   local_runtime_bridge.inc:38-42 (0x887510) kLocalOfflineIndicatorOffset (absent)
//   local_ai_deck_button.inc:53-62          kLocalAiDeckButtonRefreshOffset (0x3FA0CC)
//                                           kLocalAiDeckButtonClickOffset   (0x3FAC0C)
//                                           kLocalAiDeckCaptionSetterOffset (0xE46B10)
//
// install_local_engine_hooks() takes the offsets the caller resolved from the
// generated anchor table, records which points are located, and is idempotent.
// It never writes code. A missing anchor is reported, never guessed, so the
// bridge can keep answering `blocked` for exactly the points it cannot bind.
//
// The bodies themselves are layout-parameterised: every field offset the
// Android code hard-codes as an Android object offset is either taken from the
// caller's pinned iOS layout or passed as a resolved pointer. Nothing here
// fabricates an engine call.
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <string>

namespace crprobe {

// Engine-side bounded-read predicate (implementation: probe_engine_bridge.cpp).
// Android `process_range_is_readable` guards every prediction-vector record
// before the settle body dereferences it; the reservation body below uses
// the same predicate so an unreadable record can never fault the live execute
// path that CU-000254 now installs.
bool probe_process_range_is_readable(const void *address, std::size_t size);

namespace localstate {

// ---- install contract -----------------------------------------------------

constexpr int kLocalHookPoints = 8;

enum class LocalHookPoint {
  clan_text_set = 0,        // local_app_scene.inc:5-22
  card_execute = 1,         // local_app_scene.inc:56-59
  ability_execute = 2,      // local_app_scene.inc:60-70
  client_reload = 3,        // local_lifecycle.inc:6-17
  offline_indicator = 4,    // local_runtime_bridge.inc:28-42
  ai_deck_refresh = 5,      // local_ai_deck_button.inc:6-30, 53-62
  ai_deck_click = 6,        // local_ai_deck_button.inc:32-51, 53-62
  ai_deck_caption = 7,      // local_ai_deck_button.inc:25 (caption text setter)
};

struct LocalHookBindings {
  std::uint64_t offset[kLocalHookPoints] = {};
};

struct LocalHookInstallState {
  bool installed = false;
  int located = 0;
  int missing = 0;
  std::uint64_t offset[kLocalHookPoints] = {};
  bool present[kLocalHookPoints] = {};
};

// One Android install_local_* unit projected onto the shared binding table.
// `installed` means every anchor that unit needs was located; it does not mean
// that any code was patched (iOS forbids runtime __TEXT writes).
struct LocalHookUnitState {
  const char *unit = "";
  bool installed = false;
  int located = 0;
  int missing = 0;
  std::uint64_t offset[kLocalHookPoints] = {};
  bool present[kLocalHookPoints] = {};
};

const char *local_hook_point_name(LocalHookPoint point);
// Validates and records the binding table. Returns true when every point is
// located; an incomplete table is still recorded (installed=false) so a caller
// can query exactly what is missing. Never patches code.
bool install_local_engine_hooks(const LocalHookBindings &bindings);
LocalHookInstallState local_hook_install_state();

// Android's five installer units. Each binds only the points it owns from the
// caller-supplied table and reports which of them are missing. They never
// write code and never invent an address; the canonical top-level entry stays
// install_local_engine_hooks().
LocalHookUnitState install_local_battle_identity(const LocalHookBindings &bindings);
// Set by the bridge after the build-time clan carrier (CU-000252/253) is
// verified and published; the record-only binding then reports installed.
void note_battle_identity_carrier(bool installed);
// Set by the bridge after the B28 resume/reload build-time carrier
// (CU-000287/288, site 0x17E14) is verified and published; the lifecycle
// unit then reports installed in addition to its table binding.
void note_local_lifecycle_carrier(bool installed);
bool local_lifecycle_carrier_installed();
LocalHookUnitState install_local_command_accounting(const LocalHookBindings &bindings);
LocalHookUnitState install_local_lifecycle(const LocalHookBindings &bindings);
LocalHookUnitState install_local_offline_ui(const LocalHookBindings &bindings);
LocalHookUnitState install_local_ai_deck_button(const LocalHookBindings &bindings);

// ---- S-D build-time local-engine carrier -------------------------------
//
// The Android local observer units are installed inline. iOS cannot write
// __TEXT at runtime, so `patch_app_buildtime.py` installs one 4-byte branch
// at each located entry into a __TEXT cave, and one writable __DATA slot
// publishes this dispatch entry point once at bootstrap. A zero slot executes
// the stock first word and continuation; a non-zero slot calls the probe
// dispatcher with the original arguments. The site ids must match
// buildtime_patch::kLocalSites order.
enum class LocalEngineSite : std::uint32_t {
  ai_deck_refresh = 0,
  ai_deck_click = 1,
  home_select = 2,
  home_position = 3,
  header_click = 4,
  arena_click = 5,
  settings_click = 6,
  menu_click = 7,
  card_max = 8,
  billing = 9,
};

// Stack context the cave stub allocates and passes in x4. Layout is part of
// the stub ABI (probe_local_engine_hooks.inc and patch_app_buildtime.py).
struct LocalEngineDispatchContext {
  std::uint64_t status;   // 0 = run the stock body, 1 = handled
  std::uint64_t arg0;     // original x0; may be overridden before stock
  std::uint64_t arg1;     // original x1; may be overridden before stock
  std::uint64_t result0;  // x0 on the handled path
  std::uint64_t result1;  // x1 on the handled path
};

using LocalEngineDispatch = void (*)(std::uint64_t site, std::uint64_t arg0,
                                     std::uint64_t arg1, std::uint64_t arg2,
                                     LocalEngineDispatchContext *context);


// ---- local_app_scene.inc:5-17 (clan text) --------------------------------

// The Android body substitutes the label only at the opponent-header call site
// and only while a local battle runs. The Android predicate is
//
//   __builtin_return_address(0) == g_libg_base + 0x8c8288
//
// i.e. it compares the RETURN ADDRESS of `0x8C8284 bl 0x88A1B8`. On iOS the
// twin call site is `0x100126FA0 bl 0x1000F5568`, so the value x30 holds when
// the cave stub runs is the return address `0x100126FA4`. The call-site anchor
// and the return-address computation stay separate: the anchor locates the BL
// instruction (0x126FA0), while the predicate compares the return address
// (0x126FA4). Comparing the call-site offset is always false.
constexpr std::uint64_t kLocalClanTextCallSiteOffset = 0x126FA0;
constexpr std::uint64_t kLocalClanTextCallerReturnOffset = 0x126FA4;

// The adapter's predicate, shared with the caller-identity regression so the
// test exercises the same computation the live adapter uses, not a copy.
inline bool local_clan_text_caller_matches(std::uint64_t base, bool located,
                                           std::uint64_t caller_lr) {
  return located && caller_lr == base + kLocalClanTextCallerReturnOffset;
}

struct LocalClanTextResult {
  bool substitute = false;
  const char *text = "";
};

// local_app_scene.inc:5-17. `ai_header_call_site` is the adapter's resolved
// caller match; `running` is session_running(). Inline so the probe and the
// regression harness run the same body (like the adjacent AI-deck body).
inline LocalClanTextResult local_clan_text(bool ai_header_call_site, bool running) {
  LocalClanTextResult result;
  result.substitute = ai_header_call_site && running;
  result.text = result.substitute ? "Firstlight CR" : "";
  return result;
}

// ---- local_app_scene.inc:24-52 (command reservation) ---------------------

// Android walks two pointer vectors on the player prediction object (+0x10 and
// +0x20), each with count at +0xc, and retires the matching command's cost.
struct LocalReservationVector {
  void *const *records = nullptr;
  int count = 0;
};

struct LocalReservationInput {
  bool running = false;            // g_local_running
  bool manager_matches = false;    // manager == g_local_native_manager
  int command_id = 0;
  int command_account_high = 0;
  int command_account_low = 0;
  int player_account_high = 0;
  int player_account_low = 0;
  LocalReservationVector active;   // Android prediction+0x10 vector
  LocalReservationVector staged;   // Android prediction+0x20 vector
  // Cost word offset inside one record (Android 0x10) and the record id offset
  // (Android 0). The caller supplies the pinned iOS pair.
  std::size_t record_id_offset = 0;
  std::size_t record_cost_offset = 0x10;
};

struct LocalReservationSettlement {
  bool applied = false;       // the account-id ownership check passed
  int retired = 0;            // records whose cost this command retired
  int retired_active = 0;
  int retired_staged = 0;
  int total_cost = 0;
};

LocalReservationSettlement local_settle_command_reservation(const LocalReservationInput &input);

// ---- local_app_scene.inc:56-70 (execute wrappers) ------------------------

using LocalCommandExecute = int (*)(void *command, void *manager, int phase, int feedback);
using LocalReservationSettle = void (*)(void *context, void *command, int id);

// local_app_scene.inc:56-59: phase&2 settles before the authoritative execute.
int local_card_execute(LocalCommandExecute original, void *command, void *manager, int phase, int feedback,
                       int command_card_id, LocalReservationSettle settle, void *settle_context);

struct LocalAbilityExecution {
  int result = 0;
  bool recorded = false;
  int id = 0;
  int tick = -1;
  int due = -1;
  int phase = 0;
};

// local_app_scene.inc:60-70: id/tick/due are read before the settle that
// clears the reservation, and the execute result is recorded with them.
LocalAbilityExecution local_ability_execute(LocalCommandExecute original, void *command, void *manager, int phase,
                                            int feedback, int command_ability_id, int command_due_tick, int tick,
                                            bool running, bool manager_matches,
                                            LocalReservationSettle settle, void *settle_context);

// ---- C02-B: proven stock execute-entry binding (record-only) -------------
//
// Android installs the two wrappers above as inline hooks at
// local_app_scene.inc:71-76 (card libg+0xd30a00, ability libg+0xd32a08). iOS
// forbids runtime __TEXT writes, so the proven stock entries are only
// *recorded* here, together with the proven reservation field. The wrappers
// keep their existing signature: once a legal call site exists they are
// called with the stock entry as `original`. Nothing in this unit calls,
// patches, or owns engine state.
struct LocalCommandExecuteBinding {
  std::uint64_t card_rva = 0;          // kLocalCardExecuteOffset (slide-free __TEXT)
  std::uint64_t ability_rva = 0;       // kLocalAbilityExecuteOffset
  std::uint64_t card_entry = 0;        // image_base + card_rva; 0 until the main image is located
  std::uint64_t ability_entry = 0;     // image_base + ability_rva; 0 until then
  std::uint64_t prediction_field = 0;  // player-relative kPlayerPredictionVectorOffset
  bool card_located = false;
  bool ability_located = false;
  bool prediction_located = false;
};

// Records the resolved anchors (image_base may be 0 when the main image is not
// located yet). A zero/MISSING value means "not located" and is never
// defaulted to an address; no code is written and no entry is called.
LocalCommandExecuteBinding bind_local_command_execute(std::uint64_t image_base, std::uint64_t card_rva,
                                                      std::uint64_t ability_rva,
                                                      std::uint64_t prediction_field);
LocalCommandExecuteBinding local_command_execute_binding();
// True only when both stock execute entries and the reservation field are located
// in the generated table (independent of whether the main image is attached).
bool local_command_execute_ready();
// True only when both callable stock entries are resolved against the main image.
bool local_command_execute_callable();

// ---- local_app_scene.inc:78-98 (touch command normalisation) -------------

struct LocalTouchCommand {
  bool released = false;
  int kind = 0;
  int id = 0;
  int tick = 0;
  int due_tick = 0;
  const char *detail = "";
};

// The stock submit hook checks queue membership before reading the command.
bool local_touch_command_is_queued(void *command, void *const *queued_items, int queued_count);

// The hook has already resolved the kind and accepted card (86) or ability (2).
LocalTouchCommand normalize_local_touch_command(int kind, int due_tick, int tick, int command_id);

// ---- local_lifecycle.inc:6-13 (resume reload guard) ----------------------

// Returns true when the local scene must be retained; the caller passes the
// GameApp reload byte so this body can clear it exactly like `app[0x243]=0`;
// the pinned iOS App layout is shifted by -0x10, so the located byte is
// app+0x233 (the byte the 0x17948 module-update tick tests before calling
// the 0x17E14 reload entry).
inline constexpr std::uint64_t kLocalClientReloadAppByteOffset = 0x233;
bool local_client_reload_guard(bool boot_ready, bool controller_present, std::uint8_t *app_reload_byte);

// ---- local_runtime_bridge.inc:28-37 (offline indicator) -----------------

// Android body at libg+0x887510: keep the stock clip hidden (byte at clip+8)
// and the notice duration at 1.0s. Layout is passed as resolved pointers.
bool local_bad_connection_show(bool boot_ready, std::uint8_t *clip_hidden_byte, float *duration_seconds);

// B21-C01 exact show-site carrier (CU-000289/290). Entered through the cave
// stub with the stock show leaf's ABI void(*)(void* root). boot_ready => return
// without writing; otherwise the byte-verified stock show leaf runs.
void local_bad_connection_show_entry(void *root);
// Publishes the entry into the build-time slot. Verifies the BL site word and
// target, the cave stamp/CRC and slot writability, and requires the same
// show/hide/root byte evidence as bind_local_offline_indicator before arming.
bool install_local_offline_show_entry(std::uintptr_t base);
bool local_offline_show_entry_installed();
struct LocalOfflineShowEntryState {
  bool installed = false;
  std::uint64_t calls = 0;         // boot_ready false: forwarded to the stock leaf
  std::uint64_t suppressions = 0;  // boot_ready true: synchronous returns
};
LocalOfflineShowEntryState local_offline_show_entry_state();

// Statically located iOS counterparts of the Android entry libg+0x887510.
// Evidence (binary, no launch/attach): the pinned NR.app main executable
// "Nulls Royale" (LC_UUID 106634AA-A96E-4E05-946A-F30A92B1EF84, __TEXT
// vmaddr 0x100000000 / fileoff 0; see C18/verification.log):
//   show  VA 0x1000F38A8  RVA/fileoff 0x0F38A8  28-byte body
//   hide  VA 0x1000F3894  RVA/fileoff 0x0F3894  20-byte body
// Both leaves take x0=root and touch only root+0x188 -> clip+8 and
// root+0x190 (float 1.0 / 0.0), exactly the Android body. The stock client
// reaches them by direct BL (show 0x100017E0C; hide 0x100017A94 and
// 0x100019B40). B21-C01 adds a build-time carrier for the show edge: the one
// BL stays a BL and is redirected to a cave whose writable slot is armed at
// bootstrap. A zero slot branches to the stock leaf; an armed slot tail-calls
// local_bad_connection_show_entry, which reproduces the Android body.
// B21-C02 removes the former frame-edge hide fallback: an unarmed slot (old
// product, install failure, rejected bytes) leaves the stock show observable
// exactly as Android's uninstalled hook did, with no asynchronous hide and no
// second suppression path.
//
// The hide leaf and the 32-byte getter entry at RVA 0x0F1878 remain bind-time
// identity evidence only (R01-D9: 0x0F1878 is a shared thunk; the field
// offsets are static disassembly evidence). Neither is called at runtime.
// The runtime never writes __TEXT and never fabricates a show. Android
// local_runtime_bridge.inc:29 returns early when boot-ready; with the exact
// site armed the same suppression is synchronous at the stock show call
// (0 frames), and boot_ready false runs the stock leaf unchanged.
constexpr std::uint64_t kLocalOfflineIndicatorShowRva = 0x0F38A8ull;
constexpr std::uint64_t kLocalOfflineIndicatorHideRva = 0x0F3894ull;
// Getter-entry witness. C18/DECISIONS D1.4 already records this address as the
// stock call sites' ABI witness (0x100017A90/0x100017A88/0x100017E08). It is
// not a new generated anchor and is never called from the driver.
constexpr std::uint64_t kLocalOfflineRootWitnessRva = 0x0F1878ull;

struct LocalOfflineIndicatorDriver {
  bool ready = false;            // show/hide/root witness byte-verified (install gate)
  bool show_verified = false;
  bool hide_verified = false;
  bool root_witness_verified = false;  // stock getter entry bytes verified
  std::uint64_t show_rva = kLocalOfflineIndicatorShowRva;
  std::uint64_t hide_rva = kLocalOfflineIndicatorHideRva;
  std::uint64_t root_witness_rva = kLocalOfflineRootWitnessRva;
  std::uint64_t show_entry = 0;  // image_base + show_rva when verified
  std::uint64_t image_base = 0;
  // Install-time identity check only: no frame edge runs this driver.
  const char *carrier = "none";
  const char *detail = "not-bound";
};

// Verifies the two stock leaves and the stock getter by exact bytes as the
// install-time identity gate. It never writes code and never calls the stock
// leaves; a mismatched image fails closed (all flags false).
LocalOfflineIndicatorDriver bind_local_offline_indicator(std::uint64_t image_base);
LocalOfflineIndicatorDriver local_offline_indicator_driver();

// ---- local_ai_deck_button.inc:6-51 --------------------------------------

// The two GameButton flag bytes are Android 8 / 0x48. The iOS GameButton is a
// different class instance, so the bridge pins the pair; the defaults are the
// Android pair and are only used when the caller does not override them.
struct LocalAiDeckLayout {
  std::size_t enabled_byte = 8;   // local_ai_deck_button.inc:9
  std::size_t visible_byte = 0x48;  // local_ai_deck_button.inc:10
};

using LocalTextFieldPredicate = bool (*)(void *child);
using LocalTextSetter = void (*)(void *child, const char *text);

struct LocalAiDeckRefresh {
  bool enabled = false;     // the two flag bytes were reachable
  bool bounds_ok = false;   // child count within the Android 64 cap
  unsigned captions = 0;    // TextField children that received the caption
};

LocalAiDeckRefresh local_ai_deck_button_refresh(std::uint8_t *button, void *const *children, unsigned child_count,
                                                LocalTextFieldPredicate is_text_field, LocalTextSetter set_text,
                                                const LocalAiDeckLayout &layout = LocalAiDeckLayout{});

struct LocalAiDeckClick {
  bool handled = false;   // the click was the AI button, not the stock editor
  bool publish = true;    // local_ai_deck_button.inc:35 calls the host on every handled click
  std::string deck;
};

// local_ai_deck_button.inc:32-51. The original calls
// useCurrentDeckForAllAi(deck) even when the captured document is empty; the
// receiver must see the empty string so it can clear the previous deck. The
// observable call therefore happens on every handled click, not only on a
// non-empty document.
inline LocalAiDeckClick local_ai_deck_button_click(bool storage_present, void *clicked, void *button,
                                                   const std::string &deck_json) {
  LocalAiDeckClick result;
  if (clicked == nullptr || !storage_present || button == nullptr || clicked != button) return result;
  result.handled = true;
  result.deck = deck_json;
  result.publish = true;
  return result;
}

}  // namespace localstate
}  // namespace crprobe
