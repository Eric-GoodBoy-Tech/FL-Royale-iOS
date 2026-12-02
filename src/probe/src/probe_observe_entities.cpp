#include "probe_observe_entities.h"

#include <cstdio>
#include <cstring>

#include "probe_engine_bridge.h"
#include "probe_log.h"
#include "probe_observe.h"
#include "effect_name_reader.h"

namespace crprobe {
namespace {

// task-42 evidence names (see tools/observe-entities.json).
constexpr const char *kManagerWorld = "kManagerWorldFieldOffset";
// Five world candidates (task-42), tried in order. Their equivalence is
// STATE/TIMING DEPENDENT: task-44 (ERRATA 34.1) measured a round where only
// world+0x238 -> [+0x10] resolved to Y while the other four gave Y = 0.
struct EntryCandidate {
  const char *world_anchor;
  const char *mid_anchor;
  const char *label;
};
constexpr EntryCandidate kEntryCandidates[5] = {
    {"kWorldEntityListFieldOffset", "kEntityListContainerFieldOffset", "world+0x98->X+0x150"},
    {"kWorldEntityListFieldOffsetB", "kEntityListContainerFieldOffsetB", "world+0xa0->X+0x100"},
    {"kWorldEntityListFieldOffsetC", "kEntityListContainerFieldOffsetC", "world+0xa8->X+0xb0"},
    {"kWorldEntityListFieldOffsetD", "kEntityListContainerFieldOffsetD", "world+0xb0->X+0x60"},
    {"kWorldEntityListFieldOffsetE", "kEntityListContainerFieldOffsetE", "world+0x238->X+0x10"},
};
constexpr std::uint32_t kEntryCandidateCount = 5;

constexpr const char *kContainerVptr = "kTowerContainerVptrOffset";
constexpr const char *kTowerArray = "kTowerArrayInContainerOffset";
constexpr const char *kSlotCount = "kTowerArraySlotCount";
constexpr const char *kNativeId = "kEntityNativeObjectIdFieldOffset";
constexpr const char *kOwner = "kEntityOwnerFieldOffset";
constexpr const char *kX = "kEntityXFieldOffset";
constexpr const char *kY = "kEntityYFieldOffset";
constexpr const char *kCardId = "kEntityCardIdFieldOffset";
constexpr const char *kComponents = "kEntityComponentsFieldOffset";
constexpr const char *kComponentsCap = "kEntityComponentsCapacityFieldOffset";
constexpr const char *kComponentsCount = "kEntityComponentsCountFieldOffset";
constexpr const char *kBacklink = "kComponentBacklinkFieldOffset";
constexpr const char *kHpField = "kComponentHpFieldOffset";
constexpr const char *kMaxHpField = "kComponentMaxHpFieldOffset";
constexpr const char *kHpSlot = "kHpComponentSlotIndex";
constexpr const char *kEngineType = "kHpComponentEngineType";
constexpr const char *kEngineTypeSlot = "kComponentEngineTypeVtableOffset";
constexpr const char *kKindGetterSlot = "kKindGetterVtableOffset";
constexpr const char *kKindFamily = "kKindGetterClassFamily";
constexpr const char *kDataGlobalId = "kEntityDataGlobalIdFieldOffset";
constexpr const char *kLogicDataGlobalId = "kLogicDataGlobalIdFieldOffset";
constexpr const char *kClassDiscriminator = "kClassDiscriminatorFieldOffset";

// ---- task-65 live (authoritative `om`) anchors -----------------------------
constexpr const char *kLiveWorldPlayerArray = "kLiveWorldPlayerArrayOffset";
constexpr const char *kLiveWorldPlayerStride = "kLiveWorldPlayerStride";
constexpr const char *kLivePlayerObjectManager = "kLivePlayerObjectManagerOffset";
constexpr const char *kLiveOmVector = "kLiveObjectManagerVectorOffset";
constexpr const char *kLiveOmCapacity = "kLiveObjectManagerCapacityOffset";
constexpr const char *kLiveOmCount = "kLiveObjectManagerCountOffset";
constexpr const char *kLiveNativeId = "kLiveEntityNativeObjectIdOffset";
constexpr const char *kLiveOwner = "kLiveEntityOwnerOffset";
constexpr const char *kLiveX = "kLiveEntityXOffset";
constexpr const char *kLiveY = "kLiveEntityYOffset";
constexpr const char *kLiveCardId = "kLiveEntityCardIdOffset";
constexpr const char *kLiveComponents = "kLiveEntityComponentsOffset";
constexpr const char *kLiveComponentsCap = "kLiveEntityComponentsCapacityOffset";
constexpr const char *kLiveComponentsCount = "kLiveEntityComponentsCountOffset";
constexpr const char *kLiveBacklink = "kLiveComponentBacklinkOffset";
constexpr const char *kLiveHp = "kLiveComponentHpOffset";
constexpr const char *kLiveMaxHp = "kLiveComponentMaxHpOffset";
constexpr const char *kLiveHitpointSlot = "kLiveComponentHitpointSlot";
constexpr const char *kLiveEngineTypeSlot = "kLiveComponentEngineTypeVtableOffset";
constexpr const char *kLiveEngineType = "kLiveComponentEngineType";
// Object-manager triple sanity window (task-56 §5.1 judgement).
constexpr std::int32_t kOmMaxCapacity = 100000;

// cardId sentinel: the engine's own "this object is not a card entity" marker.
constexpr std::int32_t kCardIdSentinel = -1;
// Arena extent covering TOWER_LAYOUT (x <= 18000, y <= 29000).
constexpr std::int32_t kArenaMaxX = 18000;
constexpr std::int32_t kArenaMaxY = 32000;

// ---- Android field constants used by the ported readers -------------------
// Every value below is the Android original's literal; the matching iOS anchor
// (checked against probe_offsets_generated.h) resolves to the same number, so
// the ported readers do not depend on the anchor table being warm.
constexpr std::size_t kEntityIdentityReadableBytes = 0x9c;   // CU-000058
constexpr std::size_t kEntityNativeObjectIdOffset = 0x08;
constexpr std::size_t kEntityOwnerOffset = 0x78;
constexpr std::size_t kEntityObjectIndexOffset = 0x94;
constexpr std::size_t kEntitySecondaryIndexOffset = 0x98;
constexpr std::size_t kEntityComponentsOffset = 0x18;        // CU-000112
constexpr std::size_t kEntityComponentsCapacityOffset = 0x20;
constexpr std::size_t kEntityComponentsCountOffset = 0x24;
constexpr std::size_t kComponentBacklinkOffset = 0x08;
constexpr std::size_t kComponentHpOffset = 0x10;
constexpr std::size_t kComponentMaxHpOffset = 0x14;
constexpr std::int32_t kHitpointComponentSlot = 2;
constexpr std::int32_t kMaxObjectComponents = 64;            // Android :631
constexpr std::size_t kKindGetterVtableOffset = 0x10;        // CU-000088
constexpr std::size_t kActionDataMinimumBytes = 0x44;        // CU-000431
constexpr std::size_t kActionDataNameOffset = 0x28;
constexpr std::size_t kActionDataGlobalIdOffset = 0x40;
constexpr std::size_t kObjectDataOffset = 0x48;              // CU-000478
constexpr std::size_t kLogicDataGlobalIdOffset = 0x40;       // CU-000479
// CU-000088 / CU-000089: the exact iOS-build projectile class, its kind getter,
// the LogicData type getter and the persisted drag stage byte (Android has the
// same structure at other slide-free offsets). The type getter is the Android
// kLogicDataTypeGetterOffset read path (cr_replay_probe.cpp:3489-3490); the iOS
// value is the generated-table mapping for that anchor.
constexpr std::int64_t kProjectileClassVtableOffset = 0x1423740;
constexpr std::int64_t kProjectileKindGetterOffset = 0x6187b8;
constexpr std::int64_t kLogicDataTypeGetterOffset = 0x500CFC;
constexpr std::size_t kProjectileDragStageOffset = 0x189;
constexpr std::size_t kProjectileDataMinimumBytes = 0x1b4; // dragBackSpeed@0x1b0 + 4

// Android process_range_is_readable (cr_replay_probe.cpp): a bounded,
// fault-free range proof chunked so one call never copies more than 1 KiB.
bool entity_range_is_readable(std::uint64_t address, std::size_t size) {
  if (address == 0 || size == 0) return false;
  unsigned char buffer[1024];
  for (std::size_t offset = 0; offset < size;) {
    const std::size_t chunk = size - offset < sizeof(buffer) ? size - offset : sizeof(buffer);
    if (!read_bytes(address + offset, buffer, chunk)) return false;
    offset += chunk;
  }
  return true;
}


EntityRecord g_entities[kMaxEntitySlots] = {};
std::uint32_t g_entity_count = 0;
EntitySummary g_summary = {};

void add_reason(char *buffer, std::size_t size, const char *reason) {
  if (reason == nullptr || *reason == '\0') return;
  if (buffer[0] != '\0') std::strncat(buffer, ";", size - std::strlen(buffer) - 1);
  std::strncat(buffer, reason, size - std::strlen(buffer) - 1);
}

// object-relative read with the anchor located in the table (gap on failure)
bool anchor_value(const char *name, std::uint64_t *value, const char **gap) {
  const char *local_gap = "";
  if (!offset_lookup(name, value, &local_gap)) {
    if (gap != nullptr) *gap = local_gap;
    return false;
  }
  if (gap != nullptr) *gap = "";
  return true;
}

bool read_anchor_i32(std::uint64_t object, const char *name, std::int32_t *out, char *reason,
                     std::size_t reason_size, const char *label) {
  const char *reason_code = "";
  std::uint64_t raw = 0;
  if (!read_field(object, name, 4, &raw, &reason_code)) {
    char text[96] = {};
    std::snprintf(text, sizeof(text), "%s:%s", label, reason_code[0] != '\0' ? reason_code : "unreadable");
    add_reason(reason, reason_size, text);
    return false;
  }
  *out = static_cast<std::int32_t>(raw);
  return true;
}

bool read_absolute_i32(std::uint64_t address, std::int32_t *out) {
  std::uint32_t raw = 0;
  if (!read_u32(address, &raw)) return false;
  *out = static_cast<std::int32_t>(raw);
  return true;
}

std::uint64_t image_base_if_located() {
  EngineImage image;
  std::memset(&image, 0, sizeof(image));
  engine_image(&image);
  return image.located ? image.base : 0;
}

// EngineImage carries no size, so "inside the image" is a plausibility window on
// the slide-free offset (and must be marked test-only outside it when the
// fixture is armed).
bool image_offset_plausible(std::uint64_t address, std::int64_t *offset) {
  EngineImage image;
  std::memset(&image, 0, sizeof(image));
  engine_image(&image);
  if (!image.located || address < image.base) return false;
  const std::int64_t value = static_cast<std::int64_t>(address - image.base);
  if (offset != nullptr) *offset = value;
  return value >= 0 && value < 0x40000000;
}

void validate_object(std::uint64_t object, EntityRecord *record) {
  const std::uint64_t image_base = image_base_if_located();

  // --- vptr / class ---------------------------------------------------------
  std::uint64_t vptr = 0;
  if (!read_u64(object, &vptr) || vptr == 0) {
    add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "vptr-unreadable");
    std::snprintf(record->class_reason, sizeof(record->class_reason), "vptr-unreadable");
  } else {
    record->vptr = vptr;
    record->vptr_ok = true;
    std::int64_t vptr_offset = 0;
    record->vptr_in_image = image_offset_plausible(vptr, &vptr_offset);
    if (test_overrides_armed()) {
      // TEST-ONLY fixture vtables live in the probe image: allowed and always
      // marked, so a fixture vptr can never be mistaken for an engine vtable.
      record->test_only_vtable = true;
      record->class_offset_ok = true;
      if (record->vptr_in_image) record->class_vptr_offset = vptr_offset;
    } else if (record->vptr_in_image && image_base != 0) {
      record->class_offset_ok = true;
      record->class_vptr_offset = vptr_offset;
    } else {
      add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "vptr-outside-engine-image");
      std::snprintf(record->class_reason, sizeof(record->class_reason), "vptr-outside-engine-image");
    }
    // class family via the vtable getter ([obj]+0x10)(obj)
    std::uint64_t getter_slot = 0;
    const char *gap = "";
    if (!anchor_value(kKindGetterSlot, &getter_slot, &gap)) {
      std::snprintf(record->class_reason, sizeof(record->class_reason), "kind-getter-offset-missing");
    } else {
      std::uint64_t getter = 0;
      if (!read_u64(vptr + getter_slot, &getter) || getter == 0) {
        std::snprintf(record->class_reason, sizeof(record->class_reason), "kind-getter-unreadable");
      } else {
        std::uint64_t result = 0;
        const char *call_reason = "";
        if (!call_at(getter, CallShape::kU64OneArg, object, 0, &result, &call_reason)) {
          std::snprintf(record->class_reason, sizeof(record->class_reason), "kind-getter-call:%s", call_reason);
        } else {
          record->class_family = static_cast<std::int32_t>(result);
          std::uint64_t expected_family = 0;
          const char *family_gap = "";
          if (!anchor_value(kKindFamily, &expected_family, &family_gap)) {
            std::snprintf(record->class_reason, sizeof(record->class_reason), "class-family-offset-missing");
          } else if (record->class_family != static_cast<std::int32_t>(expected_family)) {
            std::snprintf(record->class_reason, sizeof(record->class_reason), "class-family-not-%lld",
                          static_cast<long long>(expected_family));
            add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "class-family-mismatch");
          } else {
            record->class_family_ok = true;
          }
        }
      }
    }
  }

  // --- identity / position --------------------------------------------------
  if (read_anchor_i32(object, kNativeId, &record->native_object_id, record->invalid_reasons,
                      sizeof(record->invalid_reasons), "nativeObjectId")) {
    record->native_id_ok = true;
  }
  if (read_anchor_i32(object, kOwner, &record->owner, record->invalid_reasons, sizeof(record->invalid_reasons),
                      "owner")) {
    record->owner_ok = record->owner == 0 || record->owner == 1;
    if (!record->owner_ok) {
      add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "owner-not-0-or-1");
    }
  }
  const bool x_ok = read_anchor_i32(object, kX, &record->x, record->invalid_reasons,
                                    sizeof(record->invalid_reasons), "x");
  const bool y_ok = read_anchor_i32(object, kY, &record->y, record->invalid_reasons,
                                    sizeof(record->invalid_reasons), "y");
  if (x_ok && y_ok) {
    if (record->x < 0 || record->x > kArenaMaxX || record->y < 0 || record->y > kArenaMaxY) {
      add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "position-out-of-arena");
      std::snprintf(record->position_reason, sizeof(record->position_reason), "position-out-of-arena");
    } else {
      record->position_ok = true;
    }
  }

  // --- components / hitpoints ----------------------------------------------
  std::int32_t capacity = 0;
  std::int32_t count = 0;
  std::uint64_t slot_index = 0;
  const char *gap = "";
  if (!anchor_value(kHpSlot, &slot_index, &gap)) {
    std::snprintf(record->hp_reason, sizeof(record->hp_reason), "hitpoint-slot-offset-missing");
  } else if (!read_anchor_i32(object, kComponentsCap, &capacity, record->invalid_reasons,
                              sizeof(record->invalid_reasons), "componentsCap") ||
             !read_anchor_i32(object, kComponentsCount, &count, record->invalid_reasons,
                              sizeof(record->invalid_reasons), "componentsCount")) {
    std::snprintf(record->hp_reason, sizeof(record->hp_reason), "components-meta-unreadable");
  } else if (capacity < 0 || count < 0 || slot_index >= static_cast<std::uint64_t>(count) ||
             slot_index >= static_cast<std::uint64_t>(capacity)) {
    add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "components-count-out-of-range");
    std::snprintf(record->hp_reason, sizeof(record->hp_reason), "components-count-out-of-range");

  } else {
    std::uint64_t components_pointer = 0;
    std::uint64_t components_off = 0;
    if (!anchor_value(kComponents, &components_off, &gap) ||
        !read_u64(object + components_off, &components_pointer) || components_pointer == 0) {
      std::snprintf(record->hp_reason, sizeof(record->hp_reason), "components-array-unreadable");
      add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "components-array-unreadable");
    } else {
      std::uint64_t component = 0;
      if (!read_u64(components_pointer + slot_index * 8, &component) || component == 0) {
        std::snprintf(record->hp_reason, sizeof(record->hp_reason), "hitpoint-component-null");
        add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "hitpoint-component-null");
      } else {
        record->component_capacity = static_cast<std::uint32_t>(capacity > 0 ? capacity : 0);
        record->component_count = static_cast<std::uint32_t>(count > 0 ? count : 0);
        record->hitpoint_slot = static_cast<std::uint32_t>(slot_index);
        // (1) backlink
        std::int32_t backlink = 0;
        if (read_anchor_i32(component, kBacklink, &backlink, record->hp_reason, sizeof(record->hp_reason),
                            "backlink") &&
            backlink == static_cast<std::int32_t>(object)) {
          record->backlink_ok = true;
        } else {
          add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "component-backlink-mismatch");
        }
        // (2) engine_type via the component vtable
        std::uint64_t engine_type_slot = 0;
        std::uint64_t expected_type_raw = 0;
        const std::int32_t expected_type = anchor_value(kEngineType, &expected_type_raw, &gap)
                                              ? static_cast<std::int32_t>(expected_type_raw)
                                              : -1;
        if (expected_type >= 0 && anchor_value(kEngineTypeSlot, &engine_type_slot, &gap)) {
          std::uint64_t component_vptr = 0;
          if (!read_u64(component, &component_vptr) || component_vptr == 0) {
            add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "component-vptr-unreadable");
          } else {
            std::int32_t type = 0;
            if (read_absolute_i32(component_vptr + engine_type_slot, &type) && type == expected_type) {
              record->engine_type_ok = true;
              record->engine_type = type;
            } else {
              std::uint64_t getter = 0;
              std::uint64_t result = 0;
              const char *call_reason = "";
              if (read_u64(component_vptr + engine_type_slot, &getter) && getter != 0 &&
                  call_at(getter, CallShape::kU64OneArg, component, 0, &result, &call_reason) &&
                  static_cast<std::int32_t>(result) == expected_type) {
                record->engine_type_ok = true;
                record->engine_type = static_cast<std::int32_t>(result);
              } else {
                add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "engine-type-mismatch");
              }
            }
          }
        } else {
          add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "engine-type-offset-missing");
        }
        // (3) hitpoints
        std::int32_t hp = 0;
        std::int32_t max_hp = 0;
        if (read_anchor_i32(component, kHpField, &hp, record->hp_reason, sizeof(record->hp_reason), "hp") &&
            read_anchor_i32(component, kMaxHpField, &max_hp, record->hp_reason, sizeof(record->hp_reason), "maxHp")) {
          record->hp = hp;
          record->max_hp = max_hp;
          record->hp_equals_max_hp = hp == max_hp;
          if (hp < 0 || max_hp <= 0 || hp > max_hp) {
            add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "hp-out-of-range");
          } else {
            record->hp_ok = true;
          }
        }
      }
    }
  }
  record->components_ok = record->backlink_ok && record->engine_type_ok;

  // --- extra evidence fields (nullable, never fabricated) -------------------
  if (read_anchor_i32(object, kCardId, &record->card_id, record->card_id_reason,
                      sizeof(record->card_id_reason), "cardId")) {
    record->card_id_ok = true;
    record->card_id_is_sentinel = record->card_id == kCardIdSentinel;
    if (!record->card_id_is_sentinel) {
      // The engine says this object claims a card; report it as read, no guess.
      std::snprintf(record->card_id_reason, sizeof(record->card_id_reason), "value!=sentinel");
    }
  } else {
    record->card_id_unavailable = true;
  }
  std::uint64_t data_off = 0;
  std::uint64_t global_off = 0;
  if (anchor_value(kDataGlobalId, &data_off, &gap) && anchor_value(kLogicDataGlobalId, &global_off, &gap)) {
    std::uint64_t logic_data = 0;
    std::int32_t value = 0;
    if (read_u64(object + data_off, &logic_data) && logic_data != 0 &&
        read_absolute_i32(logic_data + global_off, &value)) {
      record->data_global_id_ok = true;
      record->data_global_id = value;
    }
  }
  record->class_discriminator_ok =
      read_anchor_i32(object, kClassDiscriminator, &record->class_discriminator, record->invalid_reasons,
                      sizeof(record->invalid_reasons), "classDiscriminator");

  record->validated = record->present && record->vptr_ok && record->class_offset_ok && record->class_family_ok &&
                      record->native_id_ok && record->owner_ok && record->position_ok && record->backlink_ok &&
                      record->engine_type_ok && record->hp_ok && record->invalid_reasons[0] == '\0';
}

