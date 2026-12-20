// Original combat-source slice only; not the remaining-runtime diagnostic ring.
// Source: remaining_runtime_telemetry.inc:824-925/1464-1546.
static ::crprobe::replay::WorldLocal<action_spawn::Contract<CombatEntityFact>> g_action_spawn_contract;
static std::atomic<std::uint64_t> action_spawn_calls{0},action_scope_pushes{0},pending_add_calls{0},pending_source_stores{0},action_source_records{0};
static std::atomic<std::uint64_t> action_entry_stages[14]{};
struct ActionEntrySample {std::atomic<bool> published{false};action_spawn::EntryTrace trace{};std::uint64_t base=0,data=0,context=0;std::int32_t tick=-1;bool captured=false,pushed=false;};
static ActionEntrySample action_entry_samples[8]{};
static std::atomic<unsigned> action_entry_sample_next{0};
static void reset_action_entry_diagnostics(){for(auto& c:action_entry_stages)c.store(0);for(auto& s:action_entry_samples)s.published.store(false);action_entry_sample_next.store(0);}
static void append_action_entry_diagnostics(JsonWriter& json){
 json.begin_object("actionEntryStages");for(unsigned i=0;i<14;++i)json.field(action_spawn::entry_stage_name(static_cast<action_spawn::EntryStage>(i)),action_entry_stages[i].load());json.end_object();
 json.field("actionEntrySampleLimit",8);json.begin_array("actionEntrySamples");
 for(const auto& sample:action_entry_samples){if(!sample.published.load(std::memory_order_acquire))continue;const auto& t=sample.trace;json.element_object();json.field("stage",action_spawn::entry_stage_name(t.stage));json.field("captureContextAvailable",sample.captured);json.field("scopePushed",sample.pushed);if(sample.captured)json.field("tick",sample.tick);else json.field("tick",nullptr);json.field("actionData",sample.data);json.field("actionContext",sample.context);
 if(t.action_vptr_read){json.field("actionVptr",t.action_vptr);if(t.action_vptr>=sample.base)json.field("actionVptrRva",t.action_vptr-sample.base);else json.field("actionVptrRva",nullptr);}else{json.field("actionVptr",nullptr);json.field("actionVptrRva",nullptr);}
 if(t.source_read)json.field("sourcePointer",t.source);else json.field("sourcePointer",nullptr);
 if(t.source_fact_read){json.field("sourceValidated",t.source_validated);json.field("sourcePresent",t.source_present);json.field("sourceNativeId",t.source_native_id);}else{json.field("sourceValidated",nullptr);json.field("sourcePresent",nullptr);json.field("sourceNativeId",nullptr);}
 if(t.source_data_read)json.field("sourceDataPointer",t.source_data);else json.field("sourceDataPointer",nullptr);
 if(t.source_vptr_read&&t.source_vptr>=sample.base)json.field("sourceVptrRva",t.source_vptr-sample.base);else json.field("sourceVptrRva",nullptr);
 if(t.source_data_vptr_read&&t.source_data_vptr>=sample.base)json.field("sourceDataVptrRva",t.source_data_vptr-sample.base);else json.field("sourceDataVptrRva",nullptr);
 if(t.source_table_type_read)json.field("sourceDataTableType",t.source_table_type);else json.field("sourceDataTableType",nullptr);
 if(t.action_table_type_read)json.field("actionDataTableType",t.action_table_type);else json.field("actionDataTableType",nullptr);
 if(t.source_gid_read)json.field("sourceDataGlobalId",t.source_gid);else json.field("sourceDataGlobalId",nullptr);
 if(t.action_gid_read)json.field("actionDataGlobalId",t.action_gid);else json.field("actionDataGlobalId",nullptr);
 json.end_object();}json.end_array();
}
static void (*g_original_action_spawn_execute)(void*,void*,void*,void*)=nullptr;
static void (*g_original_pending_object_add)(void*,void*)=nullptr;
// Internal typed binding, called only after the build-time patch/slot verifier.
// No protocol endpoint exposes arbitrary addresses; no caller binds it yet.
bool bind_action_spawn_verified_originals(decltype(g_original_action_spawn_execute) action,
                                         decltype(g_original_pending_object_add) pending){
  if(!action||!pending)return false;
  if(g_original_action_spawn_execute||g_original_pending_object_add)
    return g_original_action_spawn_execute==action&&g_original_pending_object_add==pending;
  g_original_action_spawn_execute=action;g_original_pending_object_add=pending;return true;
}
static action_spawn::Epoch action_spawn_epoch(const CombatCaptureContext& c){
  return {c.generation,c.state_epoch,c.tick,c.object_manager,c.game_manager};
}
static action_spawn::ChildIdentity read_action_spawn_child(const void* object) {
  if (!object) return {};
  std::uint64_t data=0;
  std::int32_t gid=0;
  auto read=[](std::uint64_t address,void* out,std::size_t size){return read_bytes(address,out,size);};
  if (read_u64(reinterpret_cast<std::uint64_t>(object)+cr_remaining_runtime::kObjectDataOffset,&data)) {
    (void)action_spawn::read_global_id(data,&gid,read);
  }
  return action_spawn::read_child_lifetime(object,g_libg_base,data,gid,read);
}

