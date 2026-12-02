#pragma once

// Single-command step-boundary mailbox (host-testable).
//
// This is an iOS-only control-surface mailbox: the `native-command` verb
// enqueues raw command JSON and the probe step boundary drains it.  Its
// sequence contract is copied from the Android one-command native mailbox
// (cr_replay_probe.cpp:8036-8065): pending is kept after a drain, so a
// finished drain leaves pending == processed and the next enqueue is accepted.

// mailbox (probe_native_touch_probe_glue.inc:117-150), which the stock
// controller update hooks drain (probe_native_render_process_pending_command).
//
// Android also retires a command whose manager/generation was superseded by the
// next loadReplay (cr_replay_probe.cpp:8557-8561): processed catches up with
// pending, the payload is cleared and last_succeeded becomes false, so the
// mailbox cannot stay permanently busy either.
//
// This header is the platform-independent state machine only.  The bridge owns
// the data (mutex, JSON payload) and calls these functions from the
// `native-command` verb and from probe_native_mailbox_process.  The host test

// twice to prove the mailbox is reusable.
// ============================================================================

#include <cstdint>

namespace crprobe {

struct ProbeNativeMailboxState {
  std::uint64_t pending_sequence = 0;
  std::uint64_t processed_sequence = 0;
  std::uint64_t pending_generation = 0;
  std::uint64_t pending_manager = 0;
  // Sequence claimed by a drain that is running the injection right now.
  // 0 = no drain in flight.  A claimed sequence keeps the mailbox busy until it
  // is committed/retired, so the unlocked injection window cannot be re-entered
  // and a new command cannot overwrite the payload being injected.
  std::uint64_t in_flight_sequence = 0;
  bool last_succeeded = false;
};

// Idle == a queue-time enqueue is accepted.  pending == processed is the state
// a finished drain leaves behind (pending is kept, not zeroed); 0 == 0 is the
// fresh state.
inline bool probe_native_mailbox_idle(const ProbeNativeMailboxState &state) {
  return state.pending_sequence == state.processed_sequence && state.in_flight_sequence == 0;
}

// Queue-time admission.  Same contract as Android's
// `++g_pending_native_command_sequence` under g_control_mutex: reject while a
// command occupies the mailbox, otherwise publish the next sequence bound to
// the caller's manager/generation.  The caller writes the payload after this
// returns true, still holding the mailbox mutex.
inline bool probe_native_mailbox_enqueue(ProbeNativeMailboxState &state, std::uint64_t manager,
                                         std::uint64_t generation, std::uint64_t *sequence_out) {
  if (!probe_native_mailbox_idle(state)) return false;
  const std::uint64_t sequence = state.processed_sequence + 1;
  state.pending_sequence = sequence;
  state.pending_manager = manager;
  state.pending_generation = generation;
  if (sequence_out != nullptr) *sequence_out = sequence;
  return true;
}

enum class ProbeNativeMailboxDrain {
  None,     // nothing to do; the caller returns
  Claimed,  // sequence_out owns the in-flight slot: inject, then commit
  Retired,  // stale command discarded; processed caught up (mailbox idle again)
};

// Step-boundary decision.  `published_*` come from engine_match_state at the
// boundary; `caller_manager` is the manager the boundary was entered with.
//
//  - A command whose manager/generation is no longer the published one can
//    never be drained, so it is retired (Android :8557-8561) instead of being
//    left with pending != processed -> permanently busy.
//  - A stale caller (old controller) must not consume a command that belongs to
//    the current published match; it gets None and the right boundary drains it.
inline ProbeNativeMailboxDrain probe_native_mailbox_claim(ProbeNativeMailboxState &state,
                                                          std::uint64_t caller_manager,
                                                          bool published_valid,
                                                          std::uint64_t published_manager,
                                                          std::uint64_t published_generation,
                                                          std::uint64_t *sequence_out) {
  if (state.pending_sequence == state.processed_sequence || state.in_flight_sequence != 0) {
    return ProbeNativeMailboxDrain::None;
  }
  const std::uint64_t sequence = state.pending_sequence;
  if (sequence_out != nullptr) *sequence_out = sequence;
  const bool current = published_valid && state.pending_manager == published_manager &&
                       state.pending_generation == published_generation;
  if (!current) {
    // Retire exactly like Android's generation guard: processed catches up with
    // the pending sequence and the receipt reports failure.  pending_sequence
    // keeps its value, so pending == processed and the next enqueue is accepted.
    state.processed_sequence = sequence;
    state.last_succeeded = false;
    return ProbeNativeMailboxDrain::Retired;
  }
  if (caller_manager != published_manager) return ProbeNativeMailboxDrain::None;
  state.in_flight_sequence = sequence;
  return ProbeNativeMailboxDrain::Claimed;
}

// Commit (or discard) the claimed sequence after the engine call.
// `still_current` is Android's post-injection :8054-8058 re-check.  When the
// manager/generation changed while the command was being injected, the sequence
// is still consumed (processed advances, last_succeeded=false) so the mailbox
// cannot stay busy (Android :8557-8561).
inline void probe_native_mailbox_commit(ProbeNativeMailboxState &state, std::uint64_t sequence,
                                        bool still_current, bool succeeded) {
  if (sequence == 0 || state.in_flight_sequence != sequence) return;
  state.in_flight_sequence = 0;
  if (!still_current) {
    state.processed_sequence = sequence;
    state.last_succeeded = false;
    return;
  }
  if (sequence > state.processed_sequence) {
    state.processed_sequence = sequence;
    state.last_succeeded = succeeded;
  }
}

}  // namespace crprobe
