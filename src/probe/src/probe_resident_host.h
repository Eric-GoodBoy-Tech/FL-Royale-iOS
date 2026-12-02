#pragma once

// ============================================================================

//
// Android authority: native_runner/probe/resident_multimatch.inc:1-1636.
// Android's resident module reaches the engine through process globals
// (g_game_state_*, g_control_*, g_combat_*, ...). iOS has no such globals: the
// probe owns one MatchGlobal (probe_engine_bridge.cpp) and reaches the engine
// through the anchors in probe_offsets_generated.h. This adapter is the thin
// boundary Android does not need, and nothing more:
//
//   * every op forwards to an already existing iOS primitive
//     (engine_create_match_json, probe_parse_json_text, eta_* telemetry,
//      probe_before_step's pieces, encode_observe/encode_observe_atomic, ...);
//   * no op invents an offset, fabricates a value, or writes engine memory;
//   * an op whose iOS counterpart does not exist yet is installed as nullptr,
//     so the resident module fails closed instead of pretending.
//
// install_resident_host() copies a process-lifetime table by value through the
// module's own resident_install_host(). It performs no engine call; it is safe
// to run at bootstrap before a client image is located.
// ============================================================================

namespace crprobe {

// Installs the resident adapter. Idempotent; the table outlives the process.
void install_resident_host();

}  // namespace crprobe
