#pragma once

// Android authority: native_runner/probe/cr_replay_probe.cpp
//   process_snapshot_operation_on_worker, Restore arm :2875-2879
//
// Android keeps one function pointer per native restore primitive and refuses
// the restore with SnapshotError::RestoreUnavailable when any of the four is
// null. The check runs before the stored wrapper's stream is computed or reset
// (:2881), so a missing primitive never touches the saved bytes. It is an
// availability gate, not a verification result; a deserialize/digest mismatch
// stays RestoreVerificationFailed.
//
// iOS resolves the same primitives by name from the generated offset table.
// This header keeps the reference order and the all-four-required rule in one
// production-owned body; the bridge wires the predicate to the named anchors.

namespace crprobe {

struct SnapshotRestoreAnchors {
  const char *reset_read;
  const char *reset_checksum;
  const char *deserialize_header;
  const char *deserialize_body;
};

// Reference order: reset_read, reset_checksum, deserialize_header,
// deserialize_body (cr_replay_probe.cpp:2875-2879).
constexpr SnapshotRestoreAnchors kSnapshotRestoreAnchors = {
    "kByteStreamResetReadOffset",
    "kByteStreamResetChecksumOffset",
    "kGameStateDeserializeHeaderOffset",
    "kGameStateDeserializeBodyOffset",
};

// True only when every primitive the reference requires is available. The
// predicate reports availability; it must never invoke the primitive (Android
// only reads the pointer). The chain short-circuits in the reference order, so
// the first missing primitive is the only one the predicate needs to reject.
template <typename Available>
bool snapshot_restore_primitives_available(Available &&is_available) {
  return is_available(kSnapshotRestoreAnchors.reset_read) &&
         is_available(kSnapshotRestoreAnchors.reset_checksum) &&
         is_available(kSnapshotRestoreAnchors.deserialize_header) &&
         is_available(kSnapshotRestoreAnchors.deserialize_body);
}

}  // namespace crprobe
