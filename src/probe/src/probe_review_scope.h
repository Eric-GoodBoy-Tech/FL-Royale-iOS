#pragma once

#include <memory>
#include <unordered_map>

namespace crprobe::replay {

// Selected only while running synchronous engine callbacks. The selector is
// thread-local, the lifetime of each detached window belongs to its world.
class AnalysisContext {
  template <class T> friend struct WorldLocal;
  std::unordered_map<const void *, std::shared_ptr<void>> windows;

 public:
  // A fresh manager can consume already verified callbacks. It never
  // installs carrier slots or changes the live step owner.
  bool combat_bound = false;
  AnalysisContext() = default;
  AnalysisContext(const AnalysisContext &) = delete;
  AnalysisContext &operator=(const AnalysisContext &) = delete;
};

inline thread_local AnalysisContext *detached = nullptr;

inline bool combat_gate(bool live) {
  return detached ? detached->combat_bound : live;
}

template <typename T>
struct WorldLocal {
  T live{};
  T &get() {
    if (!detached) return live;
    // The key is this static storage site, not T. Several rings have the
    // same type. A box also handles C arrays and non-movable mutexes.
    struct Box { T value{}; };
    auto &window = detached->windows[this];
    if (!window) window = std::make_shared<Box>();
    return static_cast<Box *>(window.get())->value;
  }
};

struct AnalysisScope {
  AnalysisContext *previous = detached;
  explicit AnalysisScope(AnalysisContext &context) { detached = &context; }
  AnalysisScope() {
    static thread_local AnalysisContext scratch;
    detached = previous ? previous : &scratch;
  }
  AnalysisScope(const AnalysisScope &) = delete;
  AnalysisScope &operator=(const AnalysisScope &) = delete;
  ~AnalysisScope() { detached = previous; }
};
}  // namespace crprobe::replay
