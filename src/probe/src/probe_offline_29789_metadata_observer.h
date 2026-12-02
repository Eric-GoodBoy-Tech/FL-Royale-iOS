#pragma once

// ============================================================================
// iOS counterpart of FL-Royale/baseline/native_runner/probe/
// offline_29789_metadata_observer.inc (CU-000298, Android lines 10-79).
//
// Android lifecycle: deferred, read-only summary of the pinned v15 29789 item
// array. The file installs nothing; it is invoked from the inbound dispatcher
// only after that hook has established ID 29789 and BEFORE original dispatch
// (cr_replay_probe.cpp:8204-8207). No item IDs, bytes, pointers or account
// values are logged -- only a type histogram.
//
// iOS status (strict): there is no inbound-dispatch observation point in
// src/probe/src, and the 29789 message array layout (message+0x98, array count
// +0xc, item vtable+0x20 getter) has no iOS evidence. Layout::attested and a
// non-zero ImageRange are therefore required before the body reads or calls
// anything; while unset, observe() logs the refusal and returns.
//
// The one behaviour that must not be dropped is the getter gate: the Android
// body only calls the virtual type getter when its address lies inside the
// pinned libg executable range (offline_29789_metadata_observer.inc:48-55). The
// iOS equivalent is the located main-image range, so a vtable slot is never
// invoked outside the client image.
// ============================================================================

#include <cstddef>
#include <cstdint>

namespace offline_29789_metadata_observer {

struct Layout {
  bool attested = false;
  std::size_t message_span = 0xa0;
  std::size_t array_field = 0x98;
  std::size_t array_span = 0x10;
  std::size_t array_count_field = 0xc;
  std::size_t array_data_field = 0x0;
  std::size_t item_vtable_field = 0x0;
  std::size_t vtable_span = 0x28;
  std::size_t vtable_getter_field = 0x20;
  std::int32_t maximum_count = 512;
  std::int32_t maximum_type = 27;
  std::size_t histogram_slots = 28;  // indexes 0..27; type 0 is never counted
};

// The located main-image range (probe_engine_bridge.cpp engine_image()). A zero
// size refuses every getter call: there is no invented fallback range.
struct ImageRange {
  std::uint64_t base = 0;
  std::uint64_t size = 0;
  bool contains(std::uint64_t address) const {
    return base != 0 && size != 0 && address >= base + 0x1000 && address < base + size;
  }
};

// Android :10-79. Read-only; bounded event counter (first two events).
void observe(void *message, const Layout &layout, const ImageRange &image);

}  // namespace offline_29789_metadata_observer