// Light class check used for CANDIDATE acceptance: the slot must be readable,
// its vptr plausible and its kind getter must report the evidence class family.
bool slot_class_ok(std::uint64_t pointer, char *reason, std::size_t reason_size) {
  if (pointer == 0) {
    std::snprintf(reason, reason_size, "slot-null");
    return false;
  }
  if (!image_offset_plausible(pointer, nullptr) && !test_overrides_armed()) {
    std::snprintf(reason, reason_size, "slot-pointer-outside-engine-image");
    return false;
  }
  std::uint64_t vptr = 0;
  if (!read_u64(pointer, &vptr) || vptr == 0) {
    std::snprintf(reason, reason_size, "slot-vptr-unreadable");
    return false;
  }
  std::uint64_t getter_slot = 0;
  std::uint64_t expected_family = 0;
  const char *gap = "";
  if (!anchor_value(kKindGetterSlot, &getter_slot, &gap) || !anchor_value(kKindFamily, &expected_family, &gap)) {
    std::snprintf(reason, reason_size, "kind-anchor-missing");
    return false;
  }
  std::uint64_t getter = 0;
  if (!read_u64(vptr + getter_slot, &getter) || getter == 0) {
    std::snprintf(reason, reason_size, "kind-getter-unreadable");
    return false;
  }
  std::uint64_t family = 0;
  const char *call_reason = "";
  if (!call_at(getter, CallShape::kU64OneArg, pointer, 0, &family, &call_reason)) {
    std::snprintf(reason, reason_size, "kind-getter-call:%s", call_reason);
    return false;
  }
  if (static_cast<std::int32_t>(family) != static_cast<std::int32_t>(expected_family)) {
    std::snprintf(reason, reason_size, "class-family-not-%lld", static_cast<long long>(expected_family));
    return false;
  }
  return true;
}

// A candidate is accepted when every hop resolves and the container really holds
// the six class-valid tower slots.
bool candidate_container_ok(std::uint64_t world, const EntryCandidate &candidate, std::uint64_t *container_out,
                            char *reason, std::size_t reason_size) {
  std::uint64_t world_off = 0;
  std::uint64_t mid_off = 0;
  const char *gap = "";
  if (!anchor_value(candidate.world_anchor, &world_off, &gap)) {
    std::snprintf(reason, reason_size, "anchor-missing:%s", candidate.world_anchor);
    return false;
  }
  if (!anchor_value(candidate.mid_anchor, &mid_off, &gap)) {
    std::snprintf(reason, reason_size, "anchor-missing:%s", candidate.mid_anchor);
    return false;
  }
  std::uint64_t mid = 0;
  if (!read_u64(world + world_off, &mid) || mid == 0) {
    std::snprintf(reason, reason_size, "mid-pointer-unreadable");
    return false;
  }
  if (!image_offset_plausible(mid, nullptr) && !test_overrides_armed()) {
    std::snprintf(reason, reason_size, "mid-pointer-outside-engine-image");
    return false;
  }
  std::uint64_t container = 0;
  if (!read_u64(mid + mid_off, &container) || container == 0) {
    std::snprintf(reason, reason_size, "container-pointer-zero");
    return false;
  }
  // container identity: vptr_off must be the evidence constant
  std::uint64_t container_vptr = 0;
  std::uint64_t expected_vptr_off = 0;
  if (!anchor_value(kContainerVptr, &expected_vptr_off, &gap) || !read_u64(container, &container_vptr) ||
      container_vptr == 0) {
    std::snprintf(reason, reason_size, "container-vptr-unreadable");
    return false;
  }
  const std::uint64_t image_base = image_base_if_located();
  if (image_base != 0 && container_vptr >= image_base) {
    const std::uint64_t offset = container_vptr - image_base;
    if (offset != expected_vptr_off && !test_overrides_armed()) {
      std::snprintf(reason, reason_size, "container-vptr-offset-0x%llx", static_cast<unsigned long long>(offset));
      return false;
    }
  } else if (!test_overrides_armed()) {
    std::snprintf(reason, reason_size, "container-vptr-outside-image");
    return false;
  }
  // six non-null slots that pass the class check
  std::uint64_t slot_count = 0;
  std::uint64_t array_off = 0;
  if (!anchor_value(kSlotCount, &slot_count, &gap) || !anchor_value(kTowerArray, &array_off, &gap) ||
      slot_count == 0) {
    std::snprintf(reason, reason_size, "slot-layout-anchor-missing");
    return false;
  }
  for (std::uint64_t index = 0; index < slot_count; ++index) {
    std::uint64_t pointer = 0;
    if (!read_u64(container + array_off + index * 8, &pointer)) {
      std::snprintf(reason, reason_size, "slot-%llu-read-failed", static_cast<unsigned long long>(index));
      return false;
    }
    char slot_reason[64] = {};
    if (!slot_class_ok(pointer, slot_reason, sizeof(slot_reason))) {
      std::snprintf(reason, reason_size, "slot-%llu:%s", static_cast<unsigned long long>(index), slot_reason);
      return false;
    }
  }
  *container_out = container;
  return true;
}

// ===========================================================================
// task-65: authoritative `om` enumeration (task-56 ruling) + per-field checks.
//
// Every read below carries its own self-consistency check; a field that fails
// one is reported as null WITH a reason. No write, no unlocated anchor, and the
// only engine call is the read-only component vtable type getter
// ((*(comp+0x00)+0x20))(comp) == 2, which is part of the mandated triple check.
// ===========================================================================
// Defined below (Android cr_replay_probe.cpp:3396-3427); declared here so the
// projectile decode resolves its three own-vector references in place instead
// of leaving them to a post-collect pass that cannot prove the 0xb0 bound.
void resolve_runtime_reference(std::uint64_t address, std::uint64_t objects, std::int32_t object_count,
                               ObservedReference *out);

