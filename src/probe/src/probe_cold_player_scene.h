#pragma once

// ============================================================================
// Cold player/scene research units -- public contract.
//
// Android source of truth:
//   FL-Royale/baseline/native_runner/probe/cold_player_scene.inc:1-158
//     record_cold_player_frame     :9-42
//     cold_scene_local_authority   :48-63
//     install_cold_scene_authority :65-74
//     sample_cold_player_scene     :76-97
//     start_cold_player_scene      :99-158
//
// Bodies live in probe_cold_player_scene.inc, included INSIDE `namespace crprobe`
// in probe_engine_bridge.cpp (see the .inc header for the required context).
//
// The iOS counterpart predicate/installer that already exists in the bridge
// (cold_scene_local_authority_ios / install_cold_scene_authority_ios,
// probe_engine_bridge.cpp:6897-7007) is the currently wired duplicate of these
// two units. Integration must reconcile them (report_cold.md, dependency D2);
// this deliverable does not edit the bridge.
// ============================================================================

#include <cstdint>

namespace crprobe {
namespace cold_player {

// Android cold_player_scene.inc:4-7 (engine-side ownership globals).
void *scene_controller();
void *scene_manager();
std::uint32_t scene_frames();
std::uint64_t scene_generation();
void publish_scene_manager(void *manager);    // cold_player_scene.inc:151
void publish_scene_controller(void *controller);  // cold_player_scene.inc:155
void begin_scene_generation();               // local_app_scene.inc:229-235 counterpart
// local_app_scene.inc:230-231: `g_cold_scene_generation = g_local_generation`
// at battle start, after the session generation has advanced.
void set_scene_generation(std::uint64_t generation);
// Post-decode world field of the published scene manager (cold_player_scene.inc:149).
void *scene_world();

// Android cold_player_scene.inc:9-42. Writes tick-%04d.json for every captured
// 5th tick in [0,300] and injects the owner-1 deploy at tick 200.
void record_cold_player_frame(void *manager, int tick);

// Android cold_player_scene.inc:48-63. Returns 1 when the manager is the local
// authority (scene manager shortcut, world state 3, mode kinds 15/6, or the
// alternate-handler state flag).
std::int32_t cold_scene_local_authority(void *manager);

// Android cold_player_scene.inc:65-74. Android returns void and only logs; the
// port returns the verification outcome (no semantic change: failure still just
// reports). Uses only the build-time site/slot; never writes __TEXT.
bool install_cold_scene_authority(std::uintptr_t base);

// Android cold_player_scene.inc:76-97. One diagnostic sample every 60 frames.
void sample_cold_player_scene();

// Android cold_player_scene.inc:99-158.
bool start_cold_player_scene(void *parsed, void *context_a, void *context_b);

// Android cold_home_scene.inc:229 / cold_player_scene.inc:128 shared call:


// verified raw stock body; one argument, void, one call, same game thread.
bool start_controller_transition(void *singleton);

// Evidence surface (no state change): which step blocked a start.
struct StartEvidence {
  bool identity_synced = false;
  bool source_constructed = false;
  bool snapshot_created = false;
  bool scene_prepared = false;
  bool scene_kind_written = false;
  bool controller_transitioned = false;
  bool controller_constructed = false;
  bool decoded = false;
  bool world_restored = false;
  bool scene_set = false;
  bool authority_installed = false;
  const char *blocked = "";
};
StartEvidence start_evidence();

}  // namespace cold_player
}  // namespace crprobe
