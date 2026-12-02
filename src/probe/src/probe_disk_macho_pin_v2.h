#pragma once
#include <cstdint>
#include <cstddef>
// probe_disk_macho_pin_v2.h -- DUAL disk Mach-O identity pin.
// The stock geometry/hash below is the baseline-v2 pin, byte-for-byte unchanged.
// The build-time patched copy moves the load commands by +80 bytes (one extra
// __DATA,__crprobe_slots section), re-signs (shorter __LINKEDIT) and therefore has
// its own LC offsets, geometry and normalized prefix hash.  Both are pinned here;
// the verifier selects exactly one from the image's ncmds/sizeofcmds.
namespace crprobe {namespace disk_macho_pin {
struct Range {std::uint64_t offset,size;};
inline constexpr std::uint64_t kSignatureCommand=13976;
inline constexpr std::uint64_t kLinkeditCommand=5264;
inline constexpr std::uint64_t kPrefixBytes=22769184;
inline constexpr std::uint64_t kLinkeditVmaddr=4318101504;
inline constexpr std::uint64_t kLinkeditVmSize=278528;
inline constexpr std::uint64_t kLinkeditFileOffset=22560768;
inline constexpr char kNormalizedSha[]="e76d081f5c17aad1626a90b3a0dbc1e38da9ee542b886c317567ef80dcb5e47e";
inline constexpr Range kNormalizedRanges[]={{13984,8},{5312,8}};

// --- build-time patched copy -----------------------------------------------------
// Everything below was recomputed from NR-patched.app/Nulls Royale (adhoc signed).
//   ncmds/sizeofcmds      = 130 / 14128
//   LC_CODE_SIGNATURE     @14056: dataoff 22769184 datasize 44752
//   __LINKEDIT            vmsize 262144, fileoff 22560768, filesize 253168
//   normalized prefix sha = 4482eafa3c666c3e4a15d534c844cea2ac558773f58dbc3c68e38875f0c186e9
inline constexpr std::uint64_t kPatchedSignatureCommand=14056;
inline constexpr std::uint64_t kPatchedLinkeditCommand=5344;
inline constexpr std::uint64_t kPatchedLinkeditVmSize=262144;
inline constexpr std::uint64_t kPatchedLinkeditFileSize=253168;
inline constexpr char kPatchedNormalizedSha[]="4482eafa3c666c3e4a15d534c844cea2ac558773f58dbc3c68e38875f0c186e9";
inline constexpr Range kPatchedNormalizedRanges[]={{14064,8},{5392,8}};

// A geometry names every field the verifier checks before hashing the prefix.
struct Geometry {
 std::uint64_t signature_command,linkedit_command,prefix_bytes;
 std::uint64_t linkedit_vmaddr,linkedit_vmsize,linkedit_fileoffset;
 const char* normalized_sha;
 const Range* normalized_ranges;std::size_t normalized_range_count;
};
inline constexpr Geometry kStockGeometry={
 kSignatureCommand,kLinkeditCommand,kPrefixBytes,
 kLinkeditVmaddr,kLinkeditVmSize,kLinkeditFileOffset,
 kNormalizedSha,kNormalizedRanges,sizeof(kNormalizedRanges)/sizeof(kNormalizedRanges[0])};
inline constexpr Geometry kPatchedGeometry={
 kPatchedSignatureCommand,kPatchedLinkeditCommand,kPrefixBytes,
 kLinkeditVmaddr,kPatchedLinkeditVmSize,kLinkeditFileOffset,
 kPatchedNormalizedSha,kPatchedNormalizedRanges,sizeof(kPatchedNormalizedRanges)/sizeof(kPatchedNormalizedRanges[0])};
}}
