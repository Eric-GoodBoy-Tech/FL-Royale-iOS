#include "probe_battle_picker_bridge.h"

#include <cinttypes>
#include <cstring>
#include <dlfcn.h>
#include <limits>
#include <mutex>

#include "probe_host_delivery.h"
#include "probe_log.h"

namespace {

// All state is process-global, exactly like the Android translation unit
// (battle_picker_bridge.cpp:14-21). The mutex replaces the JVM's object monitor
// coverage: ready/cancel may arrive on a UI or policy-worker thread while the
// game thread is inside Request/Take.
std::mutex g_mutex;
crprobe::battlepicker::BattlePickerHost g_host;
std::uint64_t g_next_request_id = 0;
std::uint64_t g_active_request_id = 0;
bool g_ready_queued = false;
crprobe::battlepicker::ReadyBattleRequest g_ready;

// Client-provided presentation half (Android: the BattlePickerRouter Java
// class). Resolved lazily: the client image can be loaded after this dylib.
constexpr const char *kAbiRequestSymbol = "crprobe_battle_picker_request";
constexpr const char *kAbiSelectSymbol = "crprobe_battle_picker_select";
using AbiRequestFn = bool (*)(std::uint64_t request_id);
using AbiSelectFn = bool (*)(std::uint64_t request_id, const char *ai_id);

bool AbiHostRequest(void *, std::uint64_t request_id) {
  // BattlePickerRouter.requestFromNative(long) / CallStaticBooleanMethod
  // (battle_picker_bridge.cpp:102). A missing symbol is the iOS form of
  // FindClass failing: the bridge stays disabled and the click is declined.
  const auto request = reinterpret_cast<AbiRequestFn>(
      dlsym(RTLD_DEFAULT, kAbiRequestSymbol));
  if (request == nullptr) return false;
  return request(request_id);
}

bool AbiHostSelect(void *, std::uint64_t request_id, const char *ai_id) {
  // The product face's own selection replaces the modal picker (the same
  // BattlePickerRouter.finishReady hand-off: preload, then nativeOnBattleReady
  // or nativeOnBattleCancelled).  A missing symbol leaves only the click
  // presentation route, so a face that cannot select declines here.
  const auto select = reinterpret_cast<AbiSelectFn>(
      dlsym(RTLD_DEFAULT, kAbiSelectSymbol));
  if (select == nullptr || ai_id == nullptr) return false;
  return select(request_id, ai_id);
}

}  // namespace

