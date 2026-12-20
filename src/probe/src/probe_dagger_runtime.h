#pragma once
#include "probe_dagger_post_action.h"
namespace crprobe {
struct MatchState;
struct DaggerSourceContext {
  std::uint64_t source=0;
  std::uint32_t native_id=0;
  std::int32_t owner=-1, tick=-1;
};
struct DaggerTargetContext {
  bool validated=false, present=false;
  std::uint32_t native_id=0;
  std::int32_t owner=-1;
};
// Exact current combat owner and unique same-vector source, with fresh native
// world/OM/tick reads. No collect cache or engine_match_state pending shortcut.
bool eta_dagger_source_context(const dagger_post_action::Owner&,std::uint64_t,DaggerSourceContext*);
bool eta_tower_target_context(const dagger_post_action::Owner&,std::uint64_t,DaggerTargetContext*);
bool dagger_prepare_owned_load(const MatchState&);
void dagger_begin_analysis_epoch(const MatchState&);
void dagger_end_owned_epoch();
}
