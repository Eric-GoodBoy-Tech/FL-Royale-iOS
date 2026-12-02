// Includes code adapted from FL Royale and FirstLight CR (Apache-2.0).
// Modified for the FL Royale iOS port.

// local_home_navigation.inc — hook-free iOS counterpart of the Android
// FL-Royale/baseline/native_runner/probe/local_home_navigation.inc (1-176).
//
// Included at the end of probe_local_state.cpp, already inside
// namespace crprobe::localstate (the file must not open the namespaces
// itself). Android installs 12 inline hooks into libg Home bodies at
// local_home_navigation.inc:156-175 (install function :152-176). Runtime
// __TEXT writes, mprotect, RWX, JIT and inline trampolines are forbidden on
// iOS, so patch_app_buildtime.py installs those entries at BUILD time instead:
// eight keep the S-D dispatcher shape, four (CU-000272/273/274/275) use the
// B11-C01 0x80 carrier shape with a stock trampoline. Each writes one 4-byte
// branch per located entry and reserves a writable slot; the bridge verifies
// the branch/continuation/cave stamp and publishes the adapter or dispatcher.
// CU-000252/253 use a separate clan carrier. This file owns the decision layer
// and the truthful install report; it never patches code.
//
// What is portable is the decision layer the hooks evaluate. These functions
// take only values the caller has already read from the engine object; they
// never dereference an address and never patch text. Each predicate documents
// the stock compare chain it was derived from, so a caller feeds the matching
// iOS reads.
//
// The file is included by probe_local_state.cpp only. The bridge reaches the
// predicates through probe_local_state.h and the shared chain constants it
// declares there.

#pragma once

#include <cstddef>
#include <cstdio>
#include <string>

// local_home_navigation.inc:73-89. Pages 1 and 2 are the complete offline
// surfaces. Any other index is clamped to page 2 only when a local deck
// storage exists and the controller scene still owns this pager; otherwise the
// requested index passes through (the stock handler decides). The Android gate
// is `!g_local_deck_storage || !g_cold_scene_controller` (:75) then
// `scene+0x310 == pager` (:77); there is no offline-session term here.
LocalHomePageDecision local_home_page(int requested, bool deck_storage_live,
                                      bool pager_owned_by_scene, long long now_ns) {
  LocalHomePageDecision decision;
  decision.index = requested;
  if (requested == 1 || requested == 2) return decision;
  if (!deck_storage_live) return decision;
  if (!pager_owned_by_scene) return decision;
  // :77-86: the offline notice is throttled to one per 1.5 s inside the body.
  static long long last_notice = 0;
  if (now_ns - last_notice > 1500000000LL) {
    last_notice = now_ns;
    decision.notice = true;
  }
  decision.index = 2;
  return decision;
}

namespace {

// Returns the block decision for `field` by looking it up in the stock compare
// chain. The mask is indexed by the SAME position as the chain, so the
// mapping is positional: Android and iOS dispatch the same handler at that
// position even when the view field number differs.
bool local_home_chain_blocked(int field, const std::size_t *chain,
                               const bool *blocked, std::size_t count) {
  if (field < 0) return false;
  for (std::size_t index = 0; index < count; ++index) {
    if (static_cast<std::size_t>(field) == chain[index]) return blocked[index];
  }
  return false;
}

}  // namespace

// local_home_navigation.inc:100-111. King Road/Claim, player profile, news and
// social; the menu and tabs keep their own handlers. The iOS chain in
// kLocalHomeHeaderChain (probe_local_state.h) is recorded position-for-position
// with the Android chain at libg+0xc0b180 (chain index, not branch delta); blocked positions are 0x260/0x228/0x210/
// 0x220/0x290 (Android 0x260/0x228/0x210/0x220/0x290).
bool local_home_header_click_blocked(int field) {
  return local_home_chain_blocked(
      field, kLocalHomeHeaderChain, kLocalHomeHeaderChainBlocked,
      sizeof(kLocalHomeHeaderChain) / sizeof(kLocalHomeHeaderChain[0]));
}

// local_home_navigation.inc:112-119. The arena artwork and the reward bubble
// dispatch the same view field.
bool local_home_arena_click_blocked(int field) { return field == 0x1e0; }

// local_home_navigation.inc:120-132. Account connection, TV Royale,
// leaderboards, tournaments, training and help.
//
// iOS dispatcher __TEXT 0xFB95C (tools/local-anchors-static.json:
// kLocalMenuClickOffset). Full stock compare chain, in order (b.eq/b.ne at
// 0xFB974..0xFB9F4):
//   0x1f0 0x1f8 0x200 0x208 0x230 0x218 0x228 0x210 0x220 0x240 0x238
// Android dispatcher libg+0x89112c, same order (0x891140..0x8911C4):
//   0x208 0x210 0x218 0x220 0x248 0x230 0x240 0x228 0x238 0x258 (0x250=none)
// The mapping is positional (chain index), not derived from branch displacement:
// equal b.eq deltas would not prove handler identity. The Android body
// (local_menu_click) blocks positions 2,3,4,7,8,9,10 -> iOS
// 0x1f8 0x200 0x208 0x228 0x210 0x220 0x240.
//
// A chain extraction that only follows `ldr x8,[x19,#imm]` misses the three
// fields the stock body loads into x0 (0x230, 0x228, 0x220), which is why the
// chain is recorded in full here instead of as a hand-picked subset.
bool local_home_menu_click_blocked(int field) {
  return local_home_chain_blocked(
      field, kLocalHomeMenuChain, kLocalHomeMenuChainBlocked,
      sizeof(kLocalHomeMenuChain) / sizeof(kLocalHomeMenuChain[0]));
}

