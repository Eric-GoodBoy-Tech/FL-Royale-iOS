// iOS port of offline_29789_metadata_observer.inc (CU-000298).
//
// Include next to the inbound-dispatch observation point and call observe()
// before original dispatch only when the dispatcher already established ID
// 29789. No item identifiers, bytes, pointers or account values are logged.

#include "probe_offline_29789_metadata_observer.h"

#include <atomic>
#include <cstdio>

#include "probe_log.h"
#include "probe_offline_login_pointer_guard.h"

namespace offline_29789_metadata_observer {

namespace guard = probe_offline_login_pointer_guard;

inline std::atomic<std::uint32_t> g_events{0};

inline void observe(void *message, const Layout &layout, const ImageRange &image) {
  const std::uint32_t event = g_events.fetch_add(1, std::memory_order_relaxed) + 1;
  if (event > 2) return;
  if (!layout.attested) {
    CRPROBE_LOGI("offline-home-list metadata event=%u id=29789 validMessage=0 layoutAttested=0", event);
    return;
  }
  if (!guard::readable_range(message, layout.message_span)) {
    CRPROBE_LOGI("offline-home-list metadata event=%u id=29789 validMessage=0", event);
    return;
  }
  const std::uint64_t base = reinterpret_cast<std::uint64_t>(message);
  std::uint64_t array = 0;
  if (!guard::read_at(base + layout.array_field, &array)) {
    CRPROBE_LOGI("offline-home-list metadata event=%u id=29789 validArray=0", event);
    return;
  }
  if (!guard::readable_range(reinterpret_cast<const void *>(array), layout.array_span)) {
    CRPROBE_LOGI("offline-home-list metadata event=%u id=29789 validArray=0", event);
    return;
  }
  std::int32_t count = 0;
  std::uint64_t entries = 0;
  (void)guard::read_at(array + layout.array_count_field, &count);
  (void)guard::read_at(array + layout.array_data_field, &entries);
  if (count < 0 || count > layout.maximum_count ||
      (count != 0 && !guard::readable_range(reinterpret_cast<const void *>(entries),
                                            static_cast<std::size_t>(count) * sizeof(void *)))) {
    CRPROBE_LOGI("offline-home-list metadata event=%u id=29789 count=%d validEntries=0", event, count);
    return;
  }

  std::uint32_t type_counts[28] = {};
  std::uint32_t unreadable = 0;
  std::uint32_t other_type = 0;
  for (std::int32_t index = 0; index < count; ++index) {
    std::uint64_t item = 0;
    if (!guard::read_at(entries + static_cast<std::size_t>(index) * sizeof(void *), &item)) {
      ++unreadable;
      continue;
    }
    if (!guard::readable_range(reinterpret_cast<const void *>(item), sizeof(void *))) {
      ++unreadable;
      continue;
    }
    std::uint64_t vtable = 0;
    if (!guard::read_at(item + layout.item_vtable_field, &vtable)) {
      ++unreadable;
      continue;
    }
    if (!guard::readable_range(reinterpret_cast<const void *>(vtable), layout.vtable_span)) {
      ++unreadable;
      continue;
    }
    std::uint64_t getter = 0;
    if (!guard::read_at(vtable + layout.vtable_getter_field, &getter)) {
      ++unreadable;
      continue;
    }
    // The stock handler invokes this exact virtual getter after taking each item
    // from the array (Android :48-55). Keep the call inside the pinned client
    // image and skip any unexpected object layout.
    if (!image.contains(getter) || !guard::readable_range(reinterpret_cast<const void *>(getter), 4)) {
      ++unreadable;
      continue;
    }
    using TypeGetter = std::int32_t (*)(void *);
    const std::int32_t type = reinterpret_cast<TypeGetter>(getter)(reinterpret_cast<void *>(item));
    if (type >= 1 && type <= layout.maximum_type) {
      ++type_counts[type];
    } else {
      ++other_type;
    }
  }

  char histogram[256] = {};
  std::size_t used = 0;
  for (std::int32_t type = 1; type <= layout.maximum_type; ++type) {
    if (type_counts[type] == 0) continue;
    const int written = std::snprintf(histogram + used, sizeof(histogram) - used, "%s%d:%u",
                                      used == 0 ? "" : ",", type, type_counts[type]);
    if (written <= 0 || static_cast<std::size_t>(written) >= sizeof(histogram) - used) break;
    used += static_cast<std::size_t>(written);
  }
  CRPROBE_LOGI("offline-home-list metadata event=%u id=29789 count=%d unreadable=%u otherType=%u "
               "typeCounts=%s",
               event, count, unreadable, other_type, histogram);
}

}  // namespace offline_29789_metadata_observer
