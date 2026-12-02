#pragma once

// ============================================================================

//
// Android cr_replay_probe.cpp:7942-8025 process_pending_player_local_deploy
// revalidates the queued request against the game-thread scene sample before
// it resolves or appends anything:
//
//   generation_ready : cache.ready && cache.generation == request.generation &&
//                      cache.{singleton,controller,manager,battle_context,world,queue}
//                                  == request.{...}                 (:7957-7966)
//   same_scene       : g_replay_manager_getter() == request.singleton &&
//                      read_player_local_scene(...) &&
//                      singleton+0x48 == request.battle_context &&
//                      manager+0xa8   == request.world &&
//                      scene.queue    == request.queue &&
//                      scene.tick in [requested_tick, requested_tick + 64] &&
//                      process_monotonic_now_ns() <= deadline       (:7978-7989)
//
// The bridge owns the mailbox/cache storage and the native reads; these are the
// pure comparisons, so a host test can drive the exact revalidation facts (a
// scene-generation bump with identical pointers, a pointer swap, the tick-window
// edge and the deadline) without an engine.
// ============================================================================

#include <cstdint>

namespace crprobe {

// Android cr_replay_probe.cpp:450-488 PlayerLocalDeployRequest/StatusCache
// identity fields.  `generation` is the scene-cache generation, not the engine
// match generation; a scene swap bumps it even when every pointer is reused.
struct PlayerLocalSceneIdentity {
  std::uint64_t singleton = 0;
  std::uint64_t controller = 0;
  std::uint64_t manager = 0;
  std::uint64_t battle_context = 0;
  std::uint64_t world = 0;
  std::uint64_t queue = 0;
  std::uint64_t generation = 0;
};

struct PlayerLocalRequestIdentity {
  PlayerLocalSceneIdentity scene;
  std::int32_t requested_tick = 0;
  std::int64_t deadline_ns = 0;
};

// Android :7957-7966 generation_ready.
inline bool probe_player_local_generation_ready(bool cache_ready, const PlayerLocalSceneIdentity &cache,
                                                const PlayerLocalSceneIdentity &request) {
  return cache_ready && cache.generation == request.generation &&
         cache.singleton == request.singleton && cache.controller == request.controller &&
         cache.manager == request.manager && cache.battle_context == request.battle_context &&
         cache.world == request.world && cache.queue == request.queue;
}

// Android :7978-7989 same_scene.  `live_*` are the values read on the game-step
// thread; the scene reader has already validated the manager chain, and this
// comparison ties the live scene back to the queued request snapshot.
inline bool probe_player_local_same_scene(const PlayerLocalRequestIdentity &request, std::uint64_t live_singleton,
                                          std::uint64_t live_manager, std::uint64_t live_battle_context,
                                          std::uint64_t live_world, std::uint64_t live_queue,
                                          std::int32_t live_tick, std::int64_t now_ns) {
  if (live_singleton != request.scene.singleton || live_manager != request.scene.manager ||
      live_battle_context != request.scene.battle_context || live_world != request.scene.world ||
      live_queue != request.scene.queue || live_tick < 0 || live_tick < request.requested_tick) {
    return false;
  }
  if (live_tick - request.requested_tick > 64) return false;
  return now_ns <= request.deadline_ns;
}

// Android :7957-7959 runtime_ready is the lane gate, not the engine match
// identity: the stock deploy drain only serves the Headless lane with no
// resident mode and no controlled manager.  On iOS the stock local scene is
// the Headless lane and the configured replay lane publishes the controlled
// tick basis, so the three terms stay separate from the match lookup.
inline bool probe_player_local_lane_headless(bool resident_mode_active, bool controlled_lane,
                                             bool native_mode) {
  return !resident_mode_active && !controlled_lane && !native_mode;
}

// Android :7997: the post-format re-check re-reads the runner mode before the
// one inject. `formatted` and `identity_current` are the values the caller
// already established; `lane_headless_now` is the fresh read after formatting.
// The entry gate has already returned when the lane is not headless, so the
// stale runtime_ready term of the original conjunction is true here.
inline bool probe_player_local_append_ready(bool formatted, bool lane_headless_now,
                                            bool identity_current) {
  return formatted && lane_headless_now && identity_current;
}

}  // namespace crprobe
