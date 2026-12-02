#pragma once

// iOS counterpart of FL-Royale/baseline/native_runner/probe/probe_hook.h:36-46
// `verify_native_hook_table`.
//
// Android keeps one ordered NativeHookSpec table and compares each hook's
// 16-byte prologue at libg_base+offset before install_inline_hook. iOS has no

// not-needed by design): the two engine entries are redirected ON DISK by
// tools/patch_app_buildtime.py. The iOS verification is therefore the same
// ordered-table shape over the generated build-time descriptor:
//
//   * each entry's 4-byte site word must equal the patched branch word
//     (kAuthoritySiteWord / kSetterSiteWord), the analogue of the Android
//     prologue comparison;
//   * the shared __TEXT code cave must carry the magic, schema and FNV-1a code
//     hash burned into the generated table (the analogue of the remaining
//     prologue bytes).
//
// Nothing here installs or writes code. It is a fail-closed verifier used by
// the bootstrap BEFORE server_start (C13 install -> latch -> serve), so the
// hook-registration decision is made on the live main image and reported once
// per process.

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "probe_buildtime_patch_generated.h"
#include "probe_engine_bridge.h"

namespace crprobe {

// probe_hook.h:26-35 shape, reduced to the fields the iOS descriptor has.
struct NativeHookSite {
  std::uint64_t offset;
  std::uint32_t expected_word;
  const char *label;
};

// probe_hook.h:36-46: one ordered entry.
inline bool verify_native_hook_site(std::uint64_t base, const NativeHookSite &site) {
  std::uint32_t word = 0;
  return read_u32(base + site.offset, &word) && word == site.expected_word;
}

// Number of matching entries; the caller compares it with count.
inline std::size_t count_native_hook_table(std::uint64_t base, const NativeHookSite *sites, std::size_t count) {
  std::size_t matched = 0;
  for (std::size_t index = 0; index < count; ++index) {
    if (verify_native_hook_site(base, sites[index])) ++matched;
  }
  return matched;
}

// probe_hook.h:36-46: all-or-nothing gate over the ordered table.
inline bool verify_native_hook_table(std::uint64_t base, const NativeHookSite *sites, std::size_t count) {
  if (sites == nullptr || count == 0) return false;
  return count_native_hook_table(base, sites, count) == count;
}

// verification shared by both patched entries (the bridge's
// buildtime_cave_stamp_ok, expressed against the generated constants).
inline bool verify_native_hook_cave(std::uint64_t base) {
  std::uint8_t header[16] = {};
  const std::uint64_t stamp = buildtime_patch::kCaveOffset + buildtime_patch::kCaveCodeSize;
  if (!read_bytes(base + stamp, header, sizeof(header))) return false;
  if (std::memcmp(header, buildtime_patch::kCaveMagic, sizeof(buildtime_patch::kCaveMagic)) != 0) return false;
  std::uint32_t schema = 0;
  std::uint32_t crc = 0;
  std::memcpy(&schema, header + 8, sizeof(schema));
  std::memcpy(&crc, header + 12, sizeof(crc));
  if (schema != buildtime_patch::kSchema) return false;
  std::uint8_t code[static_cast<std::size_t>(buildtime_patch::kCaveCodeSize)] = {};
  if (!read_bytes(base + buildtime_patch::kCaveOffset, code, sizeof(code))) return false;
  std::uint32_t value = 0x811C9DC5u;
  for (std::size_t index = 0; index < sizeof(code); ++index) {
    value ^= code[index];
    value *= 0x01000193u;
  }
  return value == crc && crc == buildtime_patch::kCaveCodeFnv1a32;
}

}  // namespace crprobe
