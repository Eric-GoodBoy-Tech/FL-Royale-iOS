// iOS port of normal_mode4_origin_observer.inc (CU-000297).
//
// Bounded metadata probe of the live mode-4 origin path. Always forwards.

#include "probe_normal_mode4_origin_observer.h"

#include <atomic>

#include <pthread.h>

#include "probe_log.h"
#include "probe_offline_login_pointer_guard.h"

namespace probe_normal_mode4_origin_observer {

namespace guard = probe_offline_login_pointer_guard;

inline std::atomic<NormalMode4Origin> g_original_normal_mode4_origin{nullptr};
inline std::atomic<ReplayManagerGetter> g_replay_manager_getter{nullptr};
inline std::atomic<std::uint64_t> g_image_base{0};
inline std::atomic<std::uint32_t> g_normal_mode4_origin_events{0};
inline Layout g_layout{};

namespace {

inline std::uint64_t caller_rva(std::uint64_t return_address) {
  const std::uint64_t base = g_image_base.load(std::memory_order_acquire);
  return base != 0 && return_address >= base ? return_address - base
                                             : static_cast<std::uint64_t>(-1);
}

}  // namespace

inline void hook(void *singleton) {
  NormalMode4Origin original = g_original_normal_mode4_origin.load(std::memory_order_acquire);
  if (original == nullptr) return;
  const std::uint32_t event = g_normal_mode4_origin_events.fetch_add(1, std::memory_order_relaxed) + 1;
  const std::uint64_t return_address = reinterpret_cast<std::uint64_t>(__builtin_return_address(0));
  const std::uint64_t rva = caller_rva(return_address);
  std::int32_t pending_before = -1;
  std::int32_t context_before = 0;
  std::int32_t replay_before = -1;
  const bool readable_before =
      singleton != nullptr && guard::readable_range(singleton, g_layout.singleton_span);
  if (readable_before && event <= 16) {
    const std::uint64_t address = reinterpret_cast<std::uint64_t>(singleton);
    (void)guard::read_at(address + g_layout.pending_field, &pending_before);
    std::uint64_t context = 0;
    if (guard::read_at(address + g_layout.context_field, &context)) {
      context_before = context != 0 ? 1 : 0;
    }
    if (g_layout.replay_attested) {
      std::uint64_t replay = 0;
      replay_before = guard::read_at(address + g_layout.replay_field, &replay) && replay != 0 ? 1 : 0;
    }
  }
  original(singleton);
  if (event <= 16) {
    std::int32_t pending_after = -1;
    std::uint64_t controller_after = 0;
    if (singleton != nullptr && guard::readable_range(singleton, g_layout.singleton_span)) {
      const std::uint64_t address = reinterpret_cast<std::uint64_t>(singleton);
      (void)guard::read_at(address + g_layout.pending_field, &pending_after);
      (void)guard::read_at(address + g_layout.controller_field, &controller_after);
    }
    CRPROBE_LOGI("normal-mode4-origin event=%u callerRva=0x%zx singleton=%p pendingBefore=%d "
                 "contextBefore=%d replayBefore=%d pendingAfter=%d controllerAfter=%p tid=%ld",
                 event, static_cast<std::size_t>(rva), singleton, pending_before, context_before,
                 replay_before, pending_after, reinterpret_cast<void *>(controller_after),
                 static_cast<long>(pthread_mach_thread_np(pthread_self())));
  }
}

inline bool configure(NormalMode4Origin original, ReplayManagerGetter replay_manager_getter,
                      std::uint64_t image_base, const Layout &layout, const char **reason) {
  if (reason != nullptr) *reason = "ok";
  if (original == nullptr) {
    if (reason != nullptr) *reason = "original-mode4-origin-null";
    return false;
  }
  (void)replay_manager_getter;  // the hook receives the singleton directly
  g_layout = layout;
  g_image_base.store(image_base, std::memory_order_release);
  g_replay_manager_getter.store(replay_manager_getter, std::memory_order_release);
  g_original_normal_mode4_origin.store(original, std::memory_order_release);
  return true;
}

inline NormalMode4Origin bound_original() {
  return g_original_normal_mode4_origin.load(std::memory_order_acquire);
}

}  // namespace probe_normal_mode4_origin_observer