void validate_object_live(std::uint64_t object, std::uint64_t objects, std::int32_t object_count,
                          EntityRecord *record) {
  // task-66: keep the address so the atomic encoder can read the dataGlobalId
  // candidate and walk every component slot without re-resolving the object.
  record->address = object;
  // --- vptr / class ---------------------------------------------------------
  std::uint64_t vptr = 0;
  if (!read_u64(object, &vptr) || vptr == 0) {
    add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "vptr-unreadable");
    std::snprintf(record->class_reason, sizeof(record->class_reason), "vptr-unreadable");
  } else {
    record->vptr = vptr;
    record->vptr_ok = true;
    std::int64_t vptr_offset = 0;
    record->vptr_in_image = image_offset_plausible(vptr, &vptr_offset);
    if (test_overrides_armed()) {
      record->test_only_vtable = true;
      record->class_offset_ok = true;
      if (record->vptr_in_image) record->class_vptr_offset = vptr_offset;
    } else if (record->vptr_in_image) {
      record->class_offset_ok = true;
      record->class_vptr_offset = vptr_offset;
    } else {
      add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "vptr-outside-engine-image");
      std::snprintf(record->class_reason, sizeof(record->class_reason), "vptr-outside-engine-image");
    }
  }

  // --- identity / position --------------------------------------------------
  std::int32_t local_gap = 0;
  if (read_anchor_i32(object, kLiveNativeId, &record->native_object_id, record->invalid_reasons,
                      sizeof(record->invalid_reasons), "nativeObjectId")) {
    record->native_id_ok = true;
  }
  if (read_anchor_i32(object, kLiveOwner, &record->owner, record->invalid_reasons,
                      sizeof(record->invalid_reasons), "owner")) {
    record->owner_ok = record->owner == 0 || record->owner == 1;
    if (!record->owner_ok) add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "owner-not-0-or-1");
  }
  const bool x_ok = read_anchor_i32(object, kLiveX, &record->x, record->invalid_reasons,
                                    sizeof(record->invalid_reasons), "x");
  const bool y_ok = read_anchor_i32(object, kLiveY, &record->y, record->invalid_reasons,
                                    sizeof(record->invalid_reasons), "y");
  (void)local_gap;
  if (x_ok && y_ok) {
    if (record->x < 0 || record->x > kArenaMaxX || record->y < 0 || record->y > kArenaMaxY) {
      add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "position-out-of-arena");
      std::snprintf(record->position_reason, sizeof(record->position_reason), "position-out-of-arena");
    } else {
      record->position_ok = true;
    }
  }

  // --- components[2] hitpoints: the mandated TRIPLE check -------------------
  std::int32_t capacity = 0;
  std::int32_t count = 0;
  std::uint64_t slot_index = 0;
  const char *gap = "";
  if (!anchor_value(kLiveHitpointSlot, &slot_index, &gap)) {
    std::snprintf(record->hp_reason, sizeof(record->hp_reason), "hitpoint-slot-anchor-missing");
  } else if (!read_anchor_i32(object, kLiveComponentsCap, &capacity, record->invalid_reasons,
                              sizeof(record->invalid_reasons), "componentsCap") ||
             !read_anchor_i32(object, kLiveComponentsCount, &count, record->invalid_reasons,
                              sizeof(record->invalid_reasons), "componentsCount")) {
    std::snprintf(record->hp_reason, sizeof(record->hp_reason), "components-meta-unreadable");
  } else if (!record->test_only_vtable && record->class_offset_ok &&
             (record->class_vptr_offset == 0x1423740 || record->class_vptr_offset == 0x1422e00) && capacity == 0 && count == 0) {
    // Spell ctor607450 also calls base61d32c; only verified empty-component classes qualify.
    // Android retains identity/position and emits a null HP pair in this case.
    record->hp_absent_verified = true;
    record->component_capacity = 0;
    record->component_count = 0;
    std::snprintf(record->hp_reason, sizeof(record->hp_reason),
                  "verified native class has empty component vector");
  } else if (capacity < 0 || count <= 0 || slot_index >= static_cast<std::uint64_t>(count) ||
             slot_index >= static_cast<std::uint64_t>(capacity)) {
    add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "components-count-out-of-range");
    std::snprintf(record->hp_reason, sizeof(record->hp_reason), "components-count-out-of-range count=%d->%d slot=%llu",
                  count, capacity, static_cast<unsigned long long>(slot_index));
  } else {
    std::uint64_t components_pointer = 0;
    std::uint64_t components_off = 0;
    if (!anchor_value(kLiveComponents, &components_off, &gap) ||
        !read_u64(object + components_off, &components_pointer) || components_pointer == 0) {
      add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "components-array-unreadable");
      std::snprintf(record->hp_reason, sizeof(record->hp_reason), "components-array-unreadable");
    } else {
      // Temporary exact class identification, no virtual invocation.
      for (int which = 0; which < 2; ++which) {
        const int slot = which == 0 ? 0 : 3;
        std::uint64_t ptr = 0, owner = 0, vp = 0, getter = 0;
        if (slot < count && slot < capacity &&
            read_u64(components_pointer + static_cast<std::uint64_t>(slot) * 8, &ptr) && ptr != 0 &&
            read_u64(ptr + 0x08, &owner) && owner == object &&
            read_u64(ptr, &vp) && image_offset_plausible(vp, &record->auxiliary_vptr[which]) &&
            read_u64(vp + 0x20, &getter)) {
          image_offset_plausible(getter, &record->auxiliary_getter[which]);
          // CU-000409: the Android predicate takes the expected slide-free
          // vtable offset as a parameter; do not compare a literal inline.
          const bool exact_component_class = vtable_offset_is(ptr, which == 0 ? 0x14288e8 : 0x1428870);
          if (which == 0 && exact_component_class &&
              record->auxiliary_getter[0] == 0x646758) {
            record->target_reference_read = read_u64(ptr + 0x10, &record->target_reference_address);
            std::int32_t stage = 0;
            if (read_absolute_i32(ptr + 0x20, &stage) && stage >= 0 && stage <= 255) {
              record->attack_stage_ok = true;
              record->attack_stage = stage;
            }
          }
          bool slot_three_type = false;
          if (which == 1) {
            std::uint64_t slot_type = 0;
            const char *type_reason = "";
            slot_three_type = call_at(getter, CallShape::kU64OneArg, ptr, 0, &slot_type, &type_reason) &&
                              slot_type == 3;
          }
          // Android read_native_type_three_state gates on slot-3 engine_type == 3,
          // not on an exact vtable class. Keep the exact-build fast path and add
          // the original type predicate for any other type-3 component.
          if (which == 1 && ((exact_component_class && record->auxiliary_getter[1] == 0x643f44) ||
                             slot_three_type)) {
            std::uint64_t entries = 0;
            std::int32_t cap = 0, used = 0, invisible = 0;
            if (read_u64(ptr + 0x18, &entries) &&
                read_absolute_i32(ptr + 0x20, &cap) &&
                read_absolute_i32(ptr + 0x24, &used) &&
                read_absolute_i32(ptr + 0x34, &invisible) && invisible >= 0 && invisible <= used &&
                used >= 0 && cap >= used && cap <= 64 && (used == 0 || entries != 0)) {
              record->effects_header_ok = true;
              record->invisible_count_ok = true;
              record->invisible_count = invisible;
              record->effects_count = used;
              record->effects_children_ok = true;
              for (std::int32_t effect_index = 0; effect_index < used; ++effect_index) {
                ObservedEffect &effect = record->effects[effect_index];
                std::uint64_t child = 0, buff = 0, buff_vp = 0, name_getter = 0;
                std::int64_t buff_rva = 0, getter_rva = 0;
                if (!read_u64(entries + static_cast<std::uint64_t>(effect_index) * 8, &child) || child == 0 ||
                    !read_absolute_i32(child + 8, &effect.remaining_ms) || effect.remaining_ms < -1 ||
                    !read_u64(child + 0x18, &buff) || buff == 0 || !read_u64(buff, &buff_vp) ||
                    !image_offset_plausible(buff_vp, &buff_rva) || buff_rva != 0x1408940 ||
                    !read_u64(buff_vp + 0x70, &name_getter) ||
                    !image_offset_plausible(name_getter, &getter_rva) || getter_rva != 0x4e0e30 ||
                    !read_u32(buff + 0x40, &effect.buff_global_id) || effect.buff_global_id == 0 ||
                    !read_bounded_effect_name_utf8(buff + 0x28, read_bytes, effect.name,
                                                  sizeof(effect.name), &effect.name_size) ||
                    !read_u64(child + 0x38, &effect.source_address)) {
                  record->effects_children_ok = false; break;
                }
              }

            }
          }

        }
      }
      std::uint64_t component = 0;
      if (!read_u64(components_pointer + slot_index * 8, &component) || component == 0) {
        add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "hitpoint-component-null");
        std::snprintf(record->hp_reason, sizeof(record->hp_reason), "hitpoint-component-null");
      } else {
        record->component_capacity = static_cast<std::uint32_t>(capacity);
        record->component_count = static_cast<std::uint32_t>(count);
        record->hitpoint_slot = static_cast<std::uint32_t>(slot_index);

        // (1) backlink: comp+0x08 == obj (full 64-bit pointer compare)
        std::uint64_t backlink_off = 0;
        std::uint64_t backlink = 0;
        if (anchor_value(kLiveBacklink, &backlink_off, &gap) && read_u64(component + backlink_off, &backlink) &&
            backlink == object) {
          record->backlink_ok = true;
        } else {
          add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "component-backlink-mismatch");
          std::snprintf(record->hp_reason, sizeof(record->hp_reason),
                        "component-backlink-mismatch got=0x%llx want=0x%llx",
                        static_cast<unsigned long long>(backlink), static_cast<unsigned long long>(object));
        }

        // (2) component vptr inside the image + (3) typeGetter == 2
        std::uint64_t component_vptr = 0;
        std::uint64_t getter_slot = 0;
        std::uint64_t expected_type = 0;
        if (!read_u64(component, &component_vptr) || component_vptr == 0) {
          add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "component-vptr-unreadable");
        } else if (!image_offset_plausible(component_vptr, nullptr) && !test_overrides_armed()) {
          add_reason(record->invalid_reasons, sizeof(record->invalid_reasons),
                     "component-vptr-outside-engine-image");
        } else if (!anchor_value(kLiveEngineTypeSlot, &getter_slot, &gap) ||
                   !anchor_value(kLiveEngineType, &expected_type, &gap)) {
          add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "engine-type-anchor-missing");
        } else {
          std::uint64_t getter = 0;
          std::uint64_t result = 0;
          const char *call_reason = "";
          if (!read_u64(component_vptr + getter_slot, &getter) || getter == 0) {
            add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "engine-type-getter-unreadable");
          } else if (!call_at(getter, CallShape::kU64OneArg, component, 0, &result, &call_reason)) {
            char text[96] = {};
            std::snprintf(text, sizeof(text), "engine-type-getter-call:%s", call_reason);
            add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), text);
          } else {
            image_offset_plausible(component_vptr, &record->hp_component_vptr_offset);
            image_offset_plausible(getter, &record->hp_type_getter_offset);
            record->engine_type = static_cast<std::int32_t>(result);
            if (static_cast<std::uint64_t>(record->engine_type) == expected_type) {
              record->engine_type_ok = true;
            } else {
              add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "engine-type-mismatch");
            }
          }
        }

        // Original config7ac -> 4e2978 -> ctor64b7e8/component2c,
        // ctor64b778 copies2c to28. Read only the observed exact HP class.
        if (record->backlink_ok && record->engine_type_ok &&
            record->hp_component_vptr_offset == 0x14289d8 &&
            record->hp_type_getter_offset == 0x64c100) {
          std::int32_t shield = 0, maximum = 0;
          if (read_absolute_i32(component + 0x28, &shield) &&
              read_absolute_i32(component + 0x2c, &maximum) &&
              maximum >= 0 && shield >= 0 && shield <= maximum) {
            record->shield_ok = true;
            record->shield_current = shield;
            record->shield_max = maximum;
          }
        }

        // hitpoints (only meaningful together with the triple check)
        std::int32_t hp = 0;
        std::int32_t max_hp = 0;
        if (read_anchor_i32(component, kLiveHp, &hp, record->hp_reason, sizeof(record->hp_reason), "hp") &&
            read_anchor_i32(component, kLiveMaxHp, &max_hp, record->hp_reason, sizeof(record->hp_reason), "maxHp")) {
          // CU-000112: the same pair must also come out of the standalone
          // Android reader (components[2] + backlink + vector-meta bounds).
          std::int32_t exact_hp = 0;
          std::int32_t exact_max_hp = 0;
          record->hp = hp;
          record->max_hp = max_hp;
          record->hp_equals_max_hp = hp == max_hp;
          if (!read_hitpoints(object, &exact_hp, &exact_max_hp) || exact_hp != hp || exact_max_hp != max_hp) {
            add_reason(record->invalid_reasons, sizeof(record->invalid_reasons),
                       "hitpoint-component-read-mismatch");
            std::snprintf(record->hp_reason, sizeof(record->hp_reason), "hitpoint-component-read-mismatch");
          } else if (hp < 0 || max_hp <= 0 || hp > max_hp) {
            add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "hp-out-of-range");
          } else {
            record->hp_ok = true;
          }
        }
      }
    }
  }
  record->components_ok = record->backlink_ok && record->engine_type_ok;

  // Complete component inventory is sampled here, in the ONE collect boundary.
  // CU-000058: one bounded 0x9c identity read; a zero nativeObjectId fails
  // here, and index/secondary come from the same read.
  EntityNativeIdentityView raw_identity = {};
  if (read_native_entity_identity(object, &raw_identity)) {
    if (record->native_id_ok && static_cast<std::uint32_t>(record->native_object_id) != raw_identity.native_object_id) {
      // The anchor read and the raw identity read disagree; neither may be
      // silently preferred.
      add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "native-id-anchor-mismatch");
    } else {
      record->raw_identity_valid = true;
      record->native_object_index = raw_identity.object_index;
      record->native_secondary_index = raw_identity.secondary_index;
    }
  } else {
    add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "native-identity-invalid");
  }
  std::uint64_t all_components = 0;
  if (capacity >= 0 && count >= 0 && count <= capacity && capacity <= 64 &&
      read_u64(object + 0x18, &all_components) && (count == 0 || all_components != 0)) {
    record->inventory_valid = true;
    record->inventory_count = static_cast<std::uint32_t>(count);
    record->inventory_capacity = static_cast<std::uint32_t>(capacity);
    for (std::int32_t ci=0;ci<count;++ci) {
      ObservedComponent &c = record->inventory[ci]; std::uint64_t ptr=0,vp=0,back=0,getter=0;
      if (!read_u64(all_components + static_cast<std::uint64_t>(ci)*8,&ptr)) { record->inventory_valid=false; break; }
      if (ptr==0) continue;
      c.present=true; c.backlink_ok=read_u64(ptr+8,&back) && back==object;
      c.vtable_ok=read_u64(ptr,&vp) && image_offset_plausible(vp,&c.vtable_rva);
      c.getter_ok=c.vtable_ok && read_u64(vp+0x20,&getter) && image_offset_plausible(getter,&c.getter_rva);
      std::uint32_t instruction=0,next=0;
      // Decode only a complete pure `movz w0,#constant; ret`. Never invoke an unknown virtual.
      if (c.getter_ok && read_u32(getter,&instruction) && read_u32(getter+4,&next) &&
          (instruction & 0xffe0001fU)==0x52800000U && next==0xd65f03c0U) {
        const std::int32_t type=static_cast<std::int32_t>((instruction>>5)&0xffffU);
        if (type<=31) { c.engine_type=type; c.type_ok=c.backlink_ok; }
      }
    }
  }
  // --- cardId: the engine's -1 sentinel ------------------------------------
  // Preserve the native signed value. Towers return -1; deployed cards return
  // their actual IDs. Never replace a successfully read ID with a sentinel.
  std::int32_t card_raw = 0;
  if (read_anchor_i32(object, kLiveCardId, &card_raw, record->card_id_reason, sizeof(record->card_id_reason),
                      "cardId")) {
    record->card_id_ok = true;
    record->card_id = card_raw;
    record->card_id_raw = card_raw;
    record->card_id_is_sentinel = card_raw == kCardIdSentinel;
    record->card_id_reason[0] = '\0';
  } else {
    record->card_id_unavailable = true;
    record->card_id = kCardIdSentinel;
  }

  // Source-corresponding independent coordinate pair, never a position mirror.
  // Native writer61d9bc stores84/88; setters61d9c8/61d9ec write7c/80.
  if (!record->test_only_vtable && record->class_offset_ok &&
      (record->class_vptr_offset == 0x1423000 ||
       record->class_vptr_offset == 0x1423c08 ||
       record->class_vptr_offset == 0x1423740 ||
        record->class_vptr_offset == 0x1422e00)) {
    std::uint64_t optional_queue = 0, optional_entries = 0;
    record->optional_queue_read = read_u64(object + 0x28, &optional_queue);
    record->optional_queue_null = record->optional_queue_read && optional_queue == 0;
    if (record->optional_queue_read && optional_queue != 0) {
      record->optional_queue_header_read = read_u64(optional_queue + 0x50, &optional_entries) &&
          read_absolute_i32(optional_queue + 0x58, &record->optional_queue_capacity) &&
          read_absolute_i32(optional_queue + 0x5c, &record->optional_queue_count) &&
          record->optional_queue_count >= 0 && record->optional_queue_capacity >= record->optional_queue_count &&
          record->optional_queue_capacity <= 256 && (record->optional_queue_count == 0 || optional_entries != 0);
    }
    if (record->optional_queue_null) {
      record->optional_queue_scan_complete = true;
      for (int kind = 0; kind < 3; ++kind) record->optional_runtime_not_applicable[kind] = true;
    } else if (record->optional_queue_header_read) {
      bool found[3] = {}; bool complete = true;
      const std::int64_t expected[3] = {0x1425ef0, 0x1424df0, 0x1426208};
      for (std::int32_t ri = 0; ri < record->optional_queue_count; ++ri) {
        std::uint64_t rt = 0, rt_vp = 0; std::int64_t rva = 0;
        if (!read_u64(optional_entries + static_cast<std::uint64_t>(ri) * 8, &rt) || rt == 0 ||
            !read_u64(rt, &rt_vp) || !image_offset_plausible(rt_vp, &rva)) { complete = false; break; }
        for (int kind = 0; kind < 3; ++kind) if (rva == expected[kind]) found[kind] = true;
      }
      record->optional_queue_scan_complete = complete;
      for (int kind = 0; kind < 3; ++kind) record->optional_runtime_not_applicable[kind] = complete && !found[kind];
    }
    if (record->optional_queue_header_read) {
      for (std::int32_t ri = 0; ri < record->optional_queue_count && ri < 8; ++ri) {
        std::uint64_t rt = 0, rt_vp = 0;
        if (!read_u64(optional_entries + static_cast<std::uint64_t>(ri) * 8, &rt) || rt == 0 || !read_u64(rt, &rt_vp) ||
            !image_offset_plausible(rt_vp, &record->optional_runtime_vptr_candidates[ri])) break;
        // Action-owned runtime: the queue already gives us the runtime object
        // and its data pointer. Retain only the exact action data classes and
        // the DashingAttackChain state/index.
        if (!record->action_runtime.present) {
          std::uint64_t action_data = 0;
          if (read_u64(rt + 0x18, &action_data) && action_data != 0) {
            // CU-000431: the Android identity reader (bounded 0x44, name@0x28,
            // gid@0x40, vtable lower-bounded by the image base) replaces the
            // inline decode; the exact action classes stay the acceptance gate.
            ActionMovementIdentity identity = {};
            if (read_action_movement_identity(action_data, &identity) && identity.action_data_global_id != 0 &&
                (identity.action_class_vtable_offset == 0x188DAF8 ||
                 identity.action_class_vtable_offset == 0x1895120)) {
              ObservedActionRuntime &action = record->action_runtime;
              action.present = true;
              action.runtime_vptr_offset = record->optional_runtime_vptr_candidates[ri];
              action.runtime_vptr_ok = true;
              action.data_vptr_offset = identity.action_class_vtable_offset;
              action.data_vptr_ok = true;
              action.data_global_id = identity.action_data_global_id;
              action.data_global_id_ok = true;
              std::snprintf(action.name, sizeof(action.name), "%s", identity.action_name);
              std::uint32_t action_state = 0, action_chain = 0;
              if (record->optional_runtime_vptr_candidates[ri] == 0x189ECA0 && read_u32(rt + 0x60, &action_state) &&
                  read_u32(rt + 0x64, &action_chain)) {
                action.state = static_cast<std::int32_t>(action_state);
                action.chain_index = static_cast<std::int32_t>(action_chain);
                action.state_known = true;
                action.chain_index_known = true;
              }
            }
          }
        }
        if (record->optional_runtime_vptr_candidates[ri] == 0x1425000 || record->optional_runtime_vptr_candidates[ri] == 0x1428558) {
          std::uint64_t data_candidate = 0, data_vptr = 0, class_getter = 0; std::int32_t name_size = 0;
          if (read_u64(rt + 0x18, &data_candidate) && data_candidate != 0 && read_u64(data_candidate, &data_vptr) &&
              read_u64(data_vptr + 0x70, &class_getter)) {
            image_offset_plausible(class_getter, &record->optional_runtime_data_getters[ri]);
            read_u32(data_candidate + 0x40, &record->optional_runtime_data_ids[ri]);
            read_bounded_effect_name_utf8(data_candidate + 0x28, read_bytes, record->optional_runtime_data_names[ri],129,&name_size);
          }
        }
        ++record->optional_runtime_candidates_read;
      }
    }
    ObservedEntityResource &resource = record->resource;
    const std::uint64_t resource_image_base = image_base_if_located();
    if (record->class_vptr_offset != 0x1423000) {
      resource.not_applicable = true;
    } else {
      // Original3537-3578; native producer:60a944/948 +60a9c0/e8.
      unsigned char entity[0x1f4] = {}, data[0x718] = {}, ability[0x10c] = {};
      std::uint64_t character_data=0, ability_data=0, vptr=0;
      if (read_bytes(object,entity,sizeof(entity))) {
        std::memcpy(&character_data,entity+0x48,sizeof(character_data));
        if (character_data && read_bytes(character_data,data,sizeof(data))) {
          std::memcpy(&ability_data,data+0x710,sizeof(ability_data));
          record->resource_ability_pointer_read = true;
          record->resource_ability_pointer_null = ability_data == 0;
          if (!ability_data) resource.not_applicable = true;
          else if (resource_image_base != 0 && read_u64(ability_data,&vptr)) {
            resource.ability_class_read = true;
            resource.ability_vptr_offset = vptr >= resource_image_base ? vptr-resource_image_base : 0;
            resource.ability_class_matches = resource.ability_vptr_offset == 0x1408830;
            if (!resource.ability_class_matches) resource.not_applicable = true;
            else if (read_bytes(ability_data,ability,sizeof(ability))) {
              resource.parameters_read = true;
              std::memcpy(&resource.base_raw,ability+0x104,4);
              std::memcpy(&resource.limit_raw,ability+0x108,4);
              if (resource.base_raw <= 0 || resource.limit_raw <= resource.base_raw) {
                resource.not_applicable = true;
              } else {
                resource.capacity_raw = resource.limit_raw-resource.base_raw;
                std::memcpy(&resource.current_raw,entity+0x1f0,4);
                resource.valid = resource.current_raw >= 0 && resource.current_raw <= resource.capacity_raw;
              }
            }
          }
          // An unreadable non-null pointer stays Invalid, not fabricated absence.
        }
      }
    }
    record->resource_not_applicable = resource.not_applicable;
    record->projectile.not_applicable = record->class_vptr_offset != kProjectileClassVtableOffset;
    record->projectile_status = ObservedProjectileReadStatus::NotApplicable;
    if (!record->projectile.not_applicable) {
      ObservedProjectile &p = record->projectile;
      p.drag_stage = -1; // EntityRecord scratch is zeroed, so explicitly restore the original no-drag sentinel.
      record->projectile_status = ObservedProjectileReadStatus::Invalid;
      // CU-000088: class + kind-getter identity + getter(object) == 4, with the
      // Android readable bound (drag-stage byte + 1) in the same predicate.
      if (validate_exact_game_object_kind(object, kProjectileDragStageOffset + sizeof(std::uint8_t),
                                          kProjectileClassVtableOffset, kProjectileKindGetterOffset, 4)) {
        std::uint64_t data = 0;
        std::int32_t drag_speed = 0, data_global_id = 0;
        std::uint8_t terminal = 0, drag = 0;
        // CU-000478: objectData@0x48 behind the Android readability precondition,
        // then the Android data-object bound (dragBackSpeed@0x1b0 + 4).
        data = remaining_object_data(object);
        bool valid = data != 0 && entity_range_is_readable(data, kProjectileDataMinimumBytes);
        if (valid) {
          // CU-000089: Android cr_replay_probe.cpp:3489-3492 reads the LogicData
          // type through the engine type getter (PF_X proved, type_getter(data) ==
          // 0x0a -> Invalid otherwise), not through data+0x10 -> table+0x84.
          // call_at refuses a non-executable target, matching the PF_X gate.
          EngineImage image;
          std::memset(&image, 0, sizeof(image));
          engine_image(&image);
          const std::uint64_t type_getter =
              image.located ? image.base + static_cast<std::uint64_t>(kLogicDataTypeGetterOffset) : 0;
          std::uint64_t type_value = 0;
          const char *type_reason = "";
          valid = type_getter != 0 &&
                  call_at(type_getter, CallShape::kU64OneArg, data, 0, &type_value, &type_reason) &&
                  static_cast<std::int32_t>(type_value) == 0x0a;
        }
        valid = valid && read_absolute_i32(data + 0x1b0, &drag_speed) &&
                     // CU-000479: dataGlobalId@0x40, zero is a failure.
                     remaining_data_global_id(data, &data_global_id) &&
                     read_u64(object + 0x100, &p.refs[0].address) && read_u64(object + 0x108, &p.refs[1].address) &&
                     read_u64(object + 0x110, &p.refs[2].address);
        if (valid) {
          // CU-000089: Android cr_replay_probe.cpp:3500-3506 resolves the three
          // references inside read_native_projectile_state over the SAME raw
          // object vector: exact pointer + 0xb0 readable + identity unique.
          // Resolving here, before any validated/resolved report, replaces the
          // post-collect pass that matched a captured member and skipped 0xb0.
          resolve_runtime_reference(p.refs[0].address, objects, object_count, &p.refs[0]);
          resolve_runtime_reference(p.refs[1].address, objects, object_count, &p.refs[1]);
          resolve_runtime_reference(p.refs[2].address, objects, object_count, &p.refs[2]);
        }
        valid = valid && read_absolute_i32(object + 0x120, &p.destination_x) &&
          read_absolute_i32(object + 0x124,&p.destination_y) && read_u8(object + 0x170,&terminal) && terminal <= 1;
        p.terminal = terminal != 0;
        if (valid && drag_speed > 0) {
          valid = read_u8(object + 0x189, &drag) && drag <= 1;
          p.drag_stage = static_cast<std::int32_t>(drag);
        }
        p.valid = valid;
        p.data_global_id = static_cast<std::uint32_t>(data_global_id);
        if (valid) record->projectile_status = ObservedProjectileReadStatus::Valid;
      }
      if (record->projectile_status == ObservedProjectileReadStatus::Invalid) {
        // Android returns Invalid (not "not a projectile") for a same-class
        // object whose projectile data fails; the collect must not hide that.
        add_reason(record->invalid_reasons, sizeof(record->invalid_reasons), "projectile-invalid");
      }
    }
    char target_reason[64] = {};
    record->target_position_ok =
        read_anchor_i32(object, "kEntityTargetXFieldOffset", &record->target_x,
                        target_reason, sizeof(target_reason), "targetX") &&
        read_anchor_i32(object, "kEntityTargetYFieldOffset", &record->target_y,
                        target_reason, sizeof(target_reason), "targetY");
  }

  // Native ctor61d32c/60a75c, consumer613f08 and getter500d0c.
  // King ctor6243b0 calls60a75c; projectile ctor617b68 calls61d32c.
  // Restrict to these proven classes; cross-check the original table type.
  std::uint64_t data_off=0,global_off=0,data=0,table=0;
  std::int32_t gid=0,type=0,form=-1;const char *gid_gap="";
  const bool known=!record->test_only_vtable && record->class_offset_ok &&
      (record->class_vptr_offset==0x1423000 || record->class_vptr_offset==0x1423c08 || record->class_vptr_offset==0x1423740 || record->class_vptr_offset==0x1422e00);
  const bool pointer_read=known && anchor_value(kDataGlobalId,&data_off,&gid_gap) && anchor_value(kLogicDataGlobalId,&global_off,&gid_gap) && read_u64(object+data_off,&data);
  const bool gid_read=pointer_read && data && read_absolute_i32(data+global_off,&gid);
  const bool type_read=gid_read && read_u64(data+0x10,&table) && table && read_absolute_i32(table+0x84,&type);
  // CardForm metadata2a8 is NOT the Character config layout. Never dereference it here.
  const bool form_read=false;
  if(known && gid_read && gid>0 && type_read && type>0 && (gid/1000000==type || (record->class_vptr_offset==0x1423000 && type==34 && gid/1000000==139))){record->data_global_id_ok=true;record->data_global_id=gid;}
  // Diagnostic evidence only; acceptance conditions above are unchanged.
  std::snprintf(record->data_global_id_reason,sizeof(record->data_global_id_reason),"known=%d ptrRead=%d gidRead=%d typeRead=%d gid=%d type=%d formRead=%d form=%d class=%llx",known,pointer_read,gid_read,type_read,gid,type,form_read,form,static_cast<unsigned long long>(record->class_vptr_offset));

  // CU-000058: the bounded 4-field identity read is part of the collect's own
  // acceptance, not a later enumeration's opinion (Android rich builders reject
  // the whole object when the identity read fails).
  record->validated = record->present && record->vptr_ok && record->class_offset_ok && record->raw_identity_valid &&
                      record->native_id_ok && record->owner_ok && record->position_ok &&
                      ((record->backlink_ok && record->engine_type_ok && record->hp_ok) ||
                       (record->hp_absent_verified && record->data_global_id_ok && record->target_position_ok)) &&
                      record->invalid_reasons[0] == '\0';
}

