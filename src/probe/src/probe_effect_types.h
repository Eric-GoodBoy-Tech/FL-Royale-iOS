#pragma once
#include <cstdint>
#include <cstddef>
#include "probe_json.h"
namespace crprobe {
constexpr std::uint32_t kObservedMaxEffects = 64;
struct ObservedComponent {
  bool present = false, backlink_ok = false, vtable_ok = false, getter_ok = false, type_ok = false;
  std::int64_t vtable_rva = 0, getter_rva = 0;
  std::int32_t engine_type = 0;
};
struct ObservedReference {
  std::uint64_t address = 0;
  bool validated = false, resolved = false;
  std::int32_t owner = -1, native_id = 0;
};
struct ObservedProjectile {
  bool not_applicable = false, valid = false;
  std::uint32_t data_global_id = 0;  // Android parity: native u32, not signed
  ObservedReference refs[3] = {}; // source,target,homing
  std::int32_t destination_x = 0, destination_y = 0, drag_stage = -1;
  bool terminal = false;
};
inline void write_observed_reference(JsonWriter &json, const char *name, const ObservedReference &ref) {
  if (ref.resolved) {
    json.begin_array(name); json.element(ref.owner); json.element(-2); json.element(ref.native_id); json.end_array();
  } else json.field(name, nullptr);
}
inline void write_observed_projectile(JsonWriter &json, const ObservedProjectile &p) {
  if (!p.valid) { json.field("projectile", nullptr); return; }
  json.begin_object("projectile"); json.field("projectileDataGlobalId", p.data_global_id);
  write_observed_reference(json,"sourceEntityKey",p.refs[0]); json.field("sourceEntityValidated",p.refs[0].validated);
  write_observed_reference(json,"targetEntityKey",p.refs[1]); json.field("targetEntityValidated",p.refs[1].validated);
  write_observed_reference(json,"homingTargetEntityKey",p.refs[2]); json.field("homingTargetEntityValidated",p.refs[2].validated);
  json.field("destinationX",p.destination_x); json.field("destinationY",p.destination_y);
  json.field("terminal",p.terminal); json.field("nativePhase",p.terminal?"terminal_or_finished_processing":"in_flight");
  if (p.drag_stage < 0) json.field("dragStage",nullptr);
  else json.field("dragStage",p.drag_stage==0?"outbound":"drag_back_active");
  json.end_object();
}
struct ObservedEffect {
  std::uint32_t buff_global_id = 0;
  std::int32_t remaining_ms = 0, name_size = 0;
  char name[129] = {};
  std::uint64_t source_address = 0;
  bool source_validated = false, source_resolved = false;
  std::int32_t source_owner = -1, source_native_id = 0;
};
inline void write_observed_effects(JsonWriter &json, bool valid, std::uint32_t count, const ObservedEffect *effects) {
  if (!valid || count > kObservedMaxEffects || (count != 0 && effects == nullptr)) {
    json.field("activeEffects", nullptr); return;
  }
  for (std::uint32_t i = 0; i < count; ++i) {
    if (effects[i].name_size <= 0 || effects[i].name_size > 128) {
      json.field("activeEffects", nullptr); return;
    }
  }
  json.begin_array("activeEffects");
  for (std::uint32_t i = 0; i < count; ++i) {
    const ObservedEffect &e = effects[i];
    json.element_object();
    json.field("buffGlobalId", e.buff_global_id);
    char quoted[128 * 6 + 3] = {}; std::size_t pos = 0;
    constexpr char hex[] = "0123456789abcdef";
    quoted[pos++] = '"';
    for (std::int32_t j = 0; j < e.name_size && j < 128; ++j) {
      const auto byte = static_cast<unsigned char>(e.name[j]);
      if (byte == '"' || byte == '\\') {
        quoted[pos++] = '\\'; quoted[pos++] = static_cast<char>(byte);
      } else if (byte < 0x20) {
        quoted[pos++] = '\\'; quoted[pos++] = 'u'; quoted[pos++] = '0'; quoted[pos++] = '0';
        quoted[pos++] = hex[byte >> 4]; quoted[pos++] = hex[byte & 0xf];
      } else quoted[pos++] = static_cast<char>(byte);
    }
    quoted[pos++] = '"'; quoted[pos] = '\0';
    json.raw("name", quoted);
    json.field("remainingMs", e.remaining_ms);
    if (e.source_resolved) {
      json.begin_array("sourceEntityKey");
      json.element(e.source_owner); json.element(-2); json.element(e.source_native_id);
      json.end_array();
    } else json.field("sourceEntityKey", nullptr);
    json.field("sourceEntityValidated", e.source_validated);
    json.end_object();
  }
  json.end_array();
}
}
