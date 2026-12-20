#pragma once

#include <algorithm>
#include <map>
#include <variant>
#include <vector>

#include "../probe_replay.h"

namespace battle_log {

enum class Result { all, wins, losses, draws };
enum class TimeOrder { recent_first, oldest_first };

using Choice = std::variant<Result, TimeOrder>;

struct Selection {
  Result result = Result::all;
  TimeOrder order = TimeOrder::recent_first;

  bool is(Choice choice) const {
    return std::visit([this](auto value) { return current(value) == value; }, choice);
  }

  bool choose(Choice choice) {
    if (is(choice)) return false;
    std::visit([this](auto value) { current(value) = value; }, choice);
    return true;
  }

 private:
  Result &current(Result) { return result; }
  TimeOrder &current(TimeOrder) { return order; }
  const Result &current(Result) const { return result; }
  const TimeOrder &current(TimeOrder) const { return order; }
};

inline Result outcome(int result) {
  if (result == 0) return Result::wins;
  if (result == 1) return Result::losses;
  return Result::draws;
}

// Keep the caller's row identities while filtering and ordering the snapshot.
template <class Key>
void select_records(const std::map<Key, crprobe::replay::Record> &records,
                    Selection selection, std::vector<Key> &visible) {
  visible.clear();
  for (const auto &[key, record] : records) {
    if (selection.result == Result::all || selection.result == outcome(record.result))
      visible.push_back(key);
  }
  const bool recent = selection.order == TimeOrder::recent_first;
  std::sort(visible.begin(), visible.end(), [&](Key left, Key right) {
    const auto &a = records.at(left);
    const auto &b = records.at(right);
    if (a.finished_at == b.finished_at) return a.id < b.id;
    return recent ? a.finished_at > b.finished_at : a.finished_at < b.finished_at;
  });
}

}  // namespace battle_log