#include "phase_effective_observe_adapter.inc"

}  // namespace

// ===========================================================================
// Ported Android readers (cr_replay_probe.cpp / *_runtime_telemetry.inc).
// Defined outside the anonymous namespace so the declarations in the header
// are the same entities other owners can link against.
// ===========================================================================

bool read_native_entity_identity(std::uint64_t object, EntityNativeIdentityView *result) {
  if (object == 0 || result == nullptr) return false;
  if (!entity_range_is_readable(object, kEntityIdentityReadableBytes)) return false;
  *result = {};
  std::uint32_t native_object_id = 0;
  if (!read_u32(object + kEntityNativeObjectIdOffset, &native_object_id) || native_object_id == 0) {
    // Android :1969-1972 rejects a zero id HERE, not at a later enumeration.
    return false;
  }
  result->native_object_id = native_object_id;
  std::uint32_t owner = 0;
  std::uint32_t object_index = 0;
  std::uint32_t secondary_index = 0;
  if (!read_u32(object + kEntityOwnerOffset, &owner) ||
      !read_u32(object + kEntityObjectIndexOffset, &object_index) ||
      !read_u32(object + kEntitySecondaryIndexOffset, &secondary_index)) {
    return false;
  }
  result->owner = static_cast<std::int32_t>(owner);
  result->object_index = static_cast<std::int32_t>(object_index);
  result->secondary_index = static_cast<std::int32_t>(secondary_index);
  return true;
}

