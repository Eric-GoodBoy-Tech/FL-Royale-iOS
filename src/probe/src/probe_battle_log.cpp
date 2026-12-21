#include "probe_replay.h"
#include "probe_replay_timeline.h"
#include "probe_replay_navigation.h"
#include "probe_local_engine_hooks.h"
#include <cmath>
#include <cstring>
#include "probe_replay_carrier.h"
#include "probe_state_envelope.h"
#include "battle_log/filter_captions.h"
#include "battle_log/records.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <functional>
#include <limits>
#include <mach/vm_prot.h>
#include <map>
#include <os/log.h>

namespace crprobe {
bool probe_libg_address_has_segment_flags(const void *, std::size_t, int);

namespace replay {
namespace {

std::uintptr_t image;

template <class T>
T native(std::uintptr_t offset) {
  return reinterpret_cast<T>(image + offset);
}

template <class T>
T &field(void *object, std::size_t offset) {
  return *reinterpret_cast<T *>(static_cast<char *>(object) + offset);
}

#include "battle_log/filter_menu.inc"

}  // namespace

#include "probe_replay_chart.inc"
#include "probe_replay_hud.inc"

namespace {
struct ActivityView {
  std::uint64_t unused = 0;
  void **begin = nullptr;
  void **end = nullptr;
};

struct BattleLog {
  std::map<void *, Record> records;
  std::vector<void *> visible;
  ActivityView view;
  battle_log::Selection selection;
  filter_menu::Menu menu;
};

std::map<void *, BattleLog> &logs() {
  static std::map<void *, BattleLog> active;
  return active;
}

void *make_activity(const Record &record, std::int64_t now) {
  const auto allocate = native<void *(*)(std::size_t)>(0x116ACC4);
  void *activity = native<void *(*)(void *, int, void *)>(0x6F6810)(allocate(0x70), 2, nullptr);
  void *summary = allocate(0x10);
  native<void (*)(void *, const char *, int)>(0xFE38C0)(
      summary, record.summary.data(), static_cast<int>(record.summary.size()));
  field<void *>(activity, 0x38) = summary;
  field<int>(activity, 0x28) = static_cast<int>(
      std::clamp<std::int64_t>(now - record.finished_at, 0, std::numeric_limits<int>::max()));
  if (record.playable) {
    auto *id = static_cast<std::uint64_t *>(allocate(sizeof(std::uint64_t)));
    *id = localstate::state_envelope_digest(reinterpret_cast<const std::uint8_t *>(record.id.data()),
                                            record.id.size());
    field<void *>(activity, 0x48) = id;
    // Match the same version tuple the native Watch eligibility check reads.
    field<int>(activity, 0x50) = *native<const int *>(0x11BBA90);
    field<int>(activity, 0x54) = *native<const int *>(0x11BBA94);
    void *app = native<void *(*)()>(0x14004)();
    field<int>(activity, 0x58) = field<int>(app, 0x19C);
  }
  return activity;
}

ActivityView *supply(void *popup) {
  auto [entry, opened] = logs().try_emplace(popup);
  auto &log = entry->second;
  if (opened) {
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    for (auto &record : records()) {
      void *activity = make_activity(record, now);
      log.records.emplace(activity, std::move(record));
    }
    log.menu.install(popup, &log.selection);
  }
  battle_log::select_records(log.records, log.selection, log.visible);
  if (log.visible.empty()) return nullptr;
  log.view = {0, log.visible.data(), log.visible.data() + log.visible.size()};
  return &log.view;
}

void *destroy_popup(void *popup) {
  const auto entry = logs().find(popup);
  if (entry != logs().end()) entry->second.menu.destroy();
  void *result = native<void *(*)(void *)>(carrier::cave + 0x30)(popup);
  if (entry == logs().end()) return result;
  for (const auto &[activity, record] : entry->second.records) {
    cancel_local_request(activity);
    const auto *table = field<const std::uintptr_t *>(activity, 0);
    using Method = void (*)(void *);
    reinterpret_cast<Method>(table[0x38 / 8])(activity);
    reinterpret_cast<Method>(table[0x08 / 8])(activity);
  }
  logs().erase(entry);
  return result;
}

bool admit_request(int action, void *activity) {
  constexpr int watch_action = 11;
  if (action == watch_action) {
    for (const auto &[popup, log] : logs()) {
      const auto found = log.records.find(activity);
      if (found != log.records.end()) return prepare_local_request(activity, found->second);
    }
  }
  return true;
}

}  // namespace

bool install_battle_log(std::uintptr_t base) {
  if (image == base) return base != 0;
  if (!base || image) return false;
  auto *slots = reinterpret_cast<std::uintptr_t *>(base + carrier::slots);
  auto *cave = reinterpret_cast<const std::uint8_t *>(base + carrier::cave);
  if (!probe_libg_address_has_segment_flags(cave, carrier::cave_size, VM_PROT_READ | VM_PROT_EXECUTE) ||
      !probe_libg_address_has_segment_flags(slots, carrier::slot_count * sizeof(*slots), VM_PROT_WRITE)) return false;
  std::uint32_t hash = 2166136261u;
  for (std::size_t i = 0; i < carrier::cave_size; ++i) hash = (hash ^ cave[i]) * 16777619u;
  if (hash != carrier::cave_hash) return false;
  for (auto site : carrier::sites) {
    auto *word = reinterpret_cast<const std::uint32_t *>(base + site.offset);
    if (*word != site.word) return false;
  }
  for (std::size_t i = 0; i < carrier::slot_count; ++i) {
    if (slots[i] != 0) return false;
  }
  image = base;
  set_image(base);
  slots[0] = reinterpret_cast<std::uintptr_t>(&supply);
  slots[1] = reinterpret_cast<std::uintptr_t>(&destroy_popup);
  slots[2] = reinterpret_cast<std::uintptr_t>(&admit_request);
  slots[3] = reinterpret_cast<std::uintptr_t>(&supply_local_response);
  slots[4] = reinterpret_cast<std::uintptr_t>(&command_succeeded);
  slots[5] = reinterpret_cast<std::uintptr_t>(&attach_review_hud);
  slots[6] = reinterpret_cast<std::uintptr_t>(&destroy_review_pane);
  slots[8] = reinterpret_cast<std::uintptr_t>(&branch_recordable);
  slots[10] = reinterpret_cast<std::uintptr_t>(&holds_branch_presentation);
  slots[9] = reinterpret_cast<std::uintptr_t>(&step_review_camera);
  slots[7] = reinterpret_cast<std::uintptr_t>(&review_camera_target);
  return true;
}

}  // namespace replay
}  // namespace crprobe
