// Original remaining_runtime_telemetry.inc1381-1461; observational only.
// Included by probe_combat_eta.cpp after global frame-reader include.
extern "C" {void* cr_ios_action_mode1_original=nullptr;void cr_ios_action_mode1_entry();}
static std::atomic<std::uint64_t> mode1_calls{0},mode1_matching_calls{0},mode1_stored{0},mode1_rejected{0};
struct Mode1TupleSample {std::atomic<bool> published{false};std::uint64_t caller=0,raw_caller=0,base=0;bool forwarded=false;std::int32_t option=0,commit=0,mode=-1;bool scope=false;std::uint32_t source_id=0;bool identity_read=false,request_readable=false,manager_match=false,epoch_match=false,ambient_match=false,request_source_match=false,child_distinct=false,data_match=false,gid_read=false,expected_gid_read=false;std::int32_t actual_gid=0,expected_gid=0;};
static Mode1TupleSample mode1_tuples[8]{};
static std::atomic<unsigned> mode1_all_tuple_next{0},mode1_scope_tuple_next{0};
static std::atomic<std::uint64_t> mode1_header_masks[8]{};
static void reset_mode1_tuples(){for(auto& s:mode1_tuples)s.published.store(false);for(auto& c:mode1_header_masks)c.store(0);mode1_all_tuple_next.store(0);mode1_scope_tuple_next.store(0);}
static void append_mode1_tuples(JsonWriter& json){
 json.begin_array("mode1HeaderMasks");for(auto& c:mode1_header_masks)json.element(c.load());json.end_array();
 json.field("mode1TupleLimit",8);json.begin_array("mode1Tuples");
 for(const auto& s:mode1_tuples){if(!s.published.load(std::memory_order_acquire))continue;json.element_object();json.field("caller",s.caller);json.field("rawCaller",s.raw_caller);json.field("frameRecovered",s.forwarded);if(s.caller>=s.base)json.field("callerRva",s.caller-s.base);else json.field("callerRva",nullptr);json.field("option",s.option);json.field("commit",s.commit);json.field("producerScope",s.scope);json.field("identityRead",s.identity_read);if(s.identity_read){json.field("requestReadable",s.request_readable);json.field("managerMatch",s.manager_match);json.field("epochMatch",s.epoch_match);json.field("ambientMatch",s.ambient_match);json.field("requestSourceMatch",s.request_source_match);json.field("childDistinct",s.child_distinct);json.field("requestChildDataMatch",s.data_match);json.field("childGidRead",s.gid_read);json.field("expectedGidRead",s.expected_gid_read);if(s.gid_read)json.field("actualChildGid",s.actual_gid);else json.field("actualChildGid",nullptr);if(s.expected_gid_read)json.field("expectedChildGid",s.expected_gid);else json.field("expectedChildGid",nullptr);}if(s.scope){json.field("actionMode",s.mode);json.field("sourceNativeId",s.source_id);}else{json.field("actionMode",nullptr);json.field("sourceNativeId",nullptr);}json.end_object();}json.end_array();
}
extern "C" void cr_ios_action_mode1_bridge(void* manager,void* child,std::int32_t option,std::int32_t commit,
                                          const void* caller,const void* ambient,const void* request_slot,const void* caller_sp){
 mode1_calls.fetch_add(1,std::memory_order_relaxed);
 auto frame_read=[](std::uint64_t a,void* b,std::size_t n){return read_bytes(a,b,n);};
 const auto raw_address=reinterpret_cast<std::uint64_t>(caller);
 const auto frame=action_spawn::recover_mode1_frame(g_libg_base,raw_address,reinterpret_cast<std::uint64_t>(caller_sp),reinterpret_cast<std::uint64_t>(request_slot),frame_read);
 const auto address=frame.caller;
 const unsigned mask=(address>=g_libg_base&&address-g_libg_base==0x616544?1u:0u)|(option==1?2u:0u)|(commit==0?4u:0u);mode1_header_masks[mask].fetch_add(1,std::memory_order_relaxed);
 action_spawn::Producer<CombatEntityFact> producer{};const bool scoped=g_action_spawn_contract.get().copy_current_producer(&producer);
 const auto sample_index=scoped?4+mode1_scope_tuple_next.fetch_add(1,std::memory_order_relaxed):mode1_all_tuple_next.fetch_add(1,std::memory_order_relaxed);
 Mode1TupleSample* sample=nullptr;
 if((scoped&&sample_index<8)||(!scoped&&sample_index<4)){sample=&mode1_tuples[sample_index];auto& s=*sample;s.caller=address;s.raw_caller=raw_address;s.forwarded=frame.forwarded;s.base=g_libg_base;s.option=option;s.commit=commit;s.scope=scoped;s.mode=producer.action_mode;s.source_id=producer.source_native_object_id;}
 if(address<g_libg_base||address-g_libg_base!=0x616544||option!=1||commit!=0){if(sample)sample->published.store(true,std::memory_order_release);return;}
 mode1_matching_calls.fetch_add(1,std::memory_order_relaxed);
 CombatCaptureContext context{};if(!current_combat_capture_context(&context)){if(sample)sample->published.store(true,std::memory_order_release);return;}
 const auto slot=frame.request_slot;
 std::uint64_t request_data=0,request_source=0,child_data=0;bool readable=false;
 if(slot>=0x48&&child){const auto request=slot-0x48;readable=read_u64(request,&request_data)&&read_u64(request+8,&request_source)&&read_u64(reinterpret_cast<std::uint64_t>(child)+0x48,&child_data);}
 if(!readable){request_data=0;request_source=0;child_data=0;}
 std::int32_t gid=0;auto read=[](std::uint64_t a,void* b,std::size_t n){return read_bytes(a,b,n);};
 const bool gid_read=readable&&action_spawn::read_global_id(child_data,&gid,read);
 if(sample){sample->identity_read=true;sample->request_readable=readable;sample->manager_match=manager&&manager==context.object_manager;sample->epoch_match=scoped&&producer.capture.generation==context.generation&&producer.capture.state_epoch==context.state_epoch;sample->ambient_match=scoped&&ambient==producer.source_pointer;sample->request_source_match=scoped&&reinterpret_cast<const void*>(request_source)==producer.source_pointer;sample->child_distinct=child&&child!=producer.source_pointer;sample->data_match=request_data&&child_data==request_data;sample->gid_read=gid_read;sample->expected_gid_read=producer.expected_child_data_read;sample->actual_gid=gid;sample->expected_gid=producer.expected_child_data_global_id;sample->published.store(true,std::memory_order_release);}
 // Android :1422-1428 vs :1457-1461. The live context supplies the exact-gate inputs,
// the diagnostic tuple and the stored pending capture; only the reject identity is
// the stored execute-scope capture when the exact gate fails, and the live context
// when the pending table is full.
 const auto identity=action_spawn::read_child_lifetime(child,g_libg_base,child_data,gid,read);
 const auto note=g_action_spawn_contract.get().note_mode1(action_spawn_epoch(context),manager,child,address-g_libg_base,option,commit,ambient,reinterpret_cast<const void*>(request_data),reinterpret_cast<const void*>(request_source),reinterpret_cast<const void*>(child_data),gid_read,gid,identity);
 if(note.kind==action_spawn::Mode1Note::Kind::Stored)mode1_stored.fetch_add(1,std::memory_order_relaxed);
 if(note.rejected()){mode1_rejected.fetch_add(1,std::memory_order_relaxed);combatEvents().rejected_capture_count.fetch_add(1,std::memory_order_relaxed);if(g_remaining_reject_note!=nullptr)g_remaining_reject_note(note.reject.generation,note.reject.state_epoch,note.reject.tick,1426);}
}
