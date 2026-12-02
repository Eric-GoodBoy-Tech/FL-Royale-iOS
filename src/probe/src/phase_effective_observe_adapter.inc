// Included inside probe_observe_entities.cpp anonymous namespace.
// Partial ABI diagnostics, not the full original read_native_phase_snapshot.
void capture_phase_effective_speed(EntityRecord *record, std::int32_t tick) {
  if (!record) return;
  record->phase_effective = {};
  record->phase_movement = {};
  record->phase_base = {};
  record->phase_decay = {};
  record->phase_decay_attempted = false;
  if (tick < 0 || !record->validated || record->test_only_vtable ||
      test_overrides_armed() || !record->inventory_valid || record->inventory_count == 0) return;
  EngineImage image{};
  engine_image(&image);
  if (!image.located) return;
  const auto &attack = record->inventory[0];
  if (!attack.present || !attack.backlink_ok || !attack.vtable_ok || !attack.getter_ok || !attack.type_ok || attack.engine_type!=0) return;
  record->phase_base = phase_base::capture(record->address, read_bytes,
      [&](std::uint64_t component) {
        std::uint64_t vptr=0,getter=0;
        return read_u64(component,&vptr) && vptr==image.base+static_cast<std::uint64_t>(attack.vtable_rva) &&
            read_u64(vptr+0x20,&getter) && getter==image.base+static_cast<std::uint64_t>(attack.getter_rva);
      });
  if (!record->phase_base.valid) return;
  // Character -> base ctor61d32c; serializer61d5c8/map7c6590;
  // enumerator5e8470 and node producer2d3bc prove this native map layout.
  record->phase_decay_attempted = true;
  record->phase_decay = phase_decay::capture(record->address + 0xc8,
      record->phase_base.stage, read_bytes);
  // Original read_native_phase_snapshot500-502 rejects Invalid only.
  if (record->phase_decay.status == phase_decay::Status::Invalid || record->inventory_count <= 1) return;
  const auto &c = record->inventory[1]; // Original phase_component_at(object,1): slot1 ONLY.
  if (!c.present || !c.backlink_ok || !c.vtable_ok || !c.getter_ok || !c.type_ok || c.engine_type!=1) return;
  record->phase_movement = phase_movement::capture(record->address, read_bytes,
      [&](std::uint64_t component) {
        std::uint64_t vptr=0,getter=0;
        return read_u64(component,&vptr) && vptr==image.base+static_cast<std::uint64_t>(c.vtable_rva) &&
            read_u64(vptr+0x20,&getter) && getter==image.base+static_cast<std::uint64_t>(c.getter_rva);
      });
  if (!record->phase_movement.valid) return;
  std::uint64_t rva=0; const char *gap="";
  if (!anchor_value("kEffectiveMovementSpeedOffset", &rva, &gap) || rva!=0x60fe28) return;
  bool mapped=false, readable=false, executable=false;
  address_region_facts(image.base+rva, &mapped, &readable, nullptr, &executable);
  if (!mapped || !readable || !executable) return;
  const auto getter = reinterpret_cast<phase_effective::Getter>(image.base+rva);
  record->phase_effective = phase_effective::capture(
      reinterpret_cast<void *>(record->address), record->phase_movement.valid, tick, getter);
}
