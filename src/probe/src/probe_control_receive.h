#pragma once

#include <cstddef>

namespace crprobe {


// `cr_replay_probe.cpp:7805-7825 receive_live_control_command`.
//
// Contract (do not "improve" it):
//   - false when command == nullptr or capacity < 2;
//   - recv() chunks are appended until a CR or LF appears; the terminator is
//     replaced by NUL and the command is returned;
//   - bytes after the first terminator in the same recv() are discarded, so a
//     pipelined second line is NOT served;
//   - EOF (recv == 0) or a recv error with no terminator returns false, even
//     when a partial line is buffered;
//   - filling `capacity - 1` bytes without a terminator returns false.
// The production caller is handle_persistent_control_session() with a 4096-byte
// command buffer (cr_replay_probe.cpp:7827-7844).
bool receive_live_control_command(int fd, char *command, std::size_t capacity);

// The one-shot accept reader in `run_control_server` (cr_replay_probe.cpp:
// 7880-7896). It intentionally differs from the live-session reader:
//   - recv() <= 0 breaks and the partial command accumulated so far is served;
//   - a full `capacity - 1` buffer is served truncated (no error response).
// Caller buffer: kMaxControlRequestBytes = 64 KiB + 1024 (cr_replay_probe.cpp:
// 411-412).
void receive_control_request_once(int fd, char *command, std::size_t capacity);

}  // namespace crprobe
