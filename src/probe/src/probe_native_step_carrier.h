#pragma once
#include <cstdint>
// Must match patch_native_step.py: independently reserved from combat and T3.
namespace crprobe { namespace native_step_carrier {
inline constexpr std::uint64_t kEntry=0x711bac, kCave=0x136a700, kSlot=0x1609b68;
inline constexpr std::uint32_t kOriginal=0xa9be4ff4, kSecond=0xa9017bfd;
}}
