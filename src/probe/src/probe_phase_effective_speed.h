#pragma once
#include <cstdint>
namespace crprobe::phase_effective {
constexpr std::int32_t kUnset = (-2147483647 - 1);
using Getter = std::int32_t (*)(void *);
struct Snapshot {
  bool called = false, valid = false;
  std::int32_t raw = kUnset, value = kUnset, tick = -1;
};
// Original phase_runtime_telemetry.inc:569-578; call only during collection.
// Binding and movement/object identity are established by the caller.
inline Snapshot capture(void *object, bool movement_validated, std::int32_t tick, Getter getter,
                        Snapshot cached = {}) {
  // cached must already belong to the same object/generation/stateEpoch.
  Snapshot out = cached;
  out.called = false;
  out.raw = kUnset;
  if (!movement_validated || !getter || tick < 0) return out;
  out.raw = getter(object);
  out.called = true;
  if (out.raw >= 0 && out.raw <= 100000) {
    out.valid = true;
    out.value = out.raw;
    out.tick = tick;
  }
  return out;
}
}
