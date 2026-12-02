// iOS port of normal_26349_transition_observer.inc (CU-000296).
//
// Samples the replay singleton before the original transition, calls it exactly
// once, then samples after and logs the bounded metadata. Always forwards.

#include "probe_normal_26349_transition_observer.h"

#include <atomic>

#include <pthread.h>

#include "probe_log.h"
#include "probe_offline_login_pointer_guard.h"

namespace probe_normal_26349_transition_observer {

namespace guard = probe_offline_login_pointer_guard;

inline std::atomic<Normal26349Transition> g_original_normal_26349_transition{nullptr};
inline std::atomic<ReplayManagerGetter> g_replay_manager_getter{nullptr};
inline std::atomic<std::uint64_t> g_image_base{0};
inline std::atomic<std::uint32_t> g_normal_26349_transition_events{0};
inline SingletonLayout g_singleton_layout{};
inline ControllerLayout g_controller_layout{};

namespace {

inline std::uint64_t caller_rva(std::uint64_t return_address) {
  const std::uint64_t base = g_image_base.load(std::memory_order_acquire);
  return base != 0 && return_address >= base ? return_address - base
                                             : static_cast<std::uint64_t>(-1);
}

inline void *read_manager_getter() {
  ReplayManagerGetter getter = g_replay_manager_getter.load(std::memory_order_acquire);
  if (getter != nullptr) return getter();
  // Fallback to the located storage slot (kLiveSingletonGlobalOffset 0x15C08C0)
  // through the guarded one-hop reader when no getter was published.
  const std::uint64_t base = g_image_base.load(std::memory_order_acquire);
  if (base == 0) return nullptr;
  return guard::read_storage_object(base, guard::kLiveSingletonStorageRva);
}

}  // namespace

inline void hook(void *owner, void *message) {
  Normal26349Transition original = g_original_normal_26349_transition.load(std::memory_order_acquire);
  if (original == nullptr) return;
  const std::uint32_t event =
      g_normal_26349_transition_events.fetch_add(1, std::memory_order_relaxed) + 1;
  const std::uint64_t return_address =
      reinterpret_cast<std::uint64_t>(__builtin_return_address(0));
  const std::uint64_t rva = caller_rva(return_address);
  void *const singleton_before = read_manager_getter();
  const bool readable_before =
      singleton_before != nullptr && guard::readable_range(singleton_before, g_singleton_layout.singleton_span);
  std::int32_t mode_before = -1;
  std::int32_t pending_before = -1;
  if (readable_before && event <= 16) {
    const std::uint64_t singleton = reinterpret_cast<std::uint64_t>(singleton_before);
    (void)guard::read_at(singleton + g_singleton_layout.mode_field, &mode_before);
    (void)guard::read_at(singleton + g_singleton_layout.pending_field, &pending_before);
  }
  original(owner, message);
  if (event <= 16) {
    void *const singleton_after = read_manager_getter();
    const bool readable_after =
        singleton_after != nullptr && guard::readable_range(singleton_after, g_singleton_layout.singleton_span);
    std::uint64_t controller = 0;
    std::int32_t mode_after = -1;
    if (readable_after) {
      const std::uint64_t singleton = reinterpret_cast<std::uint64_t>(singleton_after);
      (void)guard::read_at(singleton + g_singleton_layout.mode_field, &mode_after);
      (void)guard::read_at(singleton + g_singleton_layout.controller_field, &controller);
    }
    const bool controller_readable =
        controller != 0 &&
        guard::readable_range(reinterpret_cast<const void *>(controller), g_controller_layout.controller_span);
    std::int32_t subtype = -1;
    std::uint64_t manager = 0;
    if (controller_readable) {
      if (g_controller_layout.subtype_attested) {
        (void)guard::read_at(controller + g_controller_layout.subtype_field, &subtype);
      }
      (void)guard::read_at(controller + g_controller_layout.manager_field, &manager);
    }
    CRPROBE_LOGI("normal-26349-transition event=%u callerRva=0x%zx owner=%p message=%p "
                 "singletonBefore=%p modeBefore=%d pendingBefore=%d singletonAfter=%p "
                 "modeAfter=%d controller=%p controllerSubtype=%d battleManager=%p tid=%ld",
                 event, static_cast<std::size_t>(rva), owner, message, singleton_before, mode_before,
                 pending_before, singleton_after, mode_after, reinterpret_cast<void *>(controller),
                 subtype, reinterpret_cast<void *>(manager),
                 static_cast<long>(pthread_mach_thread_np(pthread_self())));
  }
}

inline bool configure(Normal26349Transition original, ReplayManagerGetter replay_manager_getter,
                      std::uint64_t image_base, const SingletonLayout &singleton_layout,
                      const ControllerLayout &controller_layout, const char **reason) {
  if (reason != nullptr) *reason = "ok";
  if (original == nullptr) {
    if (reason != nullptr) *reason = "original-transition-null";
    return false;
  }
  if (replay_manager_getter == nullptr && image_base == 0) {
    // Neither a getter nor the located storage slot: the hook could never
    // resolve the singleton, so refuse the binding instead of logging blanks.
    if (reason != nullptr) *reason = "no-singleton-source";
    return false;
  }
  if (replay_manager_getter == nullptr && reason != nullptr) {
    *reason = "ok-storage-fallback";
  }
  g_singleton_layout = singleton_layout;
  g_controller_layout = controller_layout;
  g_image_base.store(image_base, std::memory_order_release);
  g_replay_manager_getter.store(replay_manager_getter, std::memory_order_release);
  g_original_normal_26349_transition.store(original, std::memory_order_release);
  return true;
}

inline Normal26349Transition bound_original() {
  return g_original_normal_26349_transition.load(std::memory_order_acquire);
}

}  // namespace probe_normal_26349_transition_observer
