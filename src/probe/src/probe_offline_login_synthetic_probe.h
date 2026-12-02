#pragma once

// ============================================================================
// iOS counterpart of FL-Royale/baseline/native_runner/probe/
// offline_login_synthetic_probe.inc (CU-000306..312, Android lines 35-284).
//
// Android lifecycle: parser-only experiment. The file says so itself
// (:1-9): "This file is not included by the normal probe build. A deliberate
// _APP-only test build may include it immediately before
// game_app_pending_event_setter_hook() and call
// offline_login_synthetic_parse_once_on_error(event) from that hook." It builds
// the shortest 20963 body the parser accepts (two zero 8-byte identifiers,
// seven zero-length strings, eight zero VInts), decodes it, logs the result and
// NEVER dispatches. Success proves syntax only, not a usable Home or deck.
//
// iOS status (strict): none of the seven libg entry points the experiment needs
// is located -- kLoginMessageConstructor/Vtable/Decoder/DeletingDestructor/
// IdGetter, kByteStreamAssign, kArrayNew (Android RVAs 0x0102e8d0, 0x018a4c70,
// 0x0102ee18, 0x0102f9e8, 0x0102f994, 0x01213450, 0x017e4d60) have no
// probe_offsets_generated.h counterpart, and the allocator/object-free helpers
// (0x017e4b50, 0x0138a700) do not either. The port therefore takes every entry
// as an injected Anchors value and fails closed: while any anchor is absent the
// functions log the missing anchor and call nothing. No address is invented and
// no engine entry is called just because the code exists.
//
// The Android enable marker is an app-private path
// (/data/user/0/<pkg>/files/offline_login_parse_once.flag): iOS has no
// /data/user, so the equivalent explicit opt-in is an absolute path supplied by
// the integration (CRPROBE_OFFLINE_LOGIN_PARSE_ONCE_FLAG). No path = disabled.
// ============================================================================

#include <cstddef>
#include <cstdint>

namespace offline_login_synthetic_probe {

// Android :23.
inline constexpr std::size_t kSyntheticBodyBytes = 52;

// Android :15-24, resolved by the integration instead of composed from a base.
struct Anchors {
  std::uint64_t base = 0;                          // g_libg_base equivalent
  std::uintptr_t message_constructor = 0;           // 0x0102e8d0
  std::uintptr_t message_vtable = 0;                // 0x018a4c70
  std::uintptr_t message_decoder = 0;               // 0x0102ee18
  std::uintptr_t message_deleting_destructor = 0;   // 0x0102f9e8
  std::uintptr_t message_id_getter = 0;             // 0x0102f994
  std::uintptr_t byte_stream_assign = 0;            // 0x01213450
  std::uintptr_t array_new = 0;                     // 0x017e4d60
  std::uintptr_t free_object = 0;                   // 0x017e4b50
  std::uintptr_t destroy_string = 0;                // 0x0138a700
  std::size_t message_allocation_bytes = 0x1b0;     // Android :22
  void *(*allocate)(std::size_t) = nullptr;         // g_game_state_new equivalent
};

// Android :138-151 / :74-100: the normal-start login root chain. iOS has no
// located anchor for it, so the caller passes the storage address; 0 keeps every
// reading -1 and the preflight reports globalsAttested=0.
struct LoginRootSource {
  std::uint64_t root_storage_address = 0;
};

// Android :35-37. Zero-fills the shortest mandatory 20963 prefix.
void make_empty_20963_body(std::uint8_t (&body)[kSyntheticBodyBytes]);

// Android :43-72. Releases the parsed-but-unmoved prefix allocations the
// message's deleting destructor does not own. Returns the released count.
std::uint32_t release_unmoved_prefix_fields(void *message, const Anchors &anchors);

// Android :74-136.
void log_offline_home_gate_preflight(const LoginRootSource &root);

// Android :138-151.
std::int32_t read_app_login_state(const LoginRootSource &root);

// Android :153-224. Never dispatches.
void parse_once(const Anchors &anchors, const LoginRootSource &root);

// Android :228-245, from the GameApp pending-event setter hook (event 2||3).
void offline_login_synthetic_parse_once_on_error(std::int32_t event, const char *marker_path,
                                                 const Anchors &anchors,
                                                 const LoginRootSource &root);

// Android :250-284, render-thread fallback (bounded, never dispatches).
void offline_login_synthetic_parse_once_on_frame(const char *marker_path, const Anchors &anchors,
                                                 const LoginRootSource &root);

// Evidence helpers: which required entry is still missing (nullptr = complete).
const char *first_missing_anchor(const Anchors &anchors);

// The integration's opt-in marker path (CRPROBE_OFFLINE_LOGIN_PARSE_ONCE_FLAG).
const char *marker_path_from_environment();

}  // namespace offline_login_synthetic_probe
