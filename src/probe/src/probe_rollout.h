#pragma once

#include "probe_simulation.h"
#include <functional>
#include <utility>

namespace crprobe::simulation {

// A provider owns its seat's progress. Polling never advances the engine.
// A pending provider may be polled again on a later frame. A receipt belongs
// to the instance that emitted the action, including a rejected action.
class Stream {
 public:
  enum Result { pending, wait, action, finished };
  virtual ~Stream() = default;
  virtual Result poll(int tick, Action &out) = 0;
  // Return true to request another poll at the same tick after acceptance.
  virtual bool receive(const Receipt &) { return false; }
};
using Provider = std::function<std::unique_ptr<Stream>(int seat, int tick)>;

namespace detail {
class SingleMove final : public Stream {
  Action move;
  bool available;

 public:
  SingleMove(Action a, bool enabled) : move(a), available(enabled) {}
  Result poll(int, Action &out) override {
    if (!available) return finished;
    available = false;
    out = move;
    return action;
  }
};

}  // namespace detail

inline Provider idle() {
  return [](int, int) { return std::make_unique<detail::SingleMove>(Action{}, false); };
}

inline Provider first_action(Action move) {
  return [move](int, int) { return std::make_unique<detail::SingleMove>(move, true); };
}

// Optional lockstep scheduler. Borrow the world exclusively while driving it.
// Destroying this object cancels its streams and leaves the world in place.
class Rollout {
 public:
  enum Progress { reached, ended, waiting, stale, failed };
  explicit Rollout(World &world) : world_(world), tick_(world.tick()) {}
  Rollout(const Rollout &) = delete;
  Rollout &operator=(const Rollout &) = delete;

  bool takeover(const Provider &blue, const Provider &red) {
    if (failed_ || world_.terminal() || world_.tick() != tick_) return false;
    if (!blue && !red) return true;
    auto left = blue ? blue(0, tick_) : nullptr;
    auto right = red ? red(1, tick_) : nullptr;
    if ((blue && !left) || (red && !right)) return false;
    const auto seats = static_cast<Seats>((blue ? 1u : 0u) | (red ? 2u : 0u));
    if (!world_.release_preload(seats)) return false;
    if (blue) lanes_[0] = Lane{std::move(left)};
    if (red) lanes_[1] = Lane{std::move(right)};
    return true;
  }

  Progress advance_to(int target) {
    if (failed_ || target < tick_ || world_.tick() != tick_) return failed;
    while (!world_.terminal() && tick_ < target) {
      // Stage both first decisions. Keep a ready peer across pending polls.
      bool blocked = false;
      for (auto &lane : lanes_) if (!lane.prepare(tick_)) blocked = true;
      if (blocked) return waiting;
      for (int seat = 0; seat < 2; ++seat) {
        auto &lane = lanes_[seat];
        while (lane.send) {
          const auto receipt = world_.submit(seat, lane.move);
          lane.send = false;
          const bool more = lane.stream->receive(receipt);
          if (receipt.status != Receipt::accepted) {
            failed_ = true;
            return receipt.status == Receipt::stale ? stale : failed;
          }
          if (more) {
            lane.ready = false;
            if (!lane.prepare(tick_)) return waiting;
          }
        }
      }
      if (!world_.step()) {
        failed_ = true;
        return failed;
      }
      ++tick_;
      for (auto &lane : lanes_) lane.ready = false;
    }
    return world_.terminal() ? ended : reached;
  }

 private:
  struct Lane {
    std::unique_ptr<Stream> stream;
    Action move{};
    bool ready = false, send = false;
    bool prepare(int tick) {
      if (!stream || ready) return true;
      const auto result = stream->poll(tick, move);
      if (result == Stream::pending) return false;
      ready = true;
      send = result == Stream::action;
      if (result == Stream::finished) stream.reset();
      return true;
    }
  };
  World &world_;
  int tick_;
  Lane lanes_[2];
  bool failed_ = false;
};

}  // namespace crprobe::simulation