// local_home_navigation.inc:133-151. 0x148 keeps the stock Settings handler,
// the rename button requests the local rename dialog, and every other Settings
// field is blocked while the offline session is active.
//
// The rename field is iOS view+0x260, not Android's 0x278: the iOS dispatcher
// at __TEXT 0x245450 compares 0x148 (0x245474) and then 0x260 (0x245480)
// against x20; Android libg+0xa3c6dc compares 0x148 (0xa3c700) and then 0x278
// (0xa3c70c). Position 2 is the rename handler on both. iOS also compares a
// different 0x278 later (0x2454F8, position 12), which is NOT the rename
// button; using it here would target the wrong control.
LocalHomeSettingsAction local_home_settings_action(int field, bool offline_session_active) {
  if (!offline_session_active || field == 0x148) return LocalHomeSettingsAction::forward;
  if (field == 0x260) return LocalHomeSettingsAction::show_rename;
  return LocalHomeSettingsAction::blocked;
}

// local_home_navigation.inc:22-32. The iOS view class shifts the Android
// upgrade/group triple by -0x18: upgrade view+0x250, group at view+0x280,
// members group+0x10/+0x20 = view+0x290/view+0x2a0 (home-entry-anchors.md §2).
bool local_home_support_click_blocked(int field, bool deck_storage_live, bool group_matches) {
  // :23-30: the only gate is `if(g_local_deck_storage)`; there is no
  // offline-session term in the Android body.
  if (!deck_storage_live) return false;
  if (field == 0x250) return true;
  return group_matches && (field == 0x290 || field == 0x2a0);
}

// local_home_navigation.inc:49-58. The four stock upgrade buttons are cleared
// on each offline card-info refresh; Select is retained by the caller.
//
// The Android body names view+0x280/+0x288/+0x290/+0x298 and retains +0x278.
// The iOS view class is 0x18 bytes smaller before this block: B11 proved a
// uniform -0x18 shift for 19/19 fields of the stock refresh body
// (0x208->0x1f0, 0x210->0x1f8, 0x218->0x200, 0x220->0x208, 0x224->0x20c,
// 0x25c->0x244, 0x25d->0x245, 0x268->0x250, 0x26c->0x254, 0x278->0x260,
// 0x280->0x268, 0x288->0x270, 0x290->0x278, 0x2b5->0x29d, 0x2b6->0x29e,
// 0x2b7->0x29f, 0x2c4->0x2ac, 0x2c8->0x2b0, 0x2d0->0x2b8; evidence
// build/oc/B11/re2/report.md). The port therefore clears the iOS button
// fields and retains the iOS Select field, never the Android numbers.
constexpr int kLocalCardInfoClearFields[] = {0x268, 0x270, 0x278, 0x280};
constexpr int kLocalCardInfoSelectField = 0x260;

bool local_home_card_info_blocked(int field) {
  // `field` is an iOS view field (the same convention as the header/menu
  // chains). 0x260 (Select) is retained, so it is never blocked.
  for (int clear : kLocalCardInfoClearFields) {
    if (field == clear) return true;
  }
  return false;
}

// local_home_navigation.inc:33-48. The equip action is the view+0x150 button.
bool local_home_emote_click_target(int field) { return field == 0x150; }

// local_home_navigation.inc:152-176. Android installs 12 inline hooks. iOS
// installs the same 12 entries with build-time carriers:
//   S-D cave (existing 8): CU-000276 card_max, CU-000277 billing,
//     CU-000279 select, CU-000280 position, CU-000282 header,
//     CU-000283 arena, CU-000284 menu, CU-000285 settings.
//   B11-C01 home carriers (4): CU-000272 support_defaults 0x696C14,
//     CU-000273 support_click 0x25AA20, CU-000274 emote_click 0x3A6390,
//     CU-000275 card_info_refresh 0x2523CC.
//   Helpers without a slot: CU-000278 local_home_page (called by select/
//     position) and CU-000281 local_clicked_field (chain helper).
// CU-000252/253 use a separate clan carrier (0xF5568) and are not one of the
// 12 Home hooks. install_local_engine_bindings() verifies every site, cave
// stamp and slot before publishing; this file only reports the count.
namespace {
unsigned g_local_home_installed_sites = 0;
unsigned g_local_home_expected_sites = 12;
char g_local_home_install_detail[512] =
    "build-time carrier not verified: 8 S-D Home sites + CU-000272/273/274/275 "
    "home carriers; install_local_engine_bindings() publishes the verified count";
}  // namespace

void note_local_home_navigation_install(unsigned installed, unsigned expected, const char *detail) {
  g_local_home_installed_sites = installed;
  g_local_home_expected_sites = expected;
  if (detail != nullptr) {
    std::snprintf(g_local_home_install_detail, sizeof(g_local_home_install_detail), "%s", detail);
  }
}

unsigned local_home_navigation_installed_sites() { return g_local_home_installed_sites; }
unsigned local_home_navigation_expected_sites() { return g_local_home_expected_sites; }
const char *local_home_navigation_install_detail() { return g_local_home_install_detail; }

bool install_local_home_navigation(std::string *error) {
  if (error != nullptr) *error = g_local_home_install_detail;
  // True only when every Android entry is physically installed (12/12).
  return g_local_home_expected_sites != 0 &&
         g_local_home_installed_sites == g_local_home_expected_sites;
}