namespace crprobe {
namespace battlepicker {

bool ValidAiId(const char *id) {
  // The five Android catalog IDs and the locally installed yes-delay policy.
  return id != nullptr &&
         (std::strcmp(id, "general") == 0 || std::strcmp(id, "il") == 0 ||
          std::strcmp(id, "active_il") == 0 ||
          std::strcmp(id, "hog26_proactive") == 0 ||
          std::strcmp(id, "hog26_measured") == 0 ||
          std::strcmp(id, "everlight") == 0);
}

bool InitBattlePickerBridge(const BattlePickerHost *host) {
  // battle_picker_bridge.cpp:42-68: null inputs -> false; an installed route
  // answers true only for the same route and never gets replaced.
  if (host == nullptr || host->request == nullptr) return false;
  std::lock_guard<std::mutex> guard(g_mutex);
  if (g_host.request != nullptr) {
    return g_host.request == host->request && g_host.context == host->context &&
           g_host.select == host->select;
  }
  g_host = *host;
  CRPROBE_LOGI("Battle picker host route ready");
  return true;
}
bool InstallBattlePickerAbiHost() {
  // Android: JNI_OnLoad -> InitBattlePickerBridge(vm, env) (cr_replay_probe.cpp
  // :9422). The route is installed once at process start; the client symbol is
  // resolved per request so a host loaded later still works.
  const BattlePickerHost host{nullptr, &AbiHostRequest, &AbiHostSelect};
  return InitBattlePickerBridge(&host);
}

bool BattlePickerHostInstalled() {
  BattlePickerHost host;
  {
    std::lock_guard<std::mutex> guard(g_mutex);
    host = g_host;
  }
  if (host.request == nullptr) return false;
  if (host.request != &AbiHostRequest) return true;
  // The ABI route resolves the presentation symbol lazily, so the route is
  // only live when that symbol is loadable (Android: g_router_class !=
  // nullptr).  EXACT LIMITATION (F4): the product dylib also links
  // probe_battle_picker_host.mm, which defines this symbol in the same image;
  // dlsym therefore always succeeds in the product build.  This predicate
  // proves route + built-in host installation, not an external client caller.
  // The bridge-only absent-host test is the only build where it returns false.
  return dlsym(RTLD_DEFAULT, kAbiRequestSymbol) != nullptr;
}

void ShutdownBattlePickerBridge() {
  std::lock_guard<std::mutex> guard(g_mutex);
  g_host = BattlePickerHost{};
  g_active_request_id = 0;
  g_ready_queued = false;
  g_ready = ReadyBattleRequest{};
}

namespace {

enum class PickerCarrier { kClick, kSelect };

// battle_picker_bridge.cpp:70-113 -- ONE body for both carriers. Android has a
// single entry: the click observer calls RequestBattlePickerFromGameThread(),
// which allocates the id and calls BattlePickerRouter.requestFromNative. The
// port has a second carrier because the product face already owns the AI
// selection; it differs only in the host callback it invokes. The one-request
// guard, the id allocation, the rollback on decline and the return contract
// are the original body and are shared here, never copied.
bool RequestBattlePicker(PickerCarrier carrier, const char *ai_id) {
  BattlePickerHost host;
  std::uint64_t request_id = 0;
  {
    std::lock_guard<std::mutex> guard(g_mutex);
    // battle_picker_bridge.cpp:77-78: an active request or a queued ready
    // record already owns the click; the caller may skip the network handler.
    if (g_ready_queued || g_active_request_id != 0) return true;
    // battle_picker_bridge.cpp:79: the route must be installed. Android reads
    // g_vm/g_router_class/g_request_method; the port reads the installed host
    // callback of this carrier.
    if ((carrier == PickerCarrier::kClick) ? (g_host.request == nullptr)
                                          : (g_host.select == nullptr)) {
      return false;
    }
    if (g_next_request_id ==
        static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
      return false;
    }
    request_id = ++g_next_request_id;
    g_active_request_id = request_id;
    host = g_host;
  }

  // The host is called without the lock, like CallStaticBooleanMethod at
  // battle_picker_bridge.cpp:102: a slow UI dispatch or preload must not block
  // ready/cancel delivery.
  bool accepted = false;
  try {
    accepted = (carrier == PickerCarrier::kClick)
                   ? host.request(host.context, request_id)
                   : host.select(host.context, request_id, ai_id);
  } catch (...) {
    // Java's RuntimeException branch (BattlePickerRouter.java:56-59) reverts
    // the pending request; a throwing host is treated identically.
    accepted = false;
  }
  if (!accepted) {
    std::lock_guard<std::mutex> guard(g_mutex);
    if (g_active_request_id == request_id) g_active_request_id = 0;
    if (carrier == PickerCarrier::kClick) {
      CRPROBE_LOGE("Picker host declined request=%" PRIu64, request_id);
    } else {
    CRPROBE_LOGE("Picker selection declined request=%" PRIu64 " id=%s", request_id, ai_id);
    }
    return false;
  }
  if (carrier == PickerCarrier::kClick) {
    CRPROBE_LOGI("Picker accepted request=%" PRIu64, request_id);
  } else {
    CRPROBE_LOGI("Picker selection accepted request=%" PRIu64 " id=%s", request_id, ai_id);
  }
  return true;
}

}  // namespace

bool RequestBattlePickerFromGameThread() {
  return RequestBattlePicker(PickerCarrier::kClick, nullptr);
}

bool RequestBattlePickerSelection(const char *ai_id) {
  // The product face owns the AI selection (the shell's AI page). The request
  // id still comes from this bridge and the model preload still runs through
  // the host, so the ready mailbox, the active-request token and the model
  // generation are the original picker's, not a fabricated request. The id
  // check is the iOS form of "the picker cannot present a non-catalog
  // selection" (Android validates the same five ids in the ready callback).
  if (!ValidAiId(ai_id)) return false;
  return RequestBattlePicker(PickerCarrier::kSelect, ai_id);
}

bool TakeReadyBattleRequest(ReadyBattleRequest *out) {
  if (out == nullptr) return false;
  std::lock_guard<std::mutex> guard(g_mutex);
  if (!g_ready_queued) return false;
  *out = g_ready;
  g_ready = ReadyBattleRequest{};
  g_ready_queued = false;
  return true;
}

void ForgetBattlePickerRequest() {
  bool dropped = false;
  {
    std::lock_guard<std::mutex> guard(g_mutex);
    // battle_picker_bridge.cpp:125-130 clears the active id and the queued
    // ready together. A queued ready is a start attempt the pump has not
    // consumed yet, so it is a dropped attempt exactly like an active request.
    dropped = g_active_request_id != 0 || g_ready_queued;
    g_active_request_id = 0;
    g_ready_queued = false;
    g_ready = ReadyBattleRequest{};
  }
  // The original forget is a bare state store (Home rebuild / generation
  // change). A product face that initiated the attempt still needs the same
  // terminal state; project it once on the existing ordered channel. Without
  // it a queued ready dropped by the Home rebuild would leave the face
  // waiting forever. Re-entry is admitted once the host half has released the
  // preload it started (bounded by 120 s), like Java's pendingRequest, which
  // only finishReady/cancel clear -- not this native forget.
  // The battle-start generation change only reaches here after the ready was
  // consumed (active id and ready both clear), so it is not a new cancel.
  if (dropped) ::crprobe_deliver_battle_start_cancelled();
}

void OnNativeBattleReady(std::uint64_t request_id, const char *ai_id,
                         std::int64_t model_generation) {
  // battle_picker_bridge.cpp:137-156. Order matters: id/generation/string
  // checks first, then the predicate, then the tokenised mailbox write. A
  // mismatch leaves the active request untouched, exactly like Android.
  if (request_id == 0 || ai_id == nullptr || model_generation <= 0) return;
  if (!ValidAiId(ai_id)) return;
  std::lock_guard<std::mutex> guard(g_mutex);
  if (g_active_request_id == request_id && !g_ready_queued) {
    g_ready.request_id = request_id;
    g_ready.model_generation = model_generation;
    std::strncpy(g_ready.ai_id, ai_id, sizeof(g_ready.ai_id) - 1);
    g_ready_queued = true;
    g_active_request_id = 0;
    CRPROBE_LOGI("AI ready request=%" PRIu64 " generation=%" PRId64 " id=%s",
                 g_ready.request_id, g_ready.model_generation, g_ready.ai_id);
  }
}

void OnNativeBattleCancelled(std::uint64_t request_id) {
  // battle_picker_bridge.cpp:161-169: only the active request can be
  // cancelled.  When it is, this start attempt ends without a ready.  The
  // product face owns the presentation, so it must be told on the same
  // ordered host channel the failed start uses (the Android picker's Toast /
  // dialog close is its UI-thread projection).
  if (request_id == 0) return;
  bool cancelled = false;
  {
    std::lock_guard<std::mutex> guard(g_mutex);
    if (g_active_request_id == request_id) {
      g_active_request_id = 0;
      cancelled = true;
      CRPROBE_LOGI("Picker cancelled request=%" PRIu64, request_id);
    }
  }
  if (!cancelled) return;
  // The product face owns the presentation, so it learns the terminal state
  // on the same ordered host channel the failed start uses.  The probe owns
  // that queue; a harness without it resolves nothing and stays silent.
  ::crprobe_deliver_battle_start_cancelled();
}

}  // namespace battlepicker
}  // namespace crprobe

__attribute__((visibility("default")))
extern "C" void crprobe_battle_picker_native_on_ready(std::uint64_t request_id,
                                                      const char *ai_id,
                                                      std::int64_t model_generation) {
  ::crprobe::battlepicker::OnNativeBattleReady(request_id, ai_id, model_generation);
}

__attribute__((visibility("default")))
extern "C" void crprobe_battle_picker_native_on_cancelled(std::uint64_t request_id) {
  ::crprobe::battlepicker::OnNativeBattleCancelled(request_id);
}
