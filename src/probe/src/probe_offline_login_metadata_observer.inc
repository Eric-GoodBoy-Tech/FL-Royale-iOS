// iOS port of offline_login_metadata_observer.inc (CU-000299..302).
//
// Include this file next to the inbound-dispatch observation point. It installs
// nothing: the caller must already have decided the message is 20963, must call
// observe() BEFORE dispatching it, and may then call log_post_dispatch() once
// the stock dispatcher returned. Nothing here reads the message after dispatch.
//
// Evidence gate: MessageLayout::attested is false until the iOS 20963 class
// layout is pinned. The read sequence below is the exact Android sequence; while
// the gate is false observe() refuses to interpret the object and says so
// instead of reading unattested offsets.

#include "probe_offline_login_metadata_observer.h"

#include <atomic>
#include <cstdio>

#include "probe_log.h"
#include "probe_offline_login_pointer_guard.h"

namespace offline_login_metadata_observer {

namespace {

namespace guard = probe_offline_login_pointer_guard;

inline bool is_short_string_field(const MessageLayout &layout, std::size_t field_offset) {
  for (std::size_t index = 0; index < 2; ++index) {
    if (layout.short_string_fields[index] == field_offset) return true;
  }
  return false;
}

// Android observer :87-108: normal-start root -> connection -> state plus the
// indexed 0x20-byte slot check. root_storage_address is the located storage
// address; 0 means unlocated and both outputs stay -1.
inline std::int32_t read_login_state(const LoginStateSource &source, std::int32_t *indexed_slot) {
  if (indexed_slot != nullptr) *indexed_slot = -1;
  if (source.root_storage_address == 0) return -1;
  const std::uint64_t root_slot = source.root_storage_address;
  if (!guard::readable_range(reinterpret_cast<const void *>(root_slot), sizeof(std::uint64_t))) {
    return -1;
  }
  std::uint64_t root = 0;
  if (!guard::read_at(root_slot, &root) || root == 0) return -1;
  if (!guard::readable_range(reinterpret_cast<const void *>(root), sizeof(std::uint64_t))) return -1;
  std::uint64_t connection = 0;
  if (!guard::read_at(root, &connection) || connection == 0) return -1;
  if (!guard::readable_range(reinterpret_cast<const void *>(connection), source.connection_span)) {
    return -1;
  }
  std::int32_t state = -1;
  if (!guard::read_at(connection + source.connection_state_field, &state)) return -1;
  std::int32_t index = -1;
  std::uint64_t begin = 0;
  std::uint64_t end = 0;
  if (!guard::read_at(connection + source.connection_slot_index_field, &index) ||
      !guard::read_at(connection + source.connection_slot_begin_field, &begin) ||
      !guard::read_at(connection + source.connection_slot_end_field, &end)) {
    return state;
  }
  if (indexed_slot == nullptr) return state;
  if (begin != 0 && end >= begin && end - begin <= source.slot_vector_limit &&
      (end - begin) % source.slot_stride == 0 && index >= 0 &&
      static_cast<std::uint64_t>(index) < (end - begin) / source.slot_stride) {
    const std::uint64_t slot = begin + static_cast<std::uint64_t>(index) * source.slot_stride;
    *indexed_slot = guard::readable_range(reinterpret_cast<const void *>(slot), source.slot_stride) ? 1 : 0;
  }
  return state;
}

inline void *read_game_app(const LoginEventSource &events) {
  if (events.base == 0 || !events.getter_attested) return nullptr;
  using GameAppGetter = void *(*)(void);
  auto getter = reinterpret_cast<GameAppGetter>(events.base + events.getter_offset);
  return getter();
}

inline std::int32_t game_app_context(const LoginEventSource &events) {
  if (!events.game_app_context_attested) return -1;
  void *const app = read_game_app(events);
  if (!guard::readable_range(app, events.game_app_context_span)) return -1;
  std::uint64_t child = 0;
  if (!guard::read_at(reinterpret_cast<std::uint64_t>(app) + events.game_app_context_field, &child)) {
    return -1;
  }
  return guard::tri_state_presence(reinterpret_cast<const void *>(child));
}

}  // namespace

inline std::atomic<std::uint32_t> g_events{0};

inline std::int32_t string_length(void *message, std::size_t field_offset,
                                  const MessageLayout &layout) {
  if (message == nullptr || !layout.attested) return -1;
  const std::uint64_t base = reinterpret_cast<std::uint64_t>(message);
  std::uint64_t value = 0;
  if (!guard::read_at(base + field_offset, &value)) return -1;
  if (value == 0) return -1;
  if (!guard::readable_range(reinterpret_cast<const void *>(value), 8)) return -2;
  std::int32_t length = 0;
  if (!guard::read_at(value + 4, &length)) return -2;
  const std::int32_t maximum = is_short_string_field(layout, field_offset)
                                   ? static_cast<std::int32_t>(layout.short_string_limit)
                                   : static_cast<std::int32_t>(layout.long_string_limit);
  return length >= 0 && length <= maximum ? length : -3;
}

inline std::int32_t array_count(void *message, std::size_t field_offset,
                                const MessageLayout &layout) {
  if (message == nullptr || !layout.attested) return -1;
  const std::uint64_t base = reinterpret_cast<std::uint64_t>(message);
  std::uint64_t value = 0;
  if (!guard::read_at(base + field_offset, &value)) return -1;
  if (value == 0) return -1;
  if (!guard::readable_range(reinterpret_cast<const void *>(value), 0x10)) return -2;
  std::int32_t count = 0;
  if (!guard::read_at(value + 0xc, &count)) return -2;
  return count >= 0 && count <= static_cast<std::int32_t>(layout.array_count_limit) ? count : -3;
}

inline std::int32_t tri_state_presence(const void *pointer, std::size_t bytes) {
  return guard::tri_state_presence(pointer, bytes);
}

inline PendingEventSnapshot read_pending_event(const LoginEventSource &events) {
  PendingEventSnapshot snapshot;
  void *const app = read_game_app(events);
  if (app == nullptr) return snapshot;
  const std::uint64_t address = reinterpret_cast<std::uint64_t>(app);
  std::uint32_t event = 0;
  std::uint32_t argument = 0;
  std::uint16_t flags = 0;
  if (!guard::read_at(address + events.event_field, &event)) return snapshot;
  if (!guard::read_at(address + events.argument_field, &argument)) return snapshot;
  (void)guard::read_at(address + events.flags_field, &flags);
  snapshot.read = true;
  snapshot.event = static_cast<std::int32_t>(event);
  snapshot.argument = static_cast<std::int32_t>(argument);
  snapshot.flags = flags;
  snapshot.login_failure_event_8 = snapshot.event == 8;
  return snapshot;
}

inline LoginObservation observe(void *message, const MessageLayout &layout,
                                const LoginStateSource &state,
                                const LoginEventSource &events) {
  const std::uint32_t event = g_events.fetch_add(1, std::memory_order_relaxed) + 1;
  LoginObservation observation;
  observation.event = event;
  if (event > 4) return observation;
  observation.pending_before = read_pending_event(events);
  const std::uint64_t base = reinterpret_cast<std::uint64_t>(message);
  const bool message_readable =
      message != nullptr && guard::readable_range(message, layout.message_span);
  // Android :51-52 requires the 20963 class pointer, not only a readable span.
  // When the integration has pinned the iOS class it publishes expected_vtable;
  // otherwise this gate stays open only because `attested` already refuses.
  std::uint64_t vtable = 0;
  const bool vtable_matches =
      layout.expected_vtable == 0 ||
      (guard::read_at(base + layout.vtable_field, &vtable) && vtable == layout.expected_vtable);
  if (!message_readable || !layout.attested || !vtable_matches) {
    CRPROBE_LOGI("offline-login metadata event=%u id=20963 validMessage=0 layoutAttested=%d messageReadable=%d "
         "vtableMatches=%d pendingEvent=%d loginFailureEvent8=%d",
         event, layout.attested ? 1 : 0, message_readable ? 1 : 0, vtable_matches ? 1 : 0,
         observation.pending_before.event,
         observation.pending_before.login_failure_event_8 ? 1 : 0);
    return observation;
  }

  std::int32_t version = 0;
  std::int32_t consumed = 0;
  std::int32_t bytes = 0;
  std::int32_t inline_length = 0;
  std::uint64_t id_a = 0;
  std::uint64_t id_b = 0;
  (void)guard::read_at(base + layout.version_field, &version);
  (void)guard::read_at(base + layout.consumed_field, &consumed);
  (void)guard::read_at(base + layout.bytes_field, &bytes);
  (void)guard::read_at(base + layout.inline_length_field, &inline_length);
  (void)guard::read_at(base + layout.id_a_field, &id_a);
  (void)guard::read_at(base + layout.id_b_field, &id_b);
  CRPROBE_LOGI("offline-login metadata event=%u id=20963 version=%d consumed=%d bytes=%d idsPresent=%d,%d "
       "fixedStringLengths=%d,%d,%d,%d,%d,%d,%d inlineStringLength=%d",
       event, version, consumed, bytes, id_a != 0 ? 1 : 0, id_b != 0 ? 1 : 0,
       string_length(message, layout.fixed_string_fields[0], layout),
       string_length(message, layout.fixed_string_fields[1], layout),
       string_length(message, layout.fixed_string_fields[2], layout),
       string_length(message, layout.fixed_string_fields[3], layout),
       string_length(message, layout.fixed_string_fields[4], layout),
       string_length(message, layout.fixed_string_fields[5], layout),
       string_length(message, layout.fixed_string_fields[6], layout), inline_length);
  CRPROBE_LOGI("offline-login metadata event=%u extendedStringLengths=%d,%d,%d,%d,%d "
       "tailStringLengths=%d,%d,%d,%d,%d,%d,%d,%d,%d arrayCounts=%d,%d optionalBlock=%d "
       "optionalObject=%d flags=%d,%d,%d",
       event, string_length(message, layout.extended_string_fields[0], layout),
       string_length(message, layout.extended_string_fields[1], layout),
       string_length(message, layout.extended_string_fields[2], layout),
       string_length(message, layout.extended_string_fields[3], layout),
       string_length(message, layout.extended_string_fields[4], layout),
       string_length(message, layout.tail_string_fields[0], layout),
       string_length(message, layout.tail_string_fields[1], layout),
       string_length(message, layout.tail_string_fields[2], layout),
       string_length(message, layout.tail_string_fields[3], layout),
       string_length(message, layout.tail_string_fields[4], layout),
       string_length(message, layout.tail_string_fields[5], layout),
       string_length(message, layout.tail_string_fields[6], layout),
       string_length(message, layout.tail_string_fields[7], layout),
       string_length(message, layout.tail_string_fields[8], layout),
       array_count(message, layout.array_a_field, layout),
       array_count(message, layout.array_b_field, layout),
       guard::read_object_field<std::uint64_t>(base, layout.optional_block_field) != 0 ? 1 : 0,
       guard::read_object_field<std::uint64_t>(base, layout.optional_object_field) != 0 ? 1 : 0,
       guard::read_object_field<std::uint8_t>(base, layout.flag_fields[0]) != 0 ? 1 : 0,
       guard::read_object_field<std::uint8_t>(base, layout.flag_fields[1]) != 0 ? 1 : 0,
       guard::read_object_field<std::uint8_t>(base, layout.flag_fields[2]) != 0 ? 1 : 0);

  std::int32_t indexed_slot = -1;
  const std::int32_t login_state = read_login_state(state, &indexed_slot);
  observation.pre_dispatch_state = login_state;
  observation.indexed_slot = indexed_slot;
  CRPROBE_LOGI("offline-login metadata event=%u preDispatchState=%d indexedSlot=%d gameAppContext=%d "
       "globalA=%d globalB=%d globalBChild=%d loginFlagZero=%d dispatchOwnerReadable=%d "
       "globalsAttested=%d pendingEvent=%d loginFailureEvent8=%d",
       event, login_state, indexed_slot, game_app_context(events),
       state.globals_attested ? 0 : -1, state.globals_attested ? 0 : -1,
       state.globals_attested ? 0 : -1, state.login_flag_attested ? 0 : -1,
       state.globals_attested ? 0 : -1, state.globals_attested ? 1 : 0,
       observation.pending_before.event, observation.pending_before.login_failure_event_8 ? 1 : 0);
  observation.armed = true;
  return observation;
}

inline void log_post_dispatch(const LoginObservation &before, const LoginStateSource &state,
                              const LoginEventSource &events) {
  if (!before.armed) return;
  std::int32_t indexed_slot = -1;
  const std::int32_t after_state = read_login_state(state, &indexed_slot);
  const PendingEventSnapshot after = read_pending_event(events);
  CRPROBE_LOGI("offline-login metadata event=%u postDispatch preDispatchState=%d loginStateAfter=%d "
       "pendingEventBefore=%d pendingEventAfter=%d loginFailedEvent8Before=%d "
       "loginFailedEvent8After=%d",
       before.event, before.pre_dispatch_state, after_state, before.pending_before.event, after.event,
       before.pending_before.login_failure_event_8 ? 1 : 0, after.login_failure_event_8 ? 1 : 0);
}

}  // namespace offline_login_metadata_observer
