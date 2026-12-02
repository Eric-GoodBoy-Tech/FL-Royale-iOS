#pragma once
#include <cstdint>


// (patch_remaining_carrier.py) tail-branch to these probe entry stubs. The
// resource entries need the original caller LR and x19 source, so a small
// assembly shim forwards x3=LR / x4=x19 to the C bridge; the spawn helper
// needs the complete x0-x8/q0-q7 argument ABI, so its shim saves the frame,
// calls the bridge and tail-branches the exact original. Bridge and original
// addresses are published by install_remaining_entry_carriers().
extern "C" {
extern std::uint64_t g_remaining_resource_whole_bridge;
extern std::uint64_t g_remaining_resource_fixed_bridge;
extern std::uint64_t g_remaining_spawn_helper_bridge;
extern std::uint64_t g_remaining_spawn_helper_original;

void remaining_resource_whole_carrier();
void remaining_resource_fixed_carrier();
void remaining_spawn_helper_carrier();
}