bool native_object_id_is_unique_in_vector(std::uint64_t object, std::uint64_t object_vector,
                                          std::int32_t object_count, std::uint32_t native_object_id) {
  if (object == 0 || object_vector == 0 || object_count < 0 || native_object_id == 0) return false;
  std::int32_t pointer_matches = 0;
  std::int32_t id_matches = 0;
  for (std::int32_t slot = 0; slot < object_count; ++slot) {
    std::uint64_t candidate = 0;
    if (!read_u64(object_vector + static_cast<std::uint64_t>(slot) * sizeof(std::uint64_t), &candidate)) {
      return false;
    }
    if (candidate == 0) continue;
    // Android checks the candidate's 0x0c window before reading id@0x08.
    if (!entity_range_is_readable(candidate, kEntityNativeObjectIdOffset + sizeof(std::uint32_t))) return false;
    std::uint32_t candidate_id = 0;
    if (!read_u32(candidate + kEntityNativeObjectIdOffset, &candidate_id) || candidate_id == 0) return false;
    pointer_matches += candidate == object ? 1 : 0;
    id_matches += candidate_id == native_object_id ? 1 : 0;
  }
  return pointer_matches == 1 && id_matches == 1;
}

bool validate_exact_game_object_kind(std::uint64_t object, std::size_t readable_size,
                                     std::int64_t expected_vtable_offset,
                                     std::int64_t expected_getter_offset, std::int32_t expected_kind) {
  if (object == 0 || expected_vtable_offset == 0 || expected_getter_offset == 0) return false;
  if (!entity_range_is_readable(object, readable_size)) return false;
  std::uint64_t vtable = 0;
  std::int64_t vtable_offset = 0;
  if (!read_u64(object, &vtable) || vtable == 0 || !image_offset_plausible(vtable, &vtable_offset) ||
      vtable_offset != expected_vtable_offset) {
    return false;
  }
  // Android cr_replay_probe.cpp:3439-3440 requires
  // libg_address_has_segment_flags(vtable, 0x18, PF_R) after the exact vtable
  // comparison. Prove the same mapping property on iOS: the region holding the
  // vtable must be readable AND the full kind-getter slot (0x18 bytes) must be
  // readable in this process.
  bool vtable_mapped = false, vtable_readable = false;
  if (!address_region_facts(vtable, &vtable_mapped, &vtable_readable, nullptr, nullptr) || !vtable_readable ||
      !entity_range_is_readable(vtable, 0x18)) {
    return false;
  }
  std::uint64_t getter = 0;
  std::int64_t getter_offset = 0;
  if (!read_u64(vtable + kKindGetterVtableOffset, &getter) || getter == 0 ||
      !image_offset_plausible(getter, &getter_offset) || getter_offset != expected_getter_offset) {
    return false;
  }
  // Android additionally requires PF_X for the getter. call_at refuses a
  // non-executable target, but keep the explicit mapping proof so the body
  // states the same predicate instead of relying on a helper side effect.
  bool getter_mapped = false, getter_executable = false;
  if (!address_region_facts(getter, &getter_mapped, nullptr, nullptr, &getter_executable) ||
      !getter_executable) {
    return false;
  }
  std::uint64_t kind = 0;
  const char *call_reason = "";
  if (!call_at(getter, CallShape::kU64OneArg, object, 0, &kind, &call_reason)) return false;
  return static_cast<std::int32_t>(kind) == expected_kind;
}

bool read_hitpoints(std::uint64_t object, std::int32_t *hitpoints, std::int32_t *maximum_hitpoints) {
  if (object == 0 || hitpoints == nullptr || maximum_hitpoints == nullptr) return false;
  std::uint64_t components = 0;
  std::uint32_t capacity_raw = 0;
  std::uint32_t count_raw = 0;
  if (!read_u64(object + kEntityComponentsOffset, &components) ||
      !read_u32(object + kEntityComponentsCapacityOffset, &capacity_raw) ||
      !read_u32(object + kEntityComponentsCountOffset, &count_raw)) {
    return false;
  }
  const std::int32_t capacity = static_cast<std::int32_t>(capacity_raw);
  const std::int32_t count = static_cast<std::int32_t>(count_raw);
  if (count < 0 || capacity < count || capacity > kMaxObjectComponents ||
      (count != 0 && components == 0)) {
    return false;
  }
  if (count <= kHitpointComponentSlot) return false;
  std::uint64_t component = 0;
  if (!read_u64(components + static_cast<std::uint64_t>(kHitpointComponentSlot) * sizeof(std::uint64_t),
                &component) ||
      component == 0) {
    return false;
  }
  std::uint64_t backlink = 0;
  if (!read_u64(component + kComponentBacklinkOffset, &backlink) || backlink != object) return false;
  std::uint32_t hp_raw = 0;
  std::uint32_t max_raw = 0;
  if (!read_u32(component + kComponentHpOffset, &hp_raw) ||
      !read_u32(component + kComponentMaxHpOffset, &max_raw)) {
    return false;
  }
  *hitpoints = static_cast<std::int32_t>(hp_raw);
  *maximum_hitpoints = static_cast<std::int32_t>(max_raw);
  return *maximum_hitpoints >= 0;
}

bool vtable_offset_is(std::uint64_t object, std::int64_t expected_offset) {
  if (object == 0) return false;
  // Android visibility_runtime_vtable_is compares only vtable-base against the
  // parameter (no upper window), so this is base-bounded, not plausibility-bounded.
  EngineImage image;
  std::memset(&image, 0, sizeof(image));
  engine_image(&image);
  std::uint64_t vtable = 0;
  if (!image.located || !read_u64(object, &vtable) || vtable == 0 || vtable < image.base) return false;
  return static_cast<std::int64_t>(vtable - image.base) == expected_offset;
}

bool read_action_movement_identity(std::uint64_t action_data, ActionMovementIdentity *result) {
  if (action_data == 0 || result == nullptr) return false;
  if (!entity_range_is_readable(action_data, kActionDataMinimumBytes)) return false;
  *result = {};
  EngineImage image;
  std::memset(&image, 0, sizeof(image));
  engine_image(&image);
  std::uint64_t vtable = 0;
  if (!image.located || !read_u64(action_data, &vtable) || vtable < image.base) return false;
  result->action_class_vtable_offset = static_cast<std::int64_t>(vtable - image.base);
  std::int32_t name_size = 0;
  if (!read_bounded_effect_name_utf8(action_data + kActionDataNameOffset, read_bytes, result->action_name,
                                     sizeof(result->action_name), &name_size)) {
    return false;
  }
  result->action_name_size = name_size;
  std::uint32_t global_id = 0;
  if (!read_u32(action_data + kActionDataGlobalIdOffset, &global_id)) return false;
  result->action_data_global_id = global_id;
  return result->action_name_size != 0;
}

std::uint64_t remaining_object_data(std::uint64_t object) {
  if (!entity_range_is_readable(object, kObjectDataOffset + sizeof(void *))) return 0;
  std::uint64_t data = 0;
  return read_u64(object + kObjectDataOffset, &data) ? data : 0;
}

bool remaining_data_global_id(std::uint64_t data, std::int32_t *result) {
  if (result == nullptr || data == 0 ||
      !entity_range_is_readable(data, kLogicDataGlobalIdOffset + sizeof(std::uint32_t))) {
    return false;
  }
  std::uint32_t value = 0;
  if (!read_u32(data + kLogicDataGlobalIdOffset, &value) || value == 0) return false;
  *result = static_cast<std::int32_t>(value);
  return true;
}


std::uint32_t enumerate_entities(std::uint64_t manager, EntityRecord *out, std::uint32_t max_records,
                                 EntitySummary *summary) {
  if (out == nullptr || summary == nullptr || manager == 0) return 0;
  std::memset(out, 0, sizeof(EntityRecord) * max_records);
  std::memset(summary, 0, sizeof(*summary));
  summary->fixture = observe_fixture_enabled();

  std::uint64_t slot_count = 0;
  const char *gap = "";
  if (!anchor_value(kSlotCount, &slot_count, &gap) || slot_count == 0 || slot_count > kMaxEntitySlots) {
    std::snprintf(summary->enumeration_reason, sizeof(summary->enumeration_reason), "slot-count-unavailable");
    g_summary = *summary;
    g_entity_count = 0;
    return 0;
  }
  summary->slot_count = static_cast<std::uint32_t>(slot_count);

  std::uint64_t world_off = 0;
  if (!anchor_value(kManagerWorld, &world_off, &gap)) {
    std::snprintf(summary->enumeration_reason, sizeof(summary->enumeration_reason), "manager-world-offset-missing");
    g_summary = *summary;
    g_entity_count = 0;
    return 0;
  }
  std::uint64_t world = 0;
  if (!read_u64(manager + world_off, &world) || world == 0) {
    std::snprintf(summary->enumeration_reason, sizeof(summary->enumeration_reason), "world-pointer-unreadable");
    g_summary = *summary;
    g_entity_count = 0;
    return 0;
  }

  // task-51: try the five world candidates in order; adopt the first that yields
  // a valid six-slot container. Never fabricate: if none works, report null +
  // every candidate's failure reason.
  std::uint64_t container = 0;
  bool adopted = false;
  for (std::uint32_t index = 0; index < kEntryCandidateCount; ++index) {
    const EntryCandidate &candidate = kEntryCandidates[index];
    ++summary->candidates_tried;
    char reason[128] = {};
    std::uint64_t candidate_container = 0;
    if (candidate_container_ok(world, candidate, &candidate_container, reason, sizeof(reason))) {
      container = candidate_container;
      adopted = true;
      std::snprintf(summary->entry_used, sizeof(summary->entry_used), "%s", candidate.label);
      std::snprintf(summary->candidate_reason[index], sizeof(summary->candidate_reason[index]), "ok");
      break;
    }
    std::snprintf(summary->candidate_reason[index], sizeof(summary->candidate_reason[index]), "%s", reason);
  }
  std::uint64_t array_off = 0;
  if (!adopted) {
    char detail[96] = {};
    for (std::uint32_t index = 0; index < summary->candidates_tried; ++index) {
      detail[0] = '\0';
      std::snprintf(detail, sizeof(detail), "%s;%s=%s", index == 0 ? "no-candidate-yielded-a-valid-container" : "",
                    kEntryCandidates[index].label, summary->candidate_reason[index]);
      std::strncat(summary->enumeration_reason, detail, sizeof(summary->enumeration_reason) -
                                                             std::strlen(summary->enumeration_reason) - 1);
    }
    std::snprintf(summary->entry_used, sizeof(summary->entry_used), "none");
    g_summary = *summary;
    g_entity_count = 0;
    return 0;
  }
  if (!anchor_value(kTowerArray, &array_off, &gap)) {
    std::snprintf(summary->enumeration_reason, sizeof(summary->enumeration_reason), "tower-array-anchor-missing");
    g_summary = *summary;
    g_entity_count = 0;
    return 0;
  }
  summary->enumeration_ok = true;
  summary->container_vptr_ok = true;
  std::snprintf(summary->enumeration_reason, sizeof(summary->enumeration_reason), "ok(%s)", summary->entry_used);

  std::uint32_t written = 0;
  for (std::uint32_t index = 0; index < summary->slot_count && written < max_records; ++index) {
    EntityRecord &record = out[written];
    record.slot = index;
    std::uint64_t pointer = 0;
    if (!read_u64(container + array_off + static_cast<std::uint64_t>(index) * 8, &pointer)) {
      ++summary->slots_unreadable;
      add_reason(record.invalid_reasons, sizeof(record.invalid_reasons), "slot-read-failed");
      record.present = false;
      ++written;
      continue;
    }
    if (pointer == 0) {
      ++summary->slots_empty;
      add_reason(record.invalid_reasons, sizeof(record.invalid_reasons), "slot-empty");
      record.present = false;
      ++written;
      continue;
    }
    record.present = true;
    ++summary->slots_read;
    if (!image_offset_plausible(pointer, nullptr) && !test_overrides_armed()) {
      add_reason(record.invalid_reasons, sizeof(record.invalid_reasons), "slot-pointer-outside-engine-image");
    }
    validate_object(pointer, &record);
    if (record.validated) {
      ++summary->validated;
    } else if (test_overrides_armed()) {
      // TEST-ONLY diagnostics: never silent about why a slot was rejected.
      CRPROBE_LOGI("entity slot %u rejected: %s", record.slot,
                   record.invalid_reasons[0] != '\0' ? record.invalid_reasons : "(no reason)");
    }
    ++written;
  }
  if (!summary->enumeration_ok && written == 0) return 0;
  g_entity_count = written;
  for (std::uint32_t index = 0; index < written; ++index) g_entities[index] = out[index];
  g_summary = *summary;
  return written;
}

