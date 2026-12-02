#include <cstdint>

// Stable symbols the assembly entry shims load. Definitions live in their own
// TU because the remaining body (.inc) is compiled inside an anonymous
// namespace; only these three published addresses need external linkage.
extern "C" {
std::uint64_t g_remaining_resource_whole_bridge = 0;
std::uint64_t g_remaining_resource_fixed_bridge = 0;
std::uint64_t g_remaining_spawn_helper_bridge = 0;
std::uint64_t g_remaining_spawn_helper_original = 0;
}
