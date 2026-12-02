#pragma once

// Engine-instance identity/status unit.
//
// Android authority: FL-Royale/baseline/native_runner/probe/engine_instance.inc
//   engine_instance_has_resident_slots   :111-118
//   engine_instance_send_status          :120-141
//   handle_engine_instance_command       :143-149
//
// The iOS probe owns one process, so the process-level identity values
// (engine id, Android user id, assigned/current CPU, port) are supplied by the
// bootstrap owner.  This unit keeps the Android JSON field order, the exact
// encoding-failure fallback and the pure occupancy/admission semantics.  It has
// no dependency on Android's /proc, uid or sched_* calls; the caller fills the
// snapshot once at start-up.
//

// exactly once (build.sh REQUIRED_INCLUDES) and exports
// engine_instance_status_command, which builds EngineInstanceStatus from the
// live process on every request and calls handle_engine_instance_command.
// probe_server.cpp dispatch_command calls that wrapper ahead of every engine
// gate, so the `engine-status` verb is served while detached too
// (Android cr_replay_probe.cpp:6788). engine_instance_has_resident_slots still
// has no live range: the resident slot table (probe_resident_multimatch.inc:107,

// occupied=false and residentMode=false.

#include "probe_json.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace crprobe {
namespace engine_instance {

inline constexpr const char *kStatusVersion = "engine-instance.v1";
inline constexpr const char *kEngineStatusCommand = "engine-status";
// Android engine_instance.inc:139-140 fallback body.
inline constexpr const char *kStatusEncodingFailure = "{\"ok\":false,\"error\":\"engine status encoding failed\"}";

// Android cr_replay_probe.cpp:57 kEngineInstanceSlots.
inline constexpr std::size_t kEngineInstanceSlots = 8;

// The only resident-slot field this unit consumes.  The resident multi-match
// owner keeps its own richer slot record; it must expose `occupied` for the
// same field name so the template below binds directly.
struct ResidentSlotView {
  bool occupied = false;
};

// Android engine_instance.inc:111-118: any occupied slot makes the engine
// instance "occupied".  Order-independent, first-hit short circuit.
template <typename SlotRange> bool engine_instance_has_resident_slots(const SlotRange &slots) {
  for (const auto &slot : slots) {
    if (slot.occupied) return true;
  }
  return false;
}

inline bool engine_instance_has_resident_slots(const ResidentSlotView *slots, std::size_t count) {
  if (slots == nullptr) return false;
  for (std::size_t index = 0; index < count; ++index) {
    if (slots[index].occupied) return true;
  }
  return false;
}

// Exact Android status layout (engine_instance.inc:121-138).  Types mirror the
// Android expressions: int pid/currentCpu, long onlineCpus, uint16 port.
struct EngineInstanceStatus {
  std::int32_t engine_id = 0;
  std::int32_t android_user_id = 0;
  const char *process_name = nullptr;  // null/empty -> "<unknown>", engine_instance.inc:129
  std::size_t slots_per_engine = kEngineInstanceSlots;
  std::int32_t pid = 0;
  std::uint16_t port = 0;
  std::int32_t assigned_cpu = -1;
  std::int32_t current_cpu = -1;
  long online_cpus = 0;
  bool resident_mode = false;
  bool occupied = false;
};

// Android engine_instance_send_status: body + field order are preserved; the
// transport (send_control_response) is the caller's boundary.  The caller
// substitutes kStatusEncodingFailure when this returns false.
inline bool engine_instance_send_status(JsonWriter &writer, const EngineInstanceStatus &status) {
  writer.begin_object();
  writer.field("ok", true);
  writer.field("version", kStatusVersion);
  writer.field("engineId", status.engine_id);
  writer.field("androidUserId", status.android_user_id);
  writer.field("processName", status.process_name != nullptr && status.process_name[0] != '\0' ? status.process_name : "<unknown>");
  writer.field("slotsPerEngine", status.slots_per_engine);
  writer.field("pid", status.pid);
  writer.field("port", status.port);
  writer.field("assignedCpu", status.assigned_cpu);
  writer.field("currentCpu", status.current_cpu);
  writer.field("onlineCpus", status.online_cpus);
  writer.field("residentMode", status.resident_mode);
  writer.field("occupied", status.occupied);
  writer.end_object();
  return writer.good();
}

// Android engine_instance.inc:143-148: exact token match, then emit and
// consume the command.  Any other token is left to the caller's dispatch.
inline bool handle_engine_instance_command(const char *command, JsonWriter &writer,
                                           const EngineInstanceStatus &status) {
  if (command != nullptr && std::strcmp(command, kEngineStatusCommand) == 0) {
    engine_instance_send_status(writer, status);
    return true;
  }
  return false;
}

}  // namespace engine_instance
}  // namespace crprobe