static void note_action_spawn_assignment(void* manager,void* object) {
  CombatCaptureContext context{};
  if (!manager || !object || !current_combat_capture_context(&context) ||
      (context.object_manager && context.object_manager!=manager)) {
    return;
  }
  g_action_spawn_contract.get().bind_native_id(action_spawn_epoch(context),manager,object,read_action_spawn_child);
}
void combat_action_spawn_execute_hook(void* data,void* action_context,void* target,void* auxiliary){
  if(!g_original_action_spawn_execute)return; // Unbound hooks are not installed.
  action_spawn_calls.fetch_add(1,std::memory_order_relaxed);
  CombatCaptureContext context{};action_spawn::Producer<CombatEntityFact> producer{};bool pushed=false;
  auto read=[](std::uint64_t address,void* out,std::size_t size){return read_bytes(address,out,size);};
  auto capture=[](const void* object,void* manager,CombatEntityFact* fact){capture_combat_entity(object,manager,fact);};
  action_spawn::EntryTrace trace{};const bool captured=current_combat_capture_context(&context);
  if(captured){if(action_spawn::read_producer_entry(data,action_context,action_spawn_epoch(context),g_libg_base,read,capture,&producer,&trace))pushed=g_action_spawn_contract.get().enter(producer);}else trace.stage=action_spawn::EntryStage::CaptureUnavailable;
  action_entry_stages[static_cast<unsigned>(trace.stage)].fetch_add(1,std::memory_order_relaxed);
  const auto sample_index=action_entry_sample_next.fetch_add(1,std::memory_order_relaxed);
  if(sample_index<8){auto& sample=action_entry_samples[sample_index];sample.trace=trace;sample.base=g_libg_base;sample.data=reinterpret_cast<std::uint64_t>(data);sample.context=reinterpret_cast<std::uint64_t>(action_context);sample.tick=context.tick;sample.captured=captured;sample.pushed=pushed;sample.published.store(true,std::memory_order_release);}
  if(pushed)action_scope_pushes.fetch_add(1,std::memory_order_relaxed);
  g_original_action_spawn_execute(data,action_context,target,auxiliary);
  if(pushed)g_action_spawn_contract.get().leave();
}
void combat_pending_object_add_hook(void* manager,void* object){
  if(!g_original_pending_object_add)return; // No RW callback slot points here yet.
  pending_add_calls.fetch_add(1,std::memory_order_relaxed);
  const auto pending=g_action_spawn_contract.get().note_pending(manager,object,read_action_spawn_child);
  if(pending==action_spawn::PendingResult::Stored)pending_source_stores.fetch_add(1,std::memory_order_relaxed);
  if(pending==action_spawn::PendingResult::Rejected){
    combatEvents().rejected_capture_count.fetch_add(1,std::memory_order_relaxed);
    // CU-000511/Android: only the table-full branch is a remaining reject.
    CombatCaptureContext context{};
    if(g_remaining_reject_note!=nullptr&&current_combat_capture_context(&context))
      g_remaining_reject_note(context.generation,context.state_epoch,context.tick,1538);
  }
  g_original_pending_object_add(manager,object);
}
static bool apply_action_spawn_provenance(void* manager,void* object,CombatRawRecord* record){
  CombatCaptureContext context{};
  if(!manager||!object||!current_combat_capture_context(&context))return false;
  CombatEntityFact target{};if(record)target=record->target;
  action_spawn::ChildIdentity child{};
  auto read_child=[&](const void* pointer){child=read_action_spawn_child(pointer);return child;};
  auto read=[](std::uint64_t address,void* out,std::size_t size){return read_bytes(address,out,size);};
  auto live_reader=[&](const void* source,std::int32_t expected_gid,CombatEntityFact& fact,bool& matches,bool& child_readable){
    capture_combat_entity(source,manager,&fact);
    std::uint64_t data=0;std::int32_t gid=-1;
    if(fact.validated&&fact.present&&read_u64(reinterpret_cast<std::uint64_t>(source)+0x48,&data)&&action_spawn::read_global_id(data,&gid,read))matches=gid==expected_gid;
    child_readable=child.data.data_global_id!=0;
  };
  const auto result=g_action_spawn_contract.get().consume_live(
      action_spawn_epoch(context),manager,object,read_child,record!=nullptr,target,live_reader);
  if (result.reused_child!=action_spawn::ReusedChild::None) {
    LOGI("%s generation=%llu stateEpoch=%llu tick=%d captureTick=%d child=%p createdId=%u currentId=%u "
         "createdVtable=%llx currentVtable=%llx createdData=%d currentData=%d",
         result.reused_child==action_spawn::ReusedChild::NativeId ?
             "discarded-reused-action-spawn-id" : "discarded-stale-action-spawn",
         static_cast<unsigned long long>(context.generation),static_cast<unsigned long long>(context.state_epoch),
         context.tick,result.created_tick,object,result.created_child.native_object_id,child.native_object_id,
         static_cast<unsigned long long>(result.created_child.data.vtable_offset),
         static_cast<unsigned long long>(child.data.vtable_offset),result.created_child.data.data_global_id,
         child.data.data_global_id);
  }
  if(!result.handled())return false;
  if(!result.accepted()){combatEvents().rejected_capture_count.fetch_add(1,std::memory_order_relaxed);
    if (result.source_invalid) {
      LOGE("remaining action-spawn child lifetime generation=%llu stateEpoch=%llu createdId=%u currentId=%u "
           "createdData=%d createdVtable=%llx",
           static_cast<unsigned long long>(context.generation),static_cast<unsigned long long>(context.state_epoch),
           result.created_child.native_object_id,child.native_object_id,result.created_child.data.data_global_id,
           static_cast<unsigned long long>(result.created_child.data.vtable_offset));
    }
    // CU-000493: the rejected provenance still counts once in the remaining
    // ring, exactly like Android's remaining_reject(&context) at :881.
    if(g_remaining_reject_note!=nullptr)
      g_remaining_reject_note(context.generation,context.state_epoch,context.tick,881);
    return true;}
  action_source_records.fetch_add(1,std::memory_order_relaxed);
  record->source=result.source;record->immediate_source=result.source;
  record->spawn_provenance.kind=CombatSpawnProvenanceKind::ActionSpawnToLocation;
  record->spawn_provenance.hook_offset=cr_remaining_runtime::kActionSpawnToLocationExecuteOffset;
  record->spawn_provenance.source_data_global_id=result.source_data_global_id;
  // B05/E16: deliver the validated frame to the remaining consumer at the
  // same position Android's remaining observer republishes AreaActionSpawn
  // (remaining_runtime_telemetry.inc:908-923). The wire hook is the original
  // Android producer offset, never the iOS RVA.
  if(g_remaining_provenance_note!=nullptr){
    CombatRemainingProvenance delivery{};
    delivery.generation=context.generation;
    delivery.state_epoch=context.state_epoch;
    delivery.tick=context.tick;
    delivery.object_manager=manager;
    delivery.child_pointer=object;
    delivery.source_vtable_offset=result.source_vtable_offset;
    delivery.source_data_global_id=result.source_data_global_id;
    delivery.configured_data_global_id=result.action_data_global_id;
    delivery.hook_offset=cr_remaining_runtime::kActionSpawnToLocationExecuteOffset;
    delivery.kind=CombatRemainingProvenanceKind::ActionSpawnToLocation;
    delivery.target=remaining_delivery_fact(record->target);
    delivery.source=remaining_delivery_fact(result.source);
    g_remaining_provenance_note(delivery);
  }
  return true;
}
