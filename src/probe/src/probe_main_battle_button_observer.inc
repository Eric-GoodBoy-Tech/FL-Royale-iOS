
//
// Behaviour-preserving click observer: matched BattlePage button -> picker
// request and return; every other click is counted, logged (first 16) and
// forwarded to the original exactly once.

#include "probe_main_battle_button_observer.h"

#include <atomic>

#include <cstring>
#include <pthread.h>

#include "probe_log.h"
#include "probe_offline_login_pointer_guard.h"

#include "probe_buildtime_patch_generated.h"
#include "probe_engine_bridge.h"

namespace probe_main_battle_button_observer {

namespace guard = probe_offline_login_pointer_guard;

inline std::atomic<MainBattlePageClick> g_original_main_battle_page_click{nullptr};
inline std::atomic<PickerRequest> g_picker_request{nullptr};
inline std::atomic<LocalSessionReady> g_local_session_ready{nullptr};
inline std::atomic<std::uint32_t> g_main_battle_page_click_events{0};
inline Layout g_layout{};

inline void hook(void *page, void *clicked) {
  MainBattlePageClick original = g_original_main_battle_page_click.load(std::memory_order_acquire);
  if (original == nullptr) return;
  LocalSessionReady session_ready = g_local_session_ready.load(std::memory_order_acquire);
  PickerRequest picker = g_picker_request.load(std::memory_order_acquire);
  if (g_layout.attested && session_ready != nullptr && session_ready() && picker != nullptr &&
      guard::readable_range(page, g_layout.page_span)) {
    std::uint64_t wrapper = 0;
    if (guard::read_at(reinterpret_cast<std::uint64_t>(page) + g_layout.wrapper_field, &wrapper) &&
        guard::readable_range(reinterpret_cast<const void *>(wrapper), g_layout.wrapper_span)) {
      std::uint64_t button = 0;
      if (guard::read_at(wrapper + g_layout.button_field, &button) &&
          button != 0 && reinterpret_cast<void *>(button) == clicked) {
        picker();
        return;
      }
    }
  }
  const std::uint32_t event =
      g_main_battle_page_click_events.fetch_add(1, std::memory_order_relaxed) + 1;
  if (event <= 16) {
    std::uint64_t wrapper = 0;
    std::uint64_t button = 0;
    bool wrapper_present = false;
    if (guard::readable_range(page, g_layout.page_span)) {
      if (!guard::read_at(reinterpret_cast<std::uint64_t>(page) + g_layout.wrapper_field, &wrapper)) {
        wrapper = 0;
      }
      wrapper_present =
          wrapper != 0 && guard::readable_range(reinterpret_cast<const void *>(wrapper), g_layout.wrapper_span);
      if (wrapper_present) {
        if (!guard::read_at(wrapper + g_layout.button_field, &button)) button = 0;
      }
    }
    CRPROBE_LOGI("main-battle-click event=%u wrapper=%d button=%d matched=%d tid=%ld", event,
                 wrapper_present ? 1 : 0, button != 0 ? 1 : 0,
                 button != 0 && reinterpret_cast<void *>(button) == clicked ? 1 : 0,
                 static_cast<long>(pthread_mach_thread_np(pthread_self())));
  }
  original(page, clicked);
}

// H-B cave adapter.  Same Android policy as hook(), but it reports the
// ownership decision instead of forwarding itself: 1 = the matched BattlePage
// click requested the picker (the cave must return without running the stock
// body); 0 = not our click (the cave continues at entry+8 so the original
// runs exactly once).  The stock entry is only a liveness binding here; the
// entry+4 cave owns the actual continuation.
inline __attribute__((noinline)) int hook_forwarded(void *page, void *clicked) {
  MainBattlePageClick original = g_original_main_battle_page_click.load(std::memory_order_acquire);
  if (original == nullptr) return 0;
  LocalSessionReady session_ready = g_local_session_ready.load(std::memory_order_acquire);
  PickerRequest picker = g_picker_request.load(std::memory_order_acquire);
  if (g_layout.attested && session_ready != nullptr && session_ready() && picker != nullptr &&
      guard::readable_range(page, g_layout.page_span)) {
    std::uint64_t wrapper = 0;
    if (guard::read_at(reinterpret_cast<std::uint64_t>(page) + g_layout.wrapper_field, &wrapper) &&
        guard::readable_range(reinterpret_cast<const void *>(wrapper), g_layout.wrapper_span)) {
      std::uint64_t button = 0;
      if (guard::read_at(wrapper + g_layout.button_field, &button) &&
          button != 0 && reinterpret_cast<void *>(button) == clicked) {
        picker();
        return 1;
      }
    }
  }
  const std::uint32_t event =
      g_main_battle_page_click_events.fetch_add(1, std::memory_order_relaxed) + 1;
  if (event <= 16) {
    std::uint64_t wrapper = 0;
    std::uint64_t button = 0;
    bool wrapper_present = false;
    if (guard::readable_range(page, g_layout.page_span)) {
      if (!guard::read_at(reinterpret_cast<std::uint64_t>(page) + g_layout.wrapper_field, &wrapper)) {
        wrapper = 0;
      }
      wrapper_present =
          wrapper != 0 && guard::readable_range(reinterpret_cast<const void *>(wrapper), g_layout.wrapper_span);
      if (wrapper_present) {
        if (!guard::read_at(wrapper + g_layout.button_field, &button)) button = 0;
      }
    }
    CRPROBE_LOGI("main-battle-click event=%u wrapper=%d button=%d matched=%d tid=%ld", event,
                 wrapper_present ? 1 : 0, button != 0 ? 1 : 0,
                 button != 0 && reinterpret_cast<void *>(button) == clicked ? 1 : 0,
                 static_cast<long>(pthread_mach_thread_np(pthread_self())));
  }
  return 0;
}

bool configure(MainBattlePageClick original, PickerRequest picker_request,
               LocalSessionReady local_session_ready, const char **reason) {
  if (reason != nullptr) *reason = "ok";
  if (original == nullptr) {
    if (reason != nullptr) *reason = "original-click-null";
    return false;
  }
  g_original_main_battle_page_click.store(original, std::memory_order_release);
  g_picker_request.store(picker_request, std::memory_order_release);
  g_local_session_ready.store(local_session_ready, std::memory_order_release);
  return true;
}

inline MainBattlePageClick bound_original() {
  return g_original_main_battle_page_click.load(std::memory_order_acquire);
}

namespace {

// Cave 51 carries magic/schema/FNV-1a over its code bytes, exactly like the
// authority/setter cave.  A stale or clobbered cave must not arm the slot.
//
// The stamp offset is an EXPLICIT constant (0x70), never derived from the
// cave code size.  The patcher writes the stamp at BATTLE_CAVE_STAMP_OFF;
// reading it at kBattleCaveCodeSize is the H-B B1 defect (magic mismatch on
// every launch, so the slot was never published).
bool battle_carrier_cave_stamp_ok(std::uint64_t base, const char **reason) {
  static_assert(crprobe::buildtime_patch::kBattleCaveStampOffset >
                    crprobe::buildtime_patch::kBattleCaveCodeSize,
                "cave stamp must live after the code bytes");
  static_assert(crprobe::buildtime_patch::kBattleCaveStampOffset + 16 <=
                    crprobe::buildtime_patch::kBattleCaveSize,
                "cave stamp must fit inside the cave");
  std::uint8_t header[16] = {};
  const std::uint64_t stamp = base + crprobe::buildtime_patch::kBattleCaveOffset +
                              crprobe::buildtime_patch::kBattleCaveStampOffset;
  if (!crprobe::read_bytes(stamp, header, sizeof(header))) {
    if (reason != nullptr) *reason = "battle-cave-stamp-unreadable";
    return false;
  }
  if (std::memcmp(header, crprobe::buildtime_patch::kBattleCaveMagic,
                  sizeof(crprobe::buildtime_patch::kBattleCaveMagic)) != 0) {
    if (reason != nullptr) *reason = "battle-cave-magic-mismatch";
    return false;
  }
  std::uint32_t schema = 0;
  std::uint32_t crc = 0;
  std::memcpy(&schema, header + 8, sizeof(schema));
  std::memcpy(&crc, header + 12, sizeof(crc));
  if (schema != crprobe::buildtime_patch::kSchema) {
    if (reason != nullptr) *reason = "battle-cave-schema-mismatch";
    return false;
  }
  constexpr std::size_t kCodeSize =
      static_cast<std::size_t>(crprobe::buildtime_patch::kBattleCaveCodeSize);
  std::uint8_t code[kCodeSize] = {};
  if (!crprobe::read_bytes(base + crprobe::buildtime_patch::kBattleCaveOffset, code, sizeof(code))) {
    if (reason != nullptr) *reason = "battle-cave-unreadable";
    return false;
  }
  std::uint32_t value = 0x811C9DC5u;
  for (std::size_t index = 0; index < sizeof(code); ++index) {
    value ^= code[index];
    value *= 0x01000193u;
  }
  if (value != crc || crc != crprobe::buildtime_patch::kBattleCaveCodeFnv1a32) {
    if (reason != nullptr) *reason = "battle-cave-crc-mismatch";
    return false;
  }
  return true;
}

}  // namespace

bool publish_buildtime_carrier(const char **reason) {
  if (reason != nullptr) *reason = "ok";
  crprobe::EngineImage image = {};
  crprobe::engine_image(&image);
  if (!image.located) {
    if (reason != nullptr) *reason = "image-absent";
    return false;
  }
  const std::uint64_t base = image.base;

  std::uint32_t site_word = 0;
  if (!crprobe::read_u32(base + crprobe::buildtime_patch::kBattleStubSiteOffset, &site_word)) {
    if (reason != nullptr) *reason = "battle-site-unreadable";
    return false;
  }
  if (site_word != crprobe::buildtime_patch::kBattleSiteWord) {
    if (reason != nullptr) *reason = "battle-site-mismatch";
    return false;
  }
  if (!battle_carrier_cave_stamp_ok(base, reason)) return false;

  const std::uint64_t slot = base + crprobe::buildtime_patch::kBattleSlotOffset;
  std::uint64_t current = 0;
  if (!crprobe::read_u64(slot, &current)) {
    if (reason != nullptr) *reason = "battle-slot-unreadable";
    return false;
  }
  // The H-B slot must still be the next unused 8-byte zero slot.  A nonzero
  // value means another carrier owns it; never clobber it.
  if (current != 0) {
    if (reason != nullptr) *reason = "battle-slot-not-zero";
    return false;
  }

  const std::uint64_t adapter = reinterpret_cast<std::uint64_t>(&hook_forwarded);
  if (!crprobe::write_bytes(slot, &adapter, sizeof(adapter))) {
    if (reason != nullptr) *reason = "battle-slot-write-failed";
    return false;
  }
  std::uint64_t readback = 0;
  if (!crprobe::read_u64(slot, &readback) || readback != adapter) {
    if (reason != nullptr) *reason = "battle-slot-readback-mismatch";
    return false;
  }
  if (reason != nullptr) *reason = "buildtime-battle-slot";
  return true;
}

}  // namespace probe_main_battle_button_observer