// ===========================================================================
// G-04: Android cr_replay_probe.cpp:3610-3708 (periodic attack modifier),
// 3784-3948 (capture runtime), 3986-4074 (threshold relocation).
// View layouts are in probe_native_runtime_views.h; the field offsets are the
// Android authority's and are confirmed on the iOS arm64 image (constructors
// and accessors listed in docs/campaign/_gapfill/gap_batches/G-04/verification.log).
// Reference resolution is the Android bounded resolver over the SAME captured
// record vector -- never a second enumeration.
// ===========================================================================
namespace {

constexpr std::int64_t kRtPeriodicVtable = 0x1425EF0;
constexpr std::int64_t kRtPeriodicDataVtable = 0x14154D8;
constexpr std::int64_t kRtCaptureVtable = 0x1424DF0;
constexpr std::int64_t kRtCaptureDataVtable = 0x1413258;
constexpr std::int64_t kRtThresholdVtable = 0x1426208;
constexpr std::int64_t kRtThresholdDataVtable = 0x1415928;

// Android cr_replay_probe.cpp:3396-3427 resolve_bounded_entity_reference.
// Scan the SAME object vector for the exact pointer, require the 0xb0 bounded
// readable range, then prove the identity is unique in that vector.
void resolve_runtime_reference(std::uint64_t address, std::uint64_t objects, std::int32_t object_count,
                               ObservedReference *out) {
  *out = {};
  if (address == 0) { out->validated = true; return; }
  if (objects == 0 || object_count < 0) return;
  for (std::int32_t slot = 0; slot < object_count; ++slot) {
    std::uint64_t pointer = 0;
    if (!read_u64(objects + static_cast<std::uint64_t>(slot) * 8, &pointer) || pointer != address ||
        !entity_range_is_readable(address, 0xb0)) continue;
    EntityNativeIdentityView identity = {};
    if (!read_native_entity_identity(address, &identity) ||
        !native_object_id_is_unique_in_vector(address, objects, object_count, identity.native_object_id)) return;
    out->address = address;
    out->validated = true;
    out->resolved = true;
    out->owner = identity.owner;
    out->native_id = identity.native_object_id;
    return;
  }
}

}  // namespace

NativePeriodicAttackModifierReadStatus read_native_periodic_attack_modifier_state(
    std::uint64_t object, std::uint64_t objects, std::int32_t object_count, NativePeriodicAttackModifierStateView *result) {
  using S = NativePeriodicAttackModifierReadStatus;
  const std::uint64_t base = image_base_if_located();
  if (object == 0 || objects == 0 || object_count < 0 || result == nullptr || base == 0 ||
      !entity_range_is_readable(object, 0x30)) return S::NotApplicable;
  *result = {};
  std::uint64_t queue = 0;
  if (!read_u64(object + 0x28, &queue) || queue == 0 || !entity_range_is_readable(queue, 0x60)) return S::NotApplicable;
  std::uint64_t runtimes = 0;
  std::int32_t runtime_capacity = 0, runtime_count = 0;
  if (!read_u64(queue + 0x50, &runtimes) || !read_absolute_i32(queue + 0x58, &runtime_capacity) ||
      !read_absolute_i32(queue + 0x5c, &runtime_count)) return S::Invalid;
  if (runtime_count < 0 || runtime_capacity < runtime_count || runtime_capacity > 256 ||
      (runtime_count != 0 && (runtimes == 0 ||
       !entity_range_is_readable(runtimes, static_cast<std::size_t>(runtime_count) * sizeof(void *))))) return S::Invalid;
  std::uint64_t modifier_runtime = 0;
  for (std::int32_t index = 0; index < runtime_count; ++index) {
    std::uint64_t candidate = 0, vptr = 0;
    if (!read_u64(runtimes + static_cast<std::uint64_t>(index) * 8, &candidate)) return S::Invalid;
    if (candidate == 0 || !entity_range_is_readable(candidate, sizeof(void *)) || !read_u64(candidate, &vptr) ||
        vptr != base + static_cast<std::uint64_t>(kRtPeriodicVtable)) continue;
    if (modifier_runtime != 0) return S::Invalid;
    modifier_runtime = candidate;
  }
  if (modifier_runtime == 0) return S::NotApplicable;
  std::uint64_t owner = 0, action_data = 0, action_vptr = 0;
  if (!entity_range_is_readable(modifier_runtime, 0x7c) || !read_u64(modifier_runtime + 0x20, &owner) ||
      owner != object) return S::Invalid;
  if (!read_u64(modifier_runtime + 0x18, &action_data) || action_data == 0 ||
      !entity_range_is_readable(action_data, 0x110) || !read_u64(action_data, &action_vptr) ||
      action_vptr != base + static_cast<std::uint64_t>(kRtPeriodicDataVtable)) return S::Invalid;
  std::uint8_t finished = 0;
  std::int32_t lifecycle_state = 0;
  if (!read_u8(modifier_runtime + 0x10, &finished) || !read_absolute_i32(modifier_runtime + 0x60, &lifecycle_state) ||
      finished > 1 || lifecycle_state < 0 || lifecycle_state > 2) return S::Invalid;
  if (finished != 0 || lifecycle_state == 0) return S::NotApplicable;
  std::uint32_t action_data_global_id = 0, source_native_object_id = 0;
  std::int32_t period = 0, added_damage = 0, linger_duration = 0, completed = 0, linger_remaining = 0;
  if (!read_u32(action_data + 0x40, &action_data_global_id) || !read_absolute_i32(action_data + 0xec, &period) ||
      !read_absolute_i32(action_data + 0x100, &added_damage) ||
      !read_absolute_i32(action_data + 0x108, &linger_duration) ||
      !read_absolute_i32(modifier_runtime + 0x70, &completed) ||
      !read_absolute_i32(modifier_runtime + 0x74, &linger_remaining) ||
      !read_u32(modifier_runtime + 0x78, &source_native_object_id)) return S::Invalid;
  if (action_data_global_id == 0 || period <= 0 || added_damage < 0 || linger_duration <= 0 || completed < 0 ||
      completed >= period || linger_remaining < 0 || linger_remaining > linger_duration ||
      source_native_object_id == 0 || (lifecycle_state == 1 && linger_remaining != 0) ||
      (lifecycle_state == 2 && linger_remaining == 0)) return S::Invalid;
  std::uint64_t source_pointer = 0;
  for (std::int32_t slot = 0; slot < object_count; ++slot) {
    std::uint64_t candidate = 0;
    if (!read_u64(objects + static_cast<std::uint64_t>(slot) * 8, &candidate) || candidate == 0) continue;
    EntityNativeIdentityView identity = {};
    if (read_native_entity_identity(candidate, &identity) && identity.native_object_id == source_native_object_id) {
      source_pointer = candidate;
      break;
    }
  }
  resolve_runtime_reference(source_pointer, objects, object_count, &result->source);
  if (!result->source.validated) return S::Invalid;
  result->action_data_global_id = action_data_global_id;
  const bool source_loss_boundary = lifecycle_state == 1 && !result->source.resolved;
  result->phase = lifecycle_state == 1 && !source_loss_boundary
                      ? core_replay_body::NativePeriodicAttackModifierPhase::SourceAlive
                      : core_replay_body::NativePeriodicAttackModifierPhase::SourceDeathLinger;
  result->period_attacks = period;
  result->completed_attacks = completed;
  result->added_damage_raw = added_damage;
  result->linger_duration_ms = linger_duration;
  result->linger_remaining_ms = source_loss_boundary ? linger_duration : linger_remaining;
  result->source_native_object_id = source_native_object_id;
  return S::Valid;
}
NativeCaptureRuntimeReadStatus read_native_capture_runtime_state(
    std::uint64_t object, std::uint64_t objects, std::int32_t object_count,
    NativeCaptureRuntimeStateView *result) {
  using S = NativeCaptureRuntimeReadStatus;
  const std::uint64_t base = image_base_if_located();
  if (object == 0 || objects == 0 || object_count < 0 || result == nullptr || base == 0 ||
      !entity_range_is_readable(object, 0x30)) return S::NotApplicable;
  *result = {};
  std::uint64_t queue = 0;
  if (!read_u64(object + 0x28, &queue) || queue == 0 || !entity_range_is_readable(queue, 0x60)) return S::NotApplicable;
  std::uint64_t runtimes = 0;
  std::int32_t runtime_capacity = 0, runtime_count = 0;
  if (!read_u64(queue + 0x50, &runtimes) || !read_absolute_i32(queue + 0x58, &runtime_capacity) ||
      !read_absolute_i32(queue + 0x5c, &runtime_count)) return S::Invalid;
  if (runtime_count < 0 || runtime_capacity < runtime_count || runtime_capacity > 256 ||
      (runtime_count != 0 && (runtimes == 0 ||
       !entity_range_is_readable(runtimes, static_cast<std::size_t>(runtime_count) * sizeof(void *))))) return S::Invalid;
  std::uint64_t capture_runtime = 0;
  for (std::int32_t index = 0; index < runtime_count; ++index) {
    std::uint64_t candidate = 0, vptr = 0;
    if (!read_u64(runtimes + static_cast<std::uint64_t>(index) * 8, &candidate)) return S::Invalid;
    if (candidate == 0 || !entity_range_is_readable(candidate, sizeof(void *)) || !read_u64(candidate, &vptr) ||
        vptr != base + static_cast<std::uint64_t>(kRtCaptureVtable)) continue;
    if (capture_runtime != 0) return S::Invalid;
    capture_runtime = candidate;
  }
  if (capture_runtime == 0) return S::NotApplicable;
  std::uint64_t owner = 0, action_data = 0, action_vptr = 0;
  if (!entity_range_is_readable(capture_runtime, 0xca) || !read_u64(capture_runtime + 0x20, &owner) ||
      owner != object) return S::Invalid;
  if (!read_u64(capture_runtime + 0x18, &action_data) || action_data == 0 ||
      !entity_range_is_readable(action_data, 0x234) || !read_u64(action_data, &action_vptr) ||
      action_vptr != base + static_cast<std::uint64_t>(kRtCaptureDataVtable)) return S::Invalid;
  std::uint32_t action_data_global_id = 0;
  std::int32_t capture_limit = 0, drag_delay = 0, capture_drag_time = 0, configured_cooldown = 0, grab_pause = 0,
               hit_frequency = 0;
  if (!read_u32(action_data + 0x40, &action_data_global_id) ||
      !read_absolute_i32(action_data + 0xf8, &capture_limit) ||
      !read_absolute_i32(action_data + 0x108, &drag_delay) ||
      !read_absolute_i32(action_data + 0x10c, &capture_drag_time) ||
      !read_absolute_i32(action_data + 0x114, &configured_cooldown) ||
      !read_absolute_i32(action_data + 0x168, &grab_pause) ||
      !read_absolute_i32(action_data + 0xf4, &hit_frequency)) return S::Invalid;
  if (action_data_global_id == 0 || capture_limit <= 0 ||
      capture_limit > kCaptureRuntimeMaximumConfiguredLimit || drag_delay < 0 || capture_drag_time < 0 ||
      grab_pause < 0 || configured_cooldown < 0 || hit_frequency <= 0) return S::Invalid;
  const std::int32_t *active_ids = nullptr;
  const std::int32_t *completed_ids = nullptr;
  const std::int32_t *elapsed_values = nullptr;
  std::int32_t active_count = 0, completed_count = 0, elapsed_count = 0;
  if (!core_replay_body::read_capture_i32_vector(reinterpret_cast<const void *>(capture_runtime), 0x60, 0x68, 0x6c,
                                                 kCaptureRuntimeMaximumVectorCapacity, &active_ids, &active_count) ||
      !core_replay_body::read_capture_i32_vector(reinterpret_cast<const void *>(capture_runtime), 0x70, 0x78, 0x7c,
                                                 kCaptureRuntimeMaximumVectorCapacity, &completed_ids,
                                                 &completed_count) ||
      !core_replay_body::read_capture_i32_vector(reinterpret_cast<const void *>(capture_runtime), 0x80, 0x88, 0x8c,
                                                 kCaptureRuntimeMaximumVectorCapacity, &elapsed_values,
                                                 &elapsed_count) ||
      active_count != elapsed_count || completed_count > active_count || active_count > capture_limit ||
      active_count > static_cast<std::int32_t>(kCaptureRuntimeMaximumTargets)) return S::Invalid;
  for (std::int32_t index = 0; index < active_count; ++index) {
    if (active_ids[index] <= 0 || elapsed_values[index] < 0) return S::Invalid;
    for (std::int32_t other = 0; other < index; ++other) {
      if (active_ids[other] == active_ids[index]) return S::Invalid;
    }
  }
  for (std::int32_t index = 0; index < completed_count; ++index) {
    bool found = false;
    for (std::int32_t active = 0; active < active_count; ++active) found = found || completed_ids[index] == active_ids[active];
    for (std::int32_t other = 0; other < index; ++other) {
      if (completed_ids[other] == completed_ids[index]) return S::Invalid;
    }
    if (completed_ids[index] <= 0 || !found) return S::Invalid;
  }
  std::int32_t cooldown_remaining = 0, hit_accumulator = 0;
  std::uint8_t completion_result = 0, first_capture_handled = 0;
  if (!read_absolute_i32(capture_runtime + 0xc0, &cooldown_remaining) ||
      !read_absolute_i32(capture_runtime + 0xc4, &hit_accumulator) ||
      !read_u8(capture_runtime + 0xc8, &completion_result) ||
      !read_u8(capture_runtime + 0xc9, &first_capture_handled)) return S::Invalid;
  if (cooldown_remaining < 0 || cooldown_remaining > configured_cooldown || hit_accumulator < 0 ||
      completion_result > 1 || first_capture_handled > 1) return S::Invalid;
  result->action_data_global_id = action_data_global_id;
  result->drag_delay_ms = drag_delay;
  result->grab_pause_ms = grab_pause;
  result->capture_drag_time_ms = capture_drag_time;
  result->configured_cooldown_ms = configured_cooldown;
  result->cooldown_remaining_ms = cooldown_remaining;
  result->hit_frequency_ms = hit_frequency;
  result->hit_accumulator_ms = hit_accumulator;
  result->completion_result_current_update = completion_result != 0;
  result->first_capture_handled = first_capture_handled != 0;
  result->target_count = active_count;
  for (std::int32_t index = 0; index < active_count; ++index) {
    NativeCaptureTargetStateView &target = result->targets[index];
    target.native_object_id = static_cast<std::uint32_t>(active_ids[index]);
    target.elapsed_ms = elapsed_values[index];
    std::uint64_t target_pointer = 0;
    for (std::int32_t slot = 0; slot < object_count; ++slot) {
      std::uint64_t candidate = 0;
      if (!read_u64(objects + static_cast<std::uint64_t>(slot) * 8, &candidate) || candidate == 0) continue;
      EntityNativeIdentityView identity = {};
      if (read_native_entity_identity(candidate, &identity) && identity.native_object_id == target.native_object_id) {
        target_pointer = candidate;
        break;
      }
    }
    if (target_pointer != 0) {
      resolve_runtime_reference(target_pointer, objects, object_count, &target.entity);
    }
    bool completed = false;
    for (std::int32_t completed_index = 0; completed_index < completed_count; ++completed_index) {
      completed = completed || completed_ids[completed_index] == active_ids[index];
    }
    if (!target.entity.validated || !target.entity.resolved) {
      target.phase = core_replay_body::NativeCaptureTargetPhase::ReleasePending;
    } else if (completed) {
      target.phase = core_replay_body::NativeCaptureTargetPhase::Contained;
    } else if (target.elapsed_ms < drag_delay) {
      target.phase = core_replay_body::NativeCaptureTargetPhase::AcquiredDelay;
      target.phase_budget_remaining_ms = drag_delay - target.elapsed_ms;
      target.phase_budget_remaining_known = true;
    } else if (target.elapsed_ms < drag_delay + grab_pause) {
      target.phase = core_replay_body::NativeCaptureTargetPhase::GrabPause;
      target.phase_budget_remaining_ms = drag_delay + grab_pause - target.elapsed_ms;
      target.phase_budget_remaining_known = true;
    } else {
      target.phase = core_replay_body::NativeCaptureTargetPhase::Dragging;
      const std::int32_t remaining = drag_delay + grab_pause + capture_drag_time - target.elapsed_ms;
      target.phase_budget_remaining_ms = remaining > 0 ? remaining : 0;
      target.phase_budget_remaining_known = true;
    }
  }
  return S::Valid;
}

