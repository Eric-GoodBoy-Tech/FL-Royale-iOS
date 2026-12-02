// iOS port of offline_login_synthetic_probe.inc (CU-000306..312).
//
// Parser-only experiment. Nothing here dispatches, and every engine entry is an
// injected Anchors value: while one is missing the call is refused and logged,
// never replaced by an invented address.

#include "probe_offline_login_synthetic_probe.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <unistd.h>

#include "probe_log.h"
#include "probe_offline_login_pointer_guard.h"

namespace offline_login_synthetic_probe {

namespace guard = probe_offline_login_pointer_guard;

namespace {

inline std::atomic<bool> g_parse_attempted{false};
inline std::atomic<std::uint32_t> g_pending_event_calls{0};
inline std::atomic<std::uint32_t> g_frame_checks{0};
inline std::atomic<std::int32_t> g_last_sampled_login_state{-1000000};
inline std::atomic<std::uint32_t> g_state_events{0};

inline std::uintptr_t relative_to(const Anchors &anchors, std::uintptr_t address) {
  return anchors.base != 0 && address >= anchors.base ? address - anchors.base : 0;
}

inline std::int32_t marker_state(const char *marker_path, int *marker_errno) {
  if (marker_errno != nullptr) *marker_errno = 0;
  if (marker_path == nullptr || *marker_path == '\0') {
    if (marker_errno != nullptr) *marker_errno = ENOENT;
    return -1;
  }
  errno = 0;
  const int result = access(marker_path, F_OK);
  if (marker_errno != nullptr) *marker_errno = result == 0 ? 0 : errno;
  return result;
}

// Android :87-100 / :78-97: root -> connection -> state, plus the indexed
// 0x20-byte slot readability fact. Unlocated root keeps every value at -1/false.
inline std::int32_t login_root_state(const LoginRootSource &root, std::int32_t *index,
                                     bool *slot_readable) {
  if (index != nullptr) *index = -1;
  if (slot_readable != nullptr) *slot_readable = false;
  if (root.root_storage_address == 0) return -1;
  if (!guard::readable_range(reinterpret_cast<const void *>(root.root_storage_address),
                             sizeof(std::uint64_t))) {
    return -1;
  }
  std::uint64_t holder = 0;
  if (!guard::read_at(root.root_storage_address, &holder) || holder == 0) return -1;
  if (!guard::readable_range(reinterpret_cast<const void *>(holder), sizeof(std::uint64_t))) return -1;
  std::uint64_t connection = 0;
  if (!guard::read_at(holder, &connection) || connection == 0) return -1;
  if (!guard::readable_range(reinterpret_cast<const void *>(connection), 0x70)) return -1;
  std::int32_t state = -1;
  std::int32_t connection_index = -1;
  std::uint64_t begin = 0;
  std::uint64_t end = 0;
  if (!guard::read_at(connection + 8, &state)) return -1;
  if (!guard::read_at(connection + 0x58, &connection_index) ||
      !guard::read_at(connection + 0x60, &begin) || !guard::read_at(connection + 0x68, &end)) {
    return state;
  }
  if (index != nullptr) *index = connection_index;
  if (begin != 0 && end >= begin && end - begin <= 0x400 && (end - begin) % 0x20 == 0 &&
      connection_index >= 0 &&
      static_cast<std::uint64_t>(connection_index) < (end - begin) / 0x20) {
    const std::uint64_t slot = begin + static_cast<std::uint64_t>(connection_index) * 0x20;
    if (slot_readable != nullptr) *slot_readable = guard::readable_range(
        reinterpret_cast<const void *>(slot), 0x20);
  }
  return state;
}

}  // namespace

inline const char *first_missing_anchor(const Anchors &anchors) {
  if (anchors.base == 0) return "base";
  if (anchors.allocate == nullptr) return "allocate";
  if (anchors.message_constructor == 0) return "messageConstructor";
  if (anchors.message_vtable == 0) return "messageVtable";
  if (anchors.message_decoder == 0) return "messageDecoder";
  if (anchors.message_deleting_destructor == 0) return "messageDeletingDestructor";
  if (anchors.message_id_getter == 0) return "messageIdGetter";
  if (anchors.byte_stream_assign == 0) return "byteStreamAssign";
  if (anchors.array_new == 0) return "arrayNew";
  if (anchors.free_object == 0) return "freeObject";
  if (anchors.destroy_string == 0) return "destroyString";
  return nullptr;
}

inline const char *marker_path_from_environment() {
  const char *const value = std::getenv("CRPROBE_OFFLINE_LOGIN_PARSE_ONCE_FLAG");
  return value != nullptr && *value != '\0' ? value : nullptr;
}

inline void make_empty_20963_body(std::uint8_t (&body)[kSyntheticBodyBytes]) {
  std::memset(body, 0, sizeof(body));
}

inline std::uint32_t release_unmoved_prefix_fields(void *message, const Anchors &anchors) {
  if (message == nullptr || anchors.free_object == 0 || anchors.destroy_string == 0) return 0;
  using ObjectMethod = void (*)(void *);
  auto free_object = reinterpret_cast<ObjectMethod>(anchors.free_object);
  auto destroy_string = reinterpret_cast<ObjectMethod>(anchors.destroy_string);
  constexpr std::size_t kIdentifierOffsets[] = {0x90, 0x98};
  constexpr std::size_t kStringOffsets[] = {0xa0, 0xa8, 0xb0, 0xd0, 0xb8, 0xf0, 0xf8};
  const std::uint64_t base = reinterpret_cast<std::uint64_t>(message);
  std::uint32_t released = 0;
  for (std::size_t offset : kIdentifierOffsets) {
    std::uint64_t value = 0;
    if (!guard::read_at(base + offset, &value)) continue;
    if (!guard::readable_range(reinterpret_cast<const void *>(value), 8)) continue;
    if (!guard::readable_range(reinterpret_cast<const void *>(base + offset), sizeof(std::uint64_t))) continue;
    const std::uint64_t cleared = 0;
    std::memcpy(reinterpret_cast<void *>(base + offset), &cleared, sizeof(cleared));
    free_object(reinterpret_cast<void *>(value));
    ++released;
  }
  for (std::size_t offset : kStringOffsets) {
    std::uint64_t value = 0;
    if (!guard::read_at(base + offset, &value)) continue;
    if (!guard::readable_range(reinterpret_cast<const void *>(value), 0x10)) continue;
    if (!guard::readable_range(reinterpret_cast<const void *>(base + offset), sizeof(std::uint64_t))) continue;
    const std::uint64_t cleared = 0;
    std::memcpy(reinterpret_cast<void *>(base + offset), &cleared, sizeof(cleared));
    destroy_string(reinterpret_cast<void *>(value));
    free_object(reinterpret_cast<void *>(value));
    ++released;
  }
  return released;
}

inline std::int32_t read_app_login_state(const LoginRootSource &root) {
  // Android :138-151 reads only root -> connection -> +8 (connection span 0x10).
  if (root.root_storage_address == 0) return -1;
  std::uint64_t holder = 0;
  if (!guard::read_at(root.root_storage_address, &holder) || holder == 0) return -1;
  if (!guard::readable_range(reinterpret_cast<const void *>(holder), sizeof(std::uint64_t))) return -1;
  std::uint64_t connection = 0;
  if (!guard::read_at(holder, &connection) || connection == 0) return -1;
  if (!guard::readable_range(reinterpret_cast<const void *>(connection), 0x10)) return -1;
  std::int32_t state = -1;
  (void)guard::read_at(connection + 8, &state);
  return state;
}

inline void log_offline_home_gate_preflight(const LoginRootSource &root) {
  std::int32_t connection_state = -1;
  std::int32_t connection_index = -1;
  bool connection_slot_readable = false;
  connection_state = login_root_state(root, &connection_index, &connection_slot_readable);
  CRPROBE_LOGI("offline-login parse-only preflight state=%d index=%d indexedSlotReadable=%d "
               "gameAppContext=%d globalAReady=%d globalBReady=%d globalBChildPresent=%d "
               "textChildReady=%d loginFlagZero=%d dispatchOwnerReadable=%d rootAttested=%d",
               connection_state, connection_index, connection_slot_readable ? 1 : 0,
               /*gameAppContext=*/-1, /*globalAReady=*/-1, /*globalBReady=*/-1,
               /*globalBChildPresent=*/-1, /*textChildReady=*/-1, /*loginFlagZero=*/-1,
               /*dispatchOwnerReadable=*/-1, root.root_storage_address != 0 ? 1 : 0);
}

inline void parse_once(const Anchors &anchors, const LoginRootSource &root) {
  const char *const missing = first_missing_anchor(anchors);
  if (missing != nullptr) {
    CRPROBE_LOGE("offline-login parse-only skipped: missing anchor %s (no engine entry is called)",
                 missing);
    return;
  }
  log_offline_home_gate_preflight(root);

  using MessageConstructor = void (*)(void *);
  using ByteStreamAssign = void (*)(void *, void *, std::int32_t);
  using MessageMethod = void (*)(void *);
  using ArrayNew = void *(*)(std::size_t);

  const std::uint64_t expected_vtable = anchors.message_vtable;
  if (!guard::readable_range(reinterpret_cast<const void *>(expected_vtable), 0x30)) {
    CRPROBE_LOGE("offline-login parse-only skipped: vtable unavailable");
    return;
  }
  std::uint64_t decode = 0;
  std::uint64_t destroy = 0;
  std::uint64_t id_getter = 0;
  (void)guard::read_at(expected_vtable + 0x18, &decode);
  (void)guard::read_at(expected_vtable + 8, &destroy);
  (void)guard::read_at(expected_vtable + 0x28, &id_getter);
  if (decode != anchors.message_decoder ||
      destroy != anchors.message_deleting_destructor ||
      id_getter != anchors.message_id_getter) {
    CRPROBE_LOGE("offline-login parse-only skipped: vtable method mismatch decodeRva=0x%zx "
                 "destroyRva=0x%zx idGetterRva=0x%zx",
                 static_cast<std::size_t>(relative_to(anchors, decode)),
                 static_cast<std::size_t>(relative_to(anchors, destroy)),
                 static_cast<std::size_t>(relative_to(anchors, id_getter)));
    return;
  }
  auto constructor = reinterpret_cast<MessageConstructor>(anchors.message_constructor);
  auto assign = reinterpret_cast<ByteStreamAssign>(anchors.byte_stream_assign);
  auto new_array = reinterpret_cast<ArrayNew>(anchors.array_new);
  void *const message = anchors.allocate(anchors.message_allocation_bytes);
  if (message == nullptr) {
    CRPROBE_LOGE("offline-login parse-only skipped: message allocation failed");
    return;
  }
  constructor(message);

  std::uint8_t body[kSyntheticBodyBytes] = {};
  make_empty_20963_body(body);
  // ByteStream and its base destructor use operator new[] / delete[] for this
  // owned buffer; do not allocate it with the message's scalar operator new.
  void *const owned_body = new_array(sizeof(body));
  if (owned_body == nullptr) {
    CRPROBE_LOGE("offline-login parse-only skipped: body allocation failed");
    reinterpret_cast<MessageMethod>(destroy)(message);
    return;
  }
  std::memcpy(owned_body, body, sizeof(body));

  // The constructor initializes message+0x88 (Android :208-211). Keep that
  // default for parser-only testing; the online wire version is unobserved.
  std::int32_t version = 0;
  (void)guard::read_at(reinterpret_cast<std::uint64_t>(message) + 0x88, &version);
  const std::uint64_t message_base = reinterpret_cast<std::uint64_t>(message);
  assign(reinterpret_cast<void *>(message_base + 8), owned_body,
         static_cast<std::int32_t>(sizeof(body)));
  reinterpret_cast<MessageMethod>(anchors.message_decoder)(message);
  std::int32_t consumed = 0;
  std::int32_t length = 0;
  (void)guard::read_at(message_base + 8 + 0x14, &consumed);
  (void)guard::read_at(message_base + 8 + 0x18, &length);
  std::uint64_t identity_a = 0;
  std::uint64_t identity_b = 0;
  (void)guard::read_at(message_base + 0x90, &identity_a);
  (void)guard::read_at(message_base + 0x98, &identity_b);
  const bool identities_allocated = identity_a != 0 && identity_b != 0;
  CRPROBE_LOGI("offline-login parse-only id=20963 version=%d consumed=%d length=%d "
               "identitiesAllocated=%d noDispatch=1",
               version, consumed, length, identities_allocated ? 1 : 0);
  const std::uint32_t released = release_unmoved_prefix_fields(message, anchors);
  CRPROBE_LOGI("offline-login parse-only prefix allocations released=%u "
               "stream-owned-body-released-by-destructor=1",
               released);
  reinterpret_cast<MessageMethod>(anchors.message_deleting_destructor)(message);
}

inline void offline_login_synthetic_parse_once_on_error(std::int32_t event, const char *marker_path,
                                                        const Anchors &anchors,
                                                        const LoginRootSource &root) {
  const std::uint32_t call = g_pending_event_calls.fetch_add(1, std::memory_order_relaxed) + 1;
  int marker_errno = 0;
  const std::int32_t marker_result = marker_state(marker_path, &marker_errno);
  if (call <= 8) {
    CRPROBE_LOGI("offline-login pending-event call=%u event=%d markerVisible=%d markerErrno=%d",
                 call, event, marker_result == 0 ? 1 : 0, marker_errno);
  }
  if (event != 2 && event != 3) return;
  if (marker_result != 0 || g_parse_attempted.exchange(true, std::memory_order_acq_rel)) return;
  parse_once(anchors, root);
}

inline void offline_login_synthetic_parse_once_on_frame(const char *marker_path,
                                                        const Anchors &anchors,
                                                        const LoginRootSource &root) {
  if (first_missing_anchor(anchors) != nullptr) return;
  const std::uint32_t check = g_frame_checks.fetch_add(1, std::memory_order_relaxed) + 1;
  if (check > 1800) return;
  int marker_errno = 0;
  const std::int32_t marker_result = marker_state(marker_path, &marker_errno);
  if (check <= 3) {
    CRPROBE_LOGI("offline-login frame-check=%u markerVisible=%d markerErrno=%d", check,
                 marker_result == 0 ? 1 : 0, marker_errno);
  }
  if (marker_result != 0) return;
  const std::int32_t state = read_app_login_state(root);
  const std::int32_t previous =
      g_last_sampled_login_state.exchange(state, std::memory_order_acq_rel);
  if ((state != previous || check % 120 == 0) &&
      g_state_events.fetch_add(1, std::memory_order_relaxed) < 24) {
    CRPROBE_LOGI("offline-login state-timeline frame=%u appLoginState=%d changed=%d", check, state,
                 state == previous ? 0 : 1);
    if ((state == 1 || state == 3) && previous != state) log_offline_home_gate_preflight(root);
  }
  if (check > 600 || g_parse_attempted.exchange(true, std::memory_order_acq_rel)) return;
  parse_once(anchors, root);
}

}  // namespace offline_login_synthetic_probe
