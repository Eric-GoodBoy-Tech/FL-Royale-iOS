#pragma once


// (showOfflineFeatureNotice, showRenamePlayer, and the failed battle start's
// Home request) on iOS, where no JVM exists. The producer owns the CU/input;
// the host adapter consumes in FIFO order. A full queue fails closed instead
// of dropping or faking the action.

#include <cstddef>
#include <cstdint>

namespace crprobe {
namespace localstate {

enum class LocalHostRequestKind {
  offline_notice = 0,
  rename_player = 1,
  battle_abandoned = 2,       // the frame pump asked for Home after a failed start
  battle_start_cancelled = 3, // the picker request ended without a ready (preload)
  battle_start_dropped = 4    // the pump dropped a submitted fixture before a start
};

struct LocalHostRequest {
  LocalHostRequestKind kind = LocalHostRequestKind::offline_notice;
  int arg = 0;                   // page index for the notice; 0 for rename
  std::uint64_t request_id = 0;
  std::uint64_t generation = 0;  // Home/battle generation that produced it
  // The picker request a dropped fixture belonged to (0 for other kinds). The
  // host rejects a drop whose request no longer owns the start attempt.
  std::uint64_t source_request = 0;
};

class HostRequestQueue {
 public:
  static constexpr std::size_t kCapacity = 8;

  bool push(LocalHostRequestKind kind, int arg, std::uint64_t generation,
            std::uint64_t *request_id = nullptr, std::uint64_t source_request = 0) {
    if (request_id != nullptr) *request_id = 0;
    if (count_ >= kCapacity) return false;
    LocalHostRequest &request = requests_[count_++];
    request.kind = kind;
    request.arg = arg;
    request.request_id = ++sequence_;
    request.generation = generation;
    request.source_request = source_request;
    if (request_id != nullptr) *request_id = request.request_id;
    return true;
  }

  bool pop(LocalHostRequest *request) {
    if (request == nullptr || count_ == 0) return false;
    *request = requests_[0];
    for (std::size_t index = 1; index < count_; ++index) {
      requests_[index - 1] = requests_[index];
    }
    --count_;
    return true;
  }

  std::size_t pending() const { return count_; }

 private:
  LocalHostRequest requests_[kCapacity];
  std::size_t count_ = 0;
  std::uint64_t sequence_ = 0;
};

}  // namespace localstate
}  // namespace crprobe