NativeThresholdRelocationReadStatus read_native_threshold_relocation_state(
    std::uint64_t object, NativeThresholdRelocationStateView *result) {
  using S = NativeThresholdRelocationReadStatus;
  const std::uint64_t base = image_base_if_located();
  if (object == 0 || result == nullptr || base == 0 || !entity_range_is_readable(object, 0x120)) return S::NotApplicable;
  *result = {};
  std::uint64_t queue = 0;
  if (!read_u64(object + 0x28, &queue) || queue == 0 || !entity_range_is_readable(queue, 0x60)) return S::NotApplicable;
  std::uint64_t runtimes = 0;
  std::int32_t runtime_capacity = 0, runtime_count = 0;
  if (!read_u64(queue + 0x50, &runtimes) || !read_absolute_i32(queue + 0x58, &runtime_capacity) ||
      !read_absolute_i32(queue + 0x5c, &runtime_count)) return S::Invalid;
  if (runtime_count < 0 || runtime_capacity < runtime_count || runtime_capacity > 256 ||
      (runtime_count != 0 && (runtimes == 0 ||
       !entity_range_is_readable(runtimes, static_cast<std::size_t>(runtime_count) * sizeof(void *))))) return S::Invalid;
  std::uint64_t relocation_runtime = 0;
  for (std::int32_t index = 0; index < runtime_count; ++index) {
    std::uint64_t candidate = 0, vptr = 0;
    if (!read_u64(runtimes + static_cast<std::uint64_t>(index) * 8, &candidate)) return S::Invalid;
    if (candidate == 0 || !entity_range_is_readable(candidate, sizeof(void *)) || !read_u64(candidate, &vptr) ||
        vptr != base + static_cast<std::uint64_t>(kRtThresholdVtable)) continue;
    if (relocation_runtime != 0) return S::Invalid;
    relocation_runtime = candidate;
  }
  if (relocation_runtime == 0) return S::NotApplicable;
  std::uint64_t owner = 0, action_data = 0, action_vptr = 0;
  if (!entity_range_is_readable(relocation_runtime, 0x79) || !read_u64(relocation_runtime + 0x20, &owner) ||
      owner != object) return S::Invalid;
  if (!read_u64(relocation_runtime + 0x18, &action_data) || action_data == 0 ||
      !entity_range_is_readable(action_data, 0x158) || !read_u64(action_data, &action_vptr) ||
      action_vptr != base + static_cast<std::uint64_t>(kRtThresholdDataVtable)) return S::Invalid;
  std::uint32_t action_data_global_id = 0;
  std::int32_t hide_duration = 0, threshold_capacity = 0, threshold_count = 0;
  std::uint64_t thresholds = 0;
  if (!read_u32(action_data + 0x40, &action_data_global_id) ||
      !read_absolute_i32(action_data + 0xf4, &hide_duration) || !read_u64(action_data + 0x148, &thresholds) ||
      !read_absolute_i32(action_data + 0x150, &threshold_capacity) ||
      !read_absolute_i32(action_data + 0x154, &threshold_count)) return S::Invalid;
  if (action_data_global_id == 0 || hide_duration <= 0 || threshold_count <= 0 ||
      threshold_count > kThresholdRelocationMaximumThresholds || threshold_capacity < threshold_count ||
      threshold_capacity > kThresholdRelocationMaximumVectorCapacity || thresholds == 0 ||
      !entity_range_is_readable(thresholds, static_cast<std::size_t>(threshold_count) * sizeof(std::int32_t)))
    return S::Invalid;
  std::int32_t values[kThresholdRelocationMaximumThresholds] = {};
  for (std::int32_t index = 0; index < threshold_count; ++index) {
    std::int32_t value = 0;
    if (!read_absolute_i32(thresholds + static_cast<std::uint64_t>(index) * 4, &value) || value < 0 || value > 100 ||
        (index != 0 && value >= values[index - 1])) return S::Invalid;
    values[index] = value;
  }
  std::int32_t remaining = 0, stage = 0;
  std::uint8_t commit_pending = 0;
  std::uint64_t owner_state_raw = 0;
  const char *state_reason = "";
  if (!read_absolute_i32(relocation_runtime + 0x60, &remaining) ||
      !read_absolute_i32(relocation_runtime + 0x74, &stage) ||
      !read_u8(relocation_runtime + 0x78, &commit_pending) ||
      !read_field(object, "kCharacterStateFieldOffset", 4, &owner_state_raw, &state_reason)) return S::Invalid;
  const std::int32_t owner_state = static_cast<std::int32_t>(owner_state_raw);
  const std::int32_t terminal_stage = threshold_count * 2 + 1;
  if (remaining < 0 || remaining > hide_duration || stage < 1 || stage > terminal_stage || commit_pending > 1 ||
      owner_state < 0 || owner_state > 16) return S::Invalid;
  result->action_data_global_id = action_data_global_id;
  result->stage = stage;
  result->relocation_index = (stage - 1) / 2;
  result->threshold_count = threshold_count;
  result->hide_duration_ms = hide_duration;
  result->remaining_ms = remaining;
  result->burrowed = stage % 2 == 0 && owner_state == 6 && remaining > 0;
  result->phase = stage == terminal_stage ? core_replay_body::NativeThresholdRelocationPhase::Exhausted
                  : (stage % 2 == 0)     ? core_replay_body::NativeThresholdRelocationPhase::Relocating
                                         : core_replay_body::NativeThresholdRelocationPhase::WaitingThreshold;
  for (std::int32_t index = 0; index < threshold_count; ++index) result->thresholds[index] = values[index];
  return S::Valid;
}
// ===========================================================================
// task-65: authoritative enumeration entry point.
//   world -> player0 -> om{+0x08 data, +0x10 cap, +0x14 count}
// A 0 on any hop is a named enumeration_reason; NOTHING is fabricated.
//
// CU-000117 (Android cr_replay_probe.cpp:4958-4977, :5253): the rich builder
// captures that same tuple once and must enumerate exactly what it captured.
// The helpers below own the capture-independent part so a caller-supplied
// tuple is walked by the same slot/identity/reference code, never re-read.
// ===========================================================================
namespace {

constexpr const char *kWorldNullReason =
    "world-null: mgr+0xa8 is 0 (A1/A2 measured this: the live manager exists but world is not "
    "filled yet)";

void reset_entity_capture(EntityRecord *out, std::uint32_t max_records, EntitySummary *summary) {
  std::memset(out, 0, sizeof(EntityRecord) * max_records);
  std::memset(summary, 0, sizeof(*summary));
  summary->fixture = observe_fixture_enabled();
  summary->live = true;
  std::snprintf(summary->entry_used, sizeof(summary->entry_used), "world+0xe0->player0+0x10->om");
  g_entity_count = 0;
}

bool bind_entity_capture_vector(std::uint64_t om, std::uint64_t objects, std::uint32_t capacity,
                                std::uint32_t count, EntitySummary *summary) {
  summary->om_capacity = capacity;
  summary->om_count = count;
  summary->om_address = om;
  summary->object_vector = objects;
  if (count > capacity || capacity > static_cast<std::uint32_t>(kOmMaxCapacity) ||
      (count != 0 && objects == 0)) {
    std::snprintf(summary->enumeration_reason, sizeof(summary->enumeration_reason),
                  "object-vector-inconsistent: om data=0x%llx cap=%u count=%u",
                  static_cast<unsigned long long>(objects), capacity, count);
    return false;
  }
  summary->om_triple_ok = true;
  summary->slot_count = count;
  summary->enumeration_ok = true;
  std::snprintf(summary->enumeration_reason, sizeof(summary->enumeration_reason), "ok(%s cap=%u count=%u)",
                summary->entry_used, capacity, count);
  return true;
}

std::uint32_t walk_entity_capture_vector(std::uint64_t objects, std::uint32_t count,
                                         std::uint32_t max_records, EntityRecord *out,
                                         EntitySummary *summary, std::int32_t capture_tick) {
  std::uint32_t written = 0;
  const std::uint32_t limit = count < max_records ? count : max_records;
  for (std::uint32_t index = 0; index < limit; ++index) {
    EntityRecord &record = out[written];
    record.slot = index;
    std::uint64_t pointer = 0;
    if (!read_u64(objects + static_cast<std::uint64_t>(index) * 8, &pointer)) {
      ++summary->slots_unreadable;
      add_reason(record.invalid_reasons, sizeof(record.invalid_reasons), "slot-read-failed");
      record.present = false;
      ++written;
      continue;
    }
    if (pointer == 0) {
      ++summary->slots_empty;
      add_reason(record.invalid_reasons, sizeof(record.invalid_reasons), "slot-empty");
      record.present = false;
      ++written;
      continue;
    }
    record.present = true;
    ++summary->slots_read;
    // G1-fix1: an object *instance* is a heap allocation, not code/data inside the
    // engine image, so the [image.base, image.base+0x40000000) window was never a
    // valid test for it. The correct pre-deref check is that the address lands in a
    // mapped, readable VM region (reuses address_region_facts; no new mechanism).
    // Identity is still proven separately: the object vptr must be inside the engine
    // image in validate_object_live(), so mapped+readable alone is not enough.
    bool object_mapped = false;
    bool object_readable = false;
    address_region_facts(pointer, &object_mapped, &object_readable, nullptr, nullptr);
    if ((!object_mapped || !object_readable) && !test_overrides_armed()) {
      add_reason(record.invalid_reasons, sizeof(record.invalid_reasons),
                 "object-pointer-not-mapped-readable");
    }
    validate_object_live(pointer, objects, static_cast<std::int32_t>(count), &record);
    capture_phase_effective_speed(&record, capture_tick);
    // Android build_observation_json:4890-4896: the identity read AND the
    // native-object-id uniqueness check are the per-slot gate. Reuse the
    // captured vector; never re-enumerate.
    record.identity_unique = record.present && record.raw_identity_valid &&
        native_object_id_is_unique_in_vector(pointer, objects, static_cast<std::int32_t>(count),
                                             static_cast<std::uint32_t>(record.native_object_id));
    if (record.validated) ++summary->validated;
    ++written;
  }
  // Original source matching uses the SAME captured vector, not another collect.
  for (std::uint32_t i = 0; i < written; ++i) {
    EntityRecord &record = out[i];
    if (record.target_reference_read) {
      if (record.target_reference_address == 0) record.target_reference_validated = true;
      else if (written == count) {
        const EntityRecord *target_record = nullptr;
        for (std::uint32_t j = 0; j < written; ++j) {
          if (out[j].present && out[j].address == record.target_reference_address) { target_record = &out[j]; break; }
        }
        if (target_record && target_record->native_id_ok && target_record->owner_ok &&
            native_object_id_is_unique_in_vector(record.target_reference_address, objects,
                                                 static_cast<std::int32_t>(count),
                                                 target_record->native_object_id)) {
          record.target_reference_validated = true; record.target_reference_resolved = true;
          record.target_reference_owner = target_record->owner; record.target_reference_native_id = target_record->native_object_id;
        }
      }
    }
    if (!record.effects_header_ok || !record.effects_children_ok) continue;
    for (std::int32_t e = 0; e < record.effects_count; ++e) {
      ObservedEffect &effect = record.effects[e];
      if (effect.source_address == 0) { effect.source_validated = true; continue; }
      if (written != count) { record.effects_children_ok = false; break; }
      const EntityRecord *source = nullptr;
      for (std::uint32_t j = 0; j < written; ++j) {
        if (out[j].present && out[j].address == effect.source_address) { source = &out[j]; break; }
      }
      if (!source) continue;
      if (!source->native_id_ok || !source->owner_ok ||
          !native_object_id_is_unique_in_vector(effect.source_address, objects, static_cast<std::int32_t>(count),
                                              source->native_object_id)) {
        record.effects_children_ok = false; break;
      }
      effect.source_validated = true; effect.source_resolved = true;
      effect.source_owner = source->owner; effect.source_native_id = source->native_object_id;
    }
  }
  // G-04: decode the three action-owned runtimes from this very capture (the
  // Android rich builder runs them per object on the same vector).
  for (std::uint32_t i = 0; i < written; ++i) {
    EntityRecord &record = out[i];
    if (!record.present || record.address == 0) continue;
    record.periodic_attack_modifier_status = read_native_periodic_attack_modifier_state(
        record.address, objects, static_cast<std::int32_t>(count), &record.periodic_attack_modifier);
    record.capture_runtime_status = read_native_capture_runtime_state(
        record.address, objects, static_cast<std::int32_t>(count), &record.capture_runtime);
    record.threshold_relocation_status =
        read_native_threshold_relocation_state(record.address, &record.threshold_relocation);
  }
  g_entity_count = written;
  for (std::uint32_t index = 0; index < written; ++index) g_entities[index] = out[index];
  g_summary = *summary;
  return written;
}

}  // namespace

