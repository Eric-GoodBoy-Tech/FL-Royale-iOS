#pragma once

// ============================================================================
// iOS counterpart of FL-Royale/baseline/native_runner/probe/
// offline_login_metadata_observer.inc (CU-000299..302, Android lines 14-137).
//
// Android lifecycle: the observer is DEFERRED. It installs no hook of its own;
// it is included next to normal_start_inbound_dispatch_hook() and called from it
// only after that hook has read the vtable+0x28 ID getter and decided the
// message is 20963, and BEFORE original dispatch (cr_replay_probe.cpp:8204-8207).
// Nothing is read after dispatch. Only lengths and presence are logged; no
// string bytes, pointers or account values.
//
// iOS status of that lifecycle point (strict):
//   * there is no inbound-dispatch hook in src/probe/src, so this body has no
//     installed call site today (integration dependency, see the report);
//   * the 20963 message vtable that gates the Android body is
//     base+0x018a4c70 (Android offline_login_metadata_observer.inc:51-52). No
//     iOS evidence pins that class, so MessageLayout::attested defaults to
//     false and observe() refuses to interpret an unattested object layout
//     (it logs the refusal and returns, it never reads unattested offsets);
//   * the normal-start login-state root (Android base+0x018e5800) is likewise
//     unlocated on iOS. LoginStateSource carries the address explicitly and
//     every reading is -1 while it is 0 -- no fabricated anchor;
//   * the GameApp pending-event field IS attested on iOS
//     (kGameAppGetterOffset base+0x14004, event +0x1ac, arg +0x1b0, flags +0x1a8;
//     probe_engine_bridge.cpp:7409-7411,7438-7440), so the login event-8
//     (LOGIN_FAILED; the setter leaves it intact, :7418,7499) lifecycle can be
//     observed at this pre-dispatch boundary.
// ============================================================================

#include <cstddef>
#include <cstdint>

