#pragma once

// ============================================================================
// iOS counterpart of FL-Royale/baseline/native_runner/probe/

//
// Android lifecycle: exact-build, behaviour-preserving inline hook on the

// cr_replay_probe.cpp:9260-9265). A click whose object is the BattlePage
// wrapper button starts the local battle picker from the game thread and is NOT
// forwarded; every other click is logged (first 16) and forwarded to the
// original exactly once.
//
// iOS status:

//     probe_offsets_generated.h:510, kind "static-local") and the three field
//     offsets below are the ones the iOS bridge already uses for the same

//     probe_engine_bridge.cpp:11152-11153 declares kLocalBattleWrapperField=0x130
//     and kLocalBattleButtonField=0x28; :12501 and :12505 read them; :12507
//     turns the field/value into spec.clicked; :12546 forwards through
//     kMainBattlePageClickOffset.  `attested` is therefore true and the body
//     reads the iOS object layout, not the Android one;
//   * H-B installs the legal build-time carrier on that entry: a 4-byte `b`


//     disk by src/probe/tools/patch_app_buildtime.py; no runtime __TEXT
//     write, mprotect, RWX or JIT is used.  The cave saves the live
//     arguments, calls hook_forwarded(), and tests the adapter's w0
//     IMMEDIATELY after `blr` (w0 != 0 -> restore x30/sp, ret; w0 == 0 ->
//     restore x0/x1/x30, replay the displaced instruction, continue at
//     entry+8).  x0/x1 are never restored before that test, so a non-null
//     page pointer can no longer masquerade as a handled click (H-B B2);
//   * configure() is called by probe_bootstrap.cpp at process start with the
//     stock entry sentinel, RequestBattlePickerFromGameThread and the local
//     session gate.  publish_buildtime_carrier() verifies the site word and
//     the cave-51 stamp read at the EXPLICIT kBattleCaveStampOffset (0x70,
//     never derived from the cave code size -- H-B B1) before writing the
//     slot; an unpatched copy leaves the slot zero and the cave forwards
//     the stock body (fail closed);
//   * the picker request is the Android JNI host callback
//     RequestBattlePickerFromGameThread; iOS has no JNI host.  The bridge verb
//     reports hostCallbacksAvailable from BattlePickerHostInstalled()
//     (probe_engine_bridge.cpp:12540); that value is true because the product
//     dylib links the built-in host, not because a real Battle click reached
//     it.  The request is an injected callback owned by probe_local_state.
//
// H-B evidence boundary: the site/cave/slot and the adapter wiring are
// statically verified, but no simulator/device BattlePage click was driven
// in this batch.  The ledger rows therefore stay `partial`; a probe verb or
// harness is not a live client click.
// ============================================================================

#include <cstddef>
#include <cstdint>

namespace probe_main_battle_button_observer {

struct Layout {
  // iOS values, already used by the bridge for this exact button.
  bool attested = true;
  std::size_t page_span = 0x138;
  std::size_t wrapper_field = 0x130;
  std::size_t wrapper_span = 0x30;
  std::size_t button_field = 0x28;
};

using MainBattlePageClick = void (*)(void *page, void *clicked);
// Android: firstlight::RequestBattlePickerFromGameThread().
using PickerRequest = void (*)();
// Android gate: g_local_boot_ready && g_local_deck_storage.
using LocalSessionReady = bool (*)();

// Android :11-42. Forwards to the original exactly once unless the click is the
// matched BattlePage button, in which case it requests the picker and returns.
void hook(void *page, void *clicked);

// Publishes the original entry, the picker request and the local-session gate.
// Returns false (hook inert) when the original is null.
bool configure(MainBattlePageClick original, PickerRequest picker_request,
               LocalSessionReady local_session_ready, const char **reason);

// Current binding (null until configure() succeeded).
MainBattlePageClick bound_original();
// H-B: this is the stock entry sentinel bound for the liveness guard.  It
// must not be called from outside the entry+4 cave: entry+0 has already run
// there and the cave owns the entry+8 continuation.

// Cave-only forwarding variant of hook().  It applies the same Android
// policy, but reports which side owns the click:
//   1 -> the observer handled it (matched BattlePage button -> picker
//        requested; the original must NOT run).  The entry+4 cave returns.
//   0 -> not our click.  The cave replays the displaced instruction at
//        entry+4 and continues at entry+8, i.e. the original runs exactly
//        once.  The adapter does not call bound_original() itself.
// `original` is the stock entry and is only the liveness binding that must
// exist before the picker branch can be armed.
int hook_forwarded(void *page, void *clicked);



// (slot stays zero, cave forwards the stock body) when the app copy was not
// patched with the H-B site.  Never writes __TEXT.
bool publish_buildtime_carrier(const char **reason);

}  // namespace probe_main_battle_button_observer