std::uint32_t enumerate_entities_om(std::uint64_t world, EntityRecord *out, std::uint32_t max_records,
                                    EntitySummary *summary, std::int32_t capture_tick) {
  if (out == nullptr || summary == nullptr || max_records == 0) return 0;
  reset_entity_capture(out, max_records, summary);

  if (world == 0) {
    std::snprintf(summary->enumeration_reason, sizeof(summary->enumeration_reason), "%s", kWorldNullReason);
    g_summary = *summary;
    return 0;
  }

  std::uint64_t player_off = 0;
  std::uint64_t stride = 0;
  std::uint64_t om_off = 0;
  std::uint64_t vec_off = 0;
  std::uint64_t cap_off = 0;
  std::uint64_t count_off = 0;
  const char *gap = "";
  if (!anchor_value(kLiveWorldPlayerArray, &player_off, &gap) ||
      !anchor_value(kLiveWorldPlayerStride, &stride, &gap) ||
      !anchor_value(kLivePlayerObjectManager, &om_off, &gap) ||
      !anchor_value(kLiveOmVector, &vec_off, &gap) || !anchor_value(kLiveOmCapacity, &cap_off, &gap) ||
      !anchor_value(kLiveOmCount, &count_off, &gap)) {
    std::snprintf(summary->enumeration_reason, sizeof(summary->enumeration_reason), "om-anchor-missing");
    g_summary = *summary;
    return 0;
  }

  std::uint64_t player0 = 0;
  if (!read_u64(world + player_off, &player0) || player0 == 0) {
    std::snprintf(summary->enumeration_reason, sizeof(summary->enumeration_reason),
                  "world-player-null: *(world+0x%llx) is 0 or unreadable",
                  static_cast<unsigned long long>(player_off));
    g_summary = *summary;
    return 0;
  }
  (void)stride;

  std::uint64_t om = 0;
  if (!read_u64(player0 + om_off, &om) || om == 0) {
    std::snprintf(summary->enumeration_reason, sizeof(summary->enumeration_reason),
                  "object-manager-null: *(player0+0x%llx) is 0 or unreadable",
                  static_cast<unsigned long long>(om_off));
    g_summary = *summary;
    return 0;
  }

  std::uint64_t objects = 0;
  std::uint32_t capacity = 0;
  std::uint32_t count = 0;
  if (!read_u64(om + vec_off, &objects) || !read_u32(om + cap_off, &capacity) ||
      !read_u32(om + count_off, &count)) {
    std::snprintf(summary->enumeration_reason, sizeof(summary->enumeration_reason),
                  "object-vector-unreadable: om=0x%llx", static_cast<unsigned long long>(om));
    g_summary = *summary;
    return 0;
  }
  if (!bind_entity_capture_vector(om, objects, capacity, count, summary)) {
    g_summary = *summary;
    return 0;
  }
  return walk_entity_capture_vector(objects, count, max_records, out, summary, capture_tick);
}

std::uint32_t enumerate_entities_om(const EntityOmCapture &capture, EntityRecord *out,
                                    std::uint32_t max_records, EntitySummary *summary,
                                    std::int32_t capture_tick) {
  if (out == nullptr || summary == nullptr || max_records == 0) return 0;
  reset_entity_capture(out, max_records, summary);
  if (capture.world == 0) {
    std::snprintf(summary->enumeration_reason, sizeof(summary->enumeration_reason), "%s", kWorldNullReason);
    g_summary = *summary;
    return 0;
  }
  if (capture.object_manager == 0) {
    std::snprintf(summary->enumeration_reason, sizeof(summary->enumeration_reason),
                  "object-manager-null: captured manager is 0");
    g_summary = *summary;
    return 0;
  }
  if (!bind_entity_capture_vector(capture.object_manager, capture.objects, capture.capacity,
                                  capture.count, summary)) {
    g_summary = *summary;
    return 0;
  }
  return walk_entity_capture_vector(capture.objects, capture.count, max_records, out, summary,
                                    capture_tick);
}

const EntityRecord *last_entities(std::uint32_t *count) {
  if (count != nullptr) *count = g_entity_count;
  return g_entities;
}

const EntitySummary *last_entity_summary() { return &g_summary; }

void write_entity_slots_json(JsonWriter &json, const EntityRecord *records, std::uint32_t count,
                             const EntitySummary &summary) {
  json.begin_array("slots");
  for (std::uint32_t index = 0; index < count; ++index) {
    const EntityRecord &record = records[index];
    json.element_object();
    json.field("slot", static_cast<long long>(record.slot));
    json.field("present", record.present);
    json.field("validated", record.validated);
    if (record.invalid_reasons[0] != '\0') json.field("invalidReasons", record.invalid_reasons);
    if (record.present) {
      if (record.native_id_ok) json.field("nativeObjectId", static_cast<long long>(record.native_object_id));
      if (record.owner_ok) json.field("owner", static_cast<long long>(record.owner));
      if (record.position_ok) {
        json.field("x", static_cast<long long>(record.x));
        json.field("y", static_cast<long long>(record.y));
      }
      if (record.class_offset_ok) {
        json.field("classVptrOffset", static_cast<long long>(record.class_vptr_offset));
      }
      if (record.class_family_ok) json.field("classFamily", static_cast<long long>(record.class_family));
      if (record.class_reason[0] != '\0') json.field("classReason", record.class_reason);
      json.begin_object("phaseBaseCapture");
      json.field("componentValid", record.phase_base.component_valid);
      json.field("dataReadable", record.phase_base.data_readable);
      json.field("valuesRead", record.phase_base.values_read);
      json.field("valid", record.phase_base.valid);
      if (record.phase_base.values_read) json.field("attackSequenceStage", record.phase_base.stage); else json.field("attackSequenceStage", nullptr);
      if (record.phase_base.values_read) json.field("attackTimelineMs", record.phase_base.timeline); else json.field("attackTimelineMs", nullptr);
      if (record.phase_base.values_read) json.field("loadRemainingMs", record.phase_base.load); else json.field("loadRemainingMs", nullptr);
      if (record.phase_base.values_read) json.field("deployRemainingMs", record.phase_base.deploy); else json.field("deployRemainingMs", nullptr);
      if (record.phase_base.values_read) json.field("deployPreviousMs", record.phase_base.previous); else json.field("deployPreviousMs", nullptr);
      json.end_object();
      json.begin_object("phaseConfigCapture");
      json.field("complete", record.phase_base.config.complete);
      json.begin_object("configuredDeployTimeMs");
      json.field("located", record.phase_base.config.values[phase_config::DeployTime].located);
      json.field("read", record.phase_base.config.values[phase_config::DeployTime].read);
      if (record.phase_base.config.values[phase_config::DeployTime].read) json.field("raw", record.phase_base.config.values[phase_config::DeployTime].raw); else json.field("raw", nullptr);
      json.end_object();
      json.begin_object("hitSpeedMs");
      json.field("located", record.phase_base.config.values[phase_config::HitSpeed].located);
      json.field("read", record.phase_base.config.values[phase_config::HitSpeed].read);
      if (record.phase_base.config.values[phase_config::HitSpeed].read) json.field("raw", record.phase_base.config.values[phase_config::HitSpeed].raw); else json.field("raw", nullptr);
      json.end_object();
      json.begin_object("attackDashTimeMs");
      json.field("located", record.phase_base.config.values[phase_config::DashTime].located);
      json.field("read", record.phase_base.config.values[phase_config::DashTime].read);
      if (record.phase_base.config.values[phase_config::DashTime].read) json.field("raw", record.phase_base.config.values[phase_config::DashTime].raw); else json.field("raw", nullptr);
      json.end_object();
      json.begin_object("baseMovementSpeed");
      json.field("located", record.phase_base.config.values[phase_config::BaseSpeed].located);
      json.field("read", record.phase_base.config.values[phase_config::BaseSpeed].read);
      if (record.phase_base.config.values[phase_config::BaseSpeed].read) json.field("raw", record.phase_base.config.values[phase_config::BaseSpeed].raw); else json.field("raw", nullptr);
      json.end_object();
      json.begin_object("chargeSpeedMultiplier");
      json.field("located", record.phase_base.config.values[phase_config::ChargeMultiplier].located);
      json.field("read", record.phase_base.config.values[phase_config::ChargeMultiplier].read);
      if (record.phase_base.config.values[phase_config::ChargeMultiplier].read) json.field("raw", record.phase_base.config.values[phase_config::ChargeMultiplier].raw); else json.field("raw", nullptr);
      json.end_object();
      json.end_object();
      json.begin_object("phaseDecayCapture");
      json.field("attempted", record.phase_decay_attempted);
      const char *decay_status = !record.phase_decay_attempted ? "unread" : record.phase_decay.status == phase_decay::Status::NotApplicable ? "not-applicable" : record.phase_decay.status == phase_decay::Status::Valid ? "valid" : "invalid";
      json.field("status", decay_status);
      json.field("progressKnown", record.phase_decay.progress_known);
      json.field("decayKnown", record.phase_decay.decay_known);
      if (record.phase_decay.progress_known) json.field("progressRaw", record.phase_decay.progress); else json.field("progressRaw", nullptr);
      if (record.phase_decay.decay_known) json.field("decayRemainingMs", record.phase_decay.decay); else json.field("decayRemainingMs", nullptr);
      json.end_object();
      json.begin_object("movementPhaseCapture");
      json.field("componentValid", record.phase_movement.component_valid);
      json.field("progressRead", record.phase_movement.progress_read);
      json.field("valid", record.phase_movement.valid);
      if (record.phase_movement.progress_read) json.field("classicChargeProgress", record.phase_movement.progress);
      else json.field("classicChargeProgress", nullptr);
      json.end_object();
      json.begin_object("effectiveSpeedCapture");
      json.field("called", record.phase_effective.called);
      json.field("valid", record.phase_effective.valid);
      if (record.phase_effective.called) json.field("raw", record.phase_effective.raw);
      else json.field("raw", nullptr);
      if (record.phase_effective.valid) { json.field("value", record.phase_effective.value); json.field("tick", record.phase_effective.tick); }
      else { json.field("value", nullptr); json.field("tick", nullptr); }
      json.end_object();
      write_observed_projectile(json, record.projectile);
      if (record.target_reference_resolved) {
        json.begin_array("targetEntityKey"); json.element(record.target_reference_owner); json.element(-2); json.element(record.target_reference_native_id); json.end_array();
      } else json.field("targetEntityKey", nullptr);
      json.field("targetEntityValidated", record.target_reference_validated);
      if (record.attack_stage_ok) json.field("attackSequenceStage", static_cast<long long>(record.attack_stage));
      else json.field("attackSequenceStage", nullptr);
      if (record.invisible_count_ok) {
        json.field("invisibleCount", record.invisible_count);
        json.field("visibilityState", record.invisible_count > 0 ? "invisible" : "visible");
      } else { json.field("invisibleCount", nullptr); json.field("visibilityState", nullptr); }
      if (record.effects_header_ok) json.field("activeEffectsCount", record.effects_count);
      else json.field("activeEffectsCount", nullptr);
      write_observed_effects(json, record.effects_header_ok && record.effects_children_ok,
                             static_cast<std::uint32_t>(record.effects_count), record.effects);
      if (record.shield_ok) {
        json.begin_object("shield");
        json.field("current", static_cast<long long>(record.shield_current));
        json.field("max", static_cast<long long>(record.shield_max));
        json.end_object();
      } else json.field("shield", nullptr);
      if (record.hp_ok) {
        json.field("hp", static_cast<long long>(record.hp));
        json.field("maxHp", static_cast<long long>(record.max_hp));
      }
      if (record.hp_reason[0] != '\0') json.field("hpReason", record.hp_reason);
      if (record.card_id_ok) {
        json.field("cardId", static_cast<long long>(record.card_id));
        json.field("cardIdRaw", static_cast<long long>(record.card_id_raw));
        if (record.card_id_is_sentinel) json.field("cardIdSentinel", true);
      }
      if (record.card_id_reason[0] != '\0') json.field("cardIdReason", record.card_id_reason);
      if (record.data_global_id_ok) {
        json.field("dataGlobalId", static_cast<long long>(record.data_global_id));
      } else {
        json.field("dataGlobalId", nullptr);
      }
      if (record.data_global_id_reason[0] != '\0') {
        json.field("dataGlobalIdReason", record.data_global_id_reason);
      }
      if (record.class_discriminator_ok) {
        json.field("classDiscriminator", static_cast<long long>(record.class_discriminator));
      }
    }
    json.end_object();
  }
  json.end_array();
  json.field("slotCount", static_cast<long long>(summary.slot_count));
  if (summary.live) {
    json.field("enumerationPath", "mgr+0xa8->world+0xe0->player0+0x10->om{+0x08,+0x10,+0x14}");
    json.field("omTripleOk", summary.om_triple_ok);
    json.field("omCapacity", static_cast<long long>(summary.om_capacity));
    json.field("omCount", static_cast<long long>(summary.om_count));
  }
  json.field("slotsRead", static_cast<long long>(summary.slots_read));
  json.field("slotsEmpty", static_cast<long long>(summary.slots_empty));
  json.field("slotsUnreadable", static_cast<long long>(summary.slots_unreadable));
  json.field("entitiesValidated", static_cast<long long>(summary.validated));
  json.field("containerVptrOk", summary.container_vptr_ok);
  if (summary.container_vptr_test_only) json.field("containerVptrTestOnly", true);
  json.field("enumerationOk", summary.enumeration_ok);
  json.field("enumerationReason", summary.enumeration_reason);
  json.field("enumerationEntryUsed", summary.entry_used);
  json.field("enumerationCandidatesTried", static_cast<long long>(summary.candidates_tried));
  json.begin_array("enumerationCandidates");
  for (std::uint32_t index = 0; index < kEntryCandidateCount; ++index) {
    if (index >= summary.candidates_tried && summary.candidate_reason[index][0] == '\0') break;
    json.element_object();
    json.field("candidate", kEntryCandidates[index].label);
    json.field("result", summary.candidate_reason[index][0] != '\0' ? summary.candidate_reason[index] : "not-tried");
    json.end_object();
  }
  json.end_array();
}

}  // namespace crprobe