namespace offline_login_metadata_observer {

// Android 20963 object layout, verbatim from
// offline_login_metadata_observer.inc:57-82. Every offset below is the Android
// fact; `attested` must only be set by an integration that has the matching iOS
// evidence, because the iOS message class has no pinned layout yet.
struct MessageLayout {
  bool attested = false;
  // Android offline_login_metadata_observer.inc:51-52 gates on
  // message[0] == base+0x018a4c70. The iOS class is not pinned yet; when an
  // integration pins it, set this to the class pointer and the same equality
  // gate is enforced. 0 means "no class evidence": attested alone is not enough
  // to prove the object is a 20963 message.
  std::uint64_t expected_vtable = 0;
  std::size_t message_span = 0x1b0;
  std::size_t vtable_field = 0x00;
  std::size_t version_field = 0x88;
  std::size_t consumed_field = 0x1c;
  std::size_t bytes_field = 0x20;
  std::size_t inline_length_field = 0x154;
  std::size_t id_a_field = 0x90;
  std::size_t id_b_field = 0x98;
  std::size_t fixed_string_fields[7] = {0xa0, 0xa8, 0xb0, 0xd0, 0xb8, 0xf0, 0xf8};
  std::size_t extended_string_fields[5] = {0x100, 0x108, 0x110, 0x118, 0xe8};
  std::size_t tail_string_fields[9] = {0x160, 0x168, 0x170, 0x178, 0x180,
                                       0x188, 0x190, 0x198, 0x1a0};
  std::size_t array_a_field = 0x130;
  std::size_t array_b_field = 0x138;
  std::size_t optional_block_field = 0x140;
  std::size_t optional_object_field = 0x1a8;
  std::size_t flag_fields[3] = {0x148, 0x149, 0x14a};
  // Android: field 0xf0/0xf8 are bounded to 50, every other string to 900000.
  std::size_t short_string_limit = 50;
  std::size_t long_string_limit = 900000;
  std::size_t short_string_fields[2] = {0xf0, 0xf8};
  std::size_t array_count_limit = 100;
};

// Android normal_start_login_state(): base+kNormalStartLoginStateRootOffset ->
// root -> *(root+0) = connection -> *(connection+8) = login state, with an
// indexed-slot readability check (Android observer :87-108).
// iOS has no located anchor for that normal-start root, so the caller passes the
// storage address; 0 = unlocated and every reading is -1.
struct LoginStateSource {
  std::uint64_t root_storage_address = 0;
  // The three GOT singletons and the login flag of the Android body (:109-131)
  // have no located iOS counterpart. While false the log reports -1 (unknown)
  // and no address is invented.
  bool globals_attested = false;
  bool login_flag_attested = false;
  std::size_t connection_state_field = 8;
  std::size_t connection_slot_index_field = 0x58;
  std::size_t connection_slot_begin_field = 0x60;
  std::size_t connection_slot_end_field = 0x68;
  std::size_t connection_span = 0x70;
  std::size_t slot_stride = 0x20;
  std::size_t slot_vector_limit = 0x400;
};

// GameApp pending event, the login event-8 lifecycle on iOS.
// Android reads the same field in suppress_offline_connection_error_if_needed
// (cr_replay_probe.cpp:2342-2378); iOS pins the getter and fields in
// probe_engine_bridge.cpp:7409-7411,7438-7440. event 8 = LOGIN_FAILED (the modal the
// offline setter block deliberately does NOT suppress, bridge :7418,7499).
struct LoginEventSource {
  std::uint64_t base = 0;
  bool getter_attested = true;  // base+kGameAppGetterOffset is in the evidence table
  std::uintptr_t getter_offset = 0x14004;
  std::size_t event_field = 0x1ac;
  std::size_t argument_field = 0x1b0;
  std::size_t flags_field = 0x1a8;
  // Android game_app_context (:113-115) reads GameApp+0x510/+0x518. Only the
  // getter and the pending-event fields are pinned on iOS, so the context
  // fields stay unattested until their own evidence lands.
  std::size_t game_app_context_field = 0x510;
  std::size_t game_app_context_span = 0x518;
  bool game_app_context_attested = false;
};

struct PendingEventSnapshot {
  bool read = false;
  std::int32_t event = -1;
  std::int32_t argument = -1;
  std::int32_t flags = -1;
  bool login_failure_event_8 = false;
};

struct LoginObservation {
  std::uint32_t event = 0;
  std::int32_t pre_dispatch_state = -1;
  std::int32_t indexed_slot = -1;
  PendingEventSnapshot pending_before;
  bool armed = false;  // every field of the Android body ran
};

// Android :14-25. -1 null, -2 nonnull-but-unreadable, -3 out of range.
std::int32_t string_length(void *message, std::size_t field_offset,
                           const MessageLayout &layout);

// Android :27-37.
std::int32_t array_count(void *message, std::size_t field_offset,
                         const MessageLayout &layout);

// Android :39-44. 0 null, 1 readable, -1 nonnull-but-unreadable.
std::int32_t tri_state_presence(const void *pointer, std::size_t bytes = 1);

// Android :46-137. Called only at the pre-dispatch boundary, before the stock
// dispatcher runs. Returns the snapshot the post-dispatch line needs; the full
// Android log set is emitted while the message is still alive.
LoginObservation observe(void *message, const MessageLayout &layout,
                         const LoginStateSource &state, const LoginEventSource &events);

// The login event-8 lifecycle half of the same boundary: Android's inbound hook
// logs loginStateAfter after original(); this is the iOS equivalent, including
// the pending event that the offline setter block acts on.
void log_post_dispatch(const LoginObservation &before, const LoginStateSource &state,
                       const LoginEventSource &events);

// GameApp pending-event read (event/arg/flags). Never calls the getter unless
// `base` is non-zero and getter_attested is true.
PendingEventSnapshot read_pending_event(const LoginEventSource &events);

}  // namespace offline_login_metadata_observer
