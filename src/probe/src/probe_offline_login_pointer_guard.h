#pragma once

// ============================================================================
// iOS counterpart of FL-Royale/baseline/native_runner/probe/
// offline_login_pointer_guard.h (CU-000303, Android lines 15-28).
//
// Android problem (offline_login_pointer_guard.h:9-12): the three constants are
// GOT entries, and a GOT entry holds the ADDRESS of the singleton pointer
// STORAGE -- not the live object. Treating the GOT entry as the object reads
// the storage address as if it were an engine object, so every field read after
// it is garbage. The Android helper therefore performs TWO guarded
// dereferences and returns nullptr unless both succeeded on readable memory:
//
//     storage = *(base + got_rva)     GOT entry   -> pointer storage
//     object  = *(storage)            storage     -> live object
//
// iOS has no GOT entry for these singletons. The located anchors in
// probe_offsets_generated.h name the STORAGE slots directly (kind "constant",
// 运行期), so the live object is ONE dereference from the slot:
//
//     kLiveSingletonGlobalOffset       0x15C08C0   probe_offsets_generated.h:373
//     kGameStateContextAHolderOffset   0x15BF2F8   probe_offsets_generated.h:417
//     (the holder's second hop is +0x20, kGameStateContextASecondHopOffset,
//      probe_offsets_generated.h:418 -- a field offset, not an object)
//
// Both indirections are exposed here on purpose:
//   * read_storage_object()    storage slot -> live object (the iOS form);
//   * read_got_double_deref()  GOT entry -> storage -> live object (the Android
//     form) so an integration that really has a GOT-style slot cannot silently
//     skip the second guard, and one with a storage slot does not get a
//     fabricated extra indirection.
//
// Every read is bounded by vm_region_64 (readable protection) and performed by
// vm_read_overwrite; a nonnull-but-unreadable value is reported as such
// (-1 / nullptr) and never returned as an object. No writes, no engine calls,
// no runtime __TEXT patch.
// ============================================================================

#include <cstddef>
#include <cstdint>
#include <cstring>

#include <mach/mach.h>
#include <mach/vm_map.h>
#include <mach/vm_region.h>

namespace probe_offline_login_pointer_guard {

// Located storage slots (iOS). Evidence: probe_offsets_generated.h:373 and :417.
inline constexpr std::uint64_t kLiveSingletonStorageRva = 0x15C08C0ull;
inline constexpr std::uint64_t kGameStateContextAHolderStorageRva = 0x15BF2F8ull;

// Android counterpart constants, kept as documentation only. They are libg GOT
// RVAs and must never be applied to the iOS image.
inline constexpr std::uint64_t kAndroidGlobalAManagerGot = 0x018e58e8ull;
inline constexpr std::uint64_t kAndroidHomeWrapperGot = 0x018e5968ull;
inline constexpr std::uint64_t kAndroidDispatcherGot = 0x018e5928ull;

// process_range_is_readable() of the Android probe, restricted to this task:
// true only when every page in [address, address+size) is mapped readable.
// vm_region_64 reports the region CONTAINING the address, so the walk advances
// to that region's end and re-queries; a 64-region ceiling makes a pathological
// sparse range fail closed instead of spinning.
inline bool readable_range(const void *pointer, std::size_t size) {
  const std::uint64_t address = reinterpret_cast<std::uint64_t>(pointer);
  if (address == 0 || size == 0) return false;
  const std::uint64_t end = address + static_cast<std::uint64_t>(size);
  if (end < address) return false;  // overflow
  std::uint64_t cursor = address;
  for (int guard = 0; guard < 64 && cursor < end; ++guard) {
    vm_address_t region = static_cast<vm_address_t>(cursor);
    vm_size_t region_size = 0;
    vm_region_basic_info_data_64_t info = {};
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    const kern_return_t result = vm_region_64(mach_task_self(), &region, &region_size,
                                              VM_REGION_BASIC_INFO_64,
                                              reinterpret_cast<vm_region_info_t>(&info), &count,
                                              &object);
    if (object != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), object);
    if (result != KERN_SUCCESS || region_size == 0) return false;
    if (cursor < region || cursor >= static_cast<std::uint64_t>(region) + region_size) return false;
    if ((info.protection & VM_PROT_READ) == 0) return false;
    const std::uint64_t region_end = static_cast<std::uint64_t>(region) + region_size;
    if (region_end <= cursor) return false;
    cursor = region_end;
  }
  return cursor >= end;
}

