#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace crprobe::simulation {

// Internal engine-thread API. Snapshots contain private physical state. They
// are for the same running engine and content, never policy observations.
// Only seats still fed by a replay may have unsubmitted future commands.
// A live queue contains committed commands, even when encoded t is ahead.
enum class Seats : unsigned { none = 0, blue = 1, red = 2, both = 3 };

struct Snapshot {
  int tick = -1;
  std::vector<unsigned char> bytes;
  Seats preloaded = Seats::none;
};

struct Frame {
  int tick = -1;
  bool terminal = false;
  bool combat_bound = false;  // false: no verified combat callback binding
  std::string observation;  // native atomic facts, before seat filtering
};

// Per-consumer position in the immutable prefix of the world's command log.
// Start from {} after restoring a new physical instance.
struct PlayCursor {
  std::uint32_t generation = 0;
  std::size_t offset = 0;
};

struct Action {
  int hand = -1;  // -1: ability, x/y then identify the caster
  int expected_card = 0;
  int x = 0, y = 0;
  int delay = 0;
};

struct Receipt {
  enum Status { accepted, stale, rejected } status = rejected;
  std::string json;
};

class World {
 public:
  virtual ~World() = default;
  // A borrowed source manager must be live and paused at a step boundary.
  static bool capture(void *manager, Seats preloaded, Snapshot &out);
  static std::unique_ptr<World> restore(const Snapshot &snapshot);
  static std::unique_ptr<World> open(const std::string &body, const std::string &summary);
  static std::unique_ptr<World> fork_current(void *manager, Seats preloaded);

  virtual int tick() const = 0;
  virtual bool terminal() const = 0;
  virtual bool save(Snapshot &out) const = 0;
  virtual bool observe(Frame &out) const = 0;
  virtual bool read_plays(PlayCursor &reader, std::string &json_array) const = 0;
  // Release future replay input once per seat before injecting actions.
  // These operations never poll a policy or advance the clock.
  virtual bool release_preload(Seats seats) = 0;
  virtual Receipt submit(int seat, const Action &action) = 0;
  // Commit exactly one native tick. A failed native step retires this copy.
  virtual bool step() = 0;
};

// Opt-in engine-thread diagnostic. Uses two private worlds and does not
// advance the visible player. The first differing tick is reported; raw
// native bytes are deliberately not exposed in diagnostics.
struct Check {
  enum Result { matched, open_failed, snapshot_failed, restore_failed,
                step_failed, different } result;
  int tick;
};
Check check_continuation(const std::string &body, const std::string &summary,
                         int start, int through);
}  // namespace crprobe::simulation
