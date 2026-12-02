#pragma once
#include <cstdint>
namespace crprobe {namespace disk_macho_pin {
struct Range {std::uint64_t offset,size;};
inline constexpr std::uint64_t kSignatureCommand=13976;
inline constexpr std::uint64_t kLinkeditCommand=5264;
inline constexpr std::uint64_t kPrefixBytes=22769184;
inline constexpr std::uint64_t kLinkeditVmaddr=4318101504;
inline constexpr std::uint64_t kLinkeditVmSize=278528;
inline constexpr std::uint64_t kLinkeditFileOffset=22560768;
inline constexpr char kNormalizedSha[]="4cecdd700e7dcdfc4e01698290804bc6d1dd9c69479fca4e34291fc4ab9d126a";
inline constexpr Range kNormalizedRanges[]={{13984,8},{5312,8}};
}}