inline bool read_bytes(std::uint64_t address, void *out, std::size_t size) {
  if (address == 0 || out == nullptr || size == 0 || size > 1024 * 1024) return false;
  vm_size_t read = 0;
  const kern_return_t result = vm_read_overwrite(mach_task_self(), static_cast<vm_address_t>(address),
                                                 static_cast<vm_size_t>(size),
                                                 reinterpret_cast<vm_address_t>(out), &read);
  return result == KERN_SUCCESS && read == size;
}

template <typename T>
inline bool read_at(std::uint64_t address, T *out) {
  if (out == nullptr) return false;
  T value = {};
  if (!read_bytes(address, &value, sizeof(value))) return false;
  *out = value;
  return true;
}

// Android read_object_field<T>(object, offset): no readability pre-check, the
// callers gate it. Here the read is bounded by vm_read_overwrite itself.
template <typename T>
inline T read_object_field(std::uint64_t object, std::size_t offset) {
  T value = {};
  if (!read_at(object + static_cast<std::uint64_t>(offset), &value)) return T{};
  return value;
}

// 0 = null, 1 = nonnull and readable for `bytes`, -1 = nonnull but unreadable.
// Android tri_state_presence(pointer, bytes) semantics.
inline std::int32_t tri_state_presence(const void *pointer, std::size_t bytes = 1) {
  if (pointer == nullptr) return 0;
  return readable_range(pointer, bytes) ? 1 : -1;
}


// ---- the two guarded indirections -----------------------------------------

// iOS form: base + storage_rva IS the pointer storage. The live object is the
// single dereference; a storage slot that is unreadable or holds 0 yields
// nullptr (never a partially applied read).
inline void *read_storage_object(std::uint64_t base, std::uint64_t storage_rva) {
  if (base == 0) return nullptr;
  const std::uint64_t slot = base + storage_rva;
  if (slot < base) return nullptr;  // RVA overflow
  std::uint64_t object = 0;
  if (!read_at(slot, &object) || object == 0) return nullptr;
  return reinterpret_cast<void *>(object);
}

// Android form (offline_login_pointer_guard.h:14-28): base + got_rva holds the
// ADDRESS of the storage, and the storage holds the live object. Both hops are
// guarded exactly like the Android original, which is what makes the GOT entry
// distinguishable from the object.
inline void *read_got_double_deref(std::uint64_t base, std::uint64_t got_rva) {
  if (base == 0) return nullptr;
  const std::uint64_t got_slot = base + got_rva;
  if (got_slot < base) return nullptr;
  std::uint64_t storage = 0;
  if (!read_at(got_slot, &storage) || storage == 0) return nullptr;
  if (!readable_range(reinterpret_cast<const void *>(storage), sizeof(std::uint64_t))) return nullptr;
  std::uint64_t object = 0;
  if (!read_at(storage, &object) || object == 0) return nullptr;
  return reinterpret_cast<void *>(object);
}

// Android read_live_object(base, got_rva, readable): a pointer-returning helper
// whose readable callback is the caller's range check. On iOS the callback is
// readable_range(). Kept name-compatible so the ported observer bodies read the
// same way as their Android originals; selects the Android two-hop form because
// the name says "got".
inline void *read_live_object(std::uint64_t base, std::uint64_t got_rva,
                              bool (*readable)(const void *, std::size_t)) {
  if (base == 0) return nullptr;
  const std::uint64_t got_slot = base + got_rva;
  if (got_slot < base) return nullptr;
  if (readable == nullptr || !readable(reinterpret_cast<const void *>(got_slot), sizeof(void *))) {
    return nullptr;
  }
  std::uint64_t storage = 0;
  if (!read_at(got_slot, &storage) || storage == 0) return nullptr;
  if (!readable(reinterpret_cast<const void *>(storage), sizeof(void *))) return nullptr;
  std::uint64_t object = 0;
  if (!read_at(storage, &object) || object == 0) return nullptr;
  return reinterpret_cast<void *>(object);
}

}  // namespace probe_offline_login_pointer_guard
