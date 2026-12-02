#pragma once
#include <cstdint>
namespace crprobe {
// Original cr_replay_probe.cpp3524-3578 tri-state, not null-as-failure.
struct ObservedEntityResource {
 bool valid=false, not_applicable=false;
 bool ability_class_read=false, ability_class_matches=false, parameters_read=false;
 std::uint64_t ability_vptr_offset=0;
 std::int32_t current_raw=0, capacity_raw=0, base_raw=0, limit_raw=0;
};
}
