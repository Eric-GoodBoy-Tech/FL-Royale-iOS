// Includes code adapted from FL Royale and FirstLight CR (Apache-2.0).
// Modified for the FL Royale iOS port.

#include "probe_review_scope.h"
#include "probe_mode1_frame_reader.h"
#include "probe_buff_shield_reader.h"
#include "probe_combat_eta.h"
#include "probe_dagger_runtime.h"
#include "probe_combat_carrier_generated.h"
#include "probe_action_spawn_entry_reader.h"
#include "probe_engine_bridge.h"
#include "probe_local_session.h"  // local_event_delta.inc:1-26 via the one LocalSession delta
#include "combat_deployment_layout.h"
#include "probe_evolution_identity.h"
#include "probe_area_creator_reader.h"
// B05: the remaining unit's layout constants are the wire identity for the
// AreaActionSpawn / lifetime records the remaining consumer republishes.
#include "remaining_runtime_layout.h"
#include "probe_eta_image_verify.h"
#include "probe_json.h"
#include "combat_original_json.h"
#include "combat_damage_capture.h"
#include <atomic>
#include <charconv>
#include <mach-o/loader.h>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <mutex>
#include <string_view>
namespace crprobe { std::int64_t probe_process_monotonic_now_ns(); }
#define LOGE(...) std::fprintf(stderr,__VA_ARGS__)
#ifndef LOGI
#define LOGI(...) std::fprintf(stderr,__VA_ARGS__)
#endif
namespace crprobe { namespace eta_partial {
constexpr std::size_t kCombatEventRingCapacity=1024,kCombatCausalMarkerCapacity=4096;
constexpr int kPlayerCount=2;
constexpr std::int32_t kCombatUnsetInt=(-2147483647-1);
// local_event_delta.inc:10-18 transmit cursor. The single cursor lives in the
// LocalSession event delta (probe_local_session.h:249-281) and is installed only
// while probe_local_runtime_before_step encodes one frame (the LocalEventDeltaScope
// in probe_engine_bridge.cpp). session_event_transmit_from returns the
// retained oldest when no scope is installed, which is exactly the Android #else
// body this file used to compile; with a scope it advances ring 0 once.
constexpr std::uintptr_t kCombatDamageOffset=0x64d290;
enum class CombatRawKind : std::uint8_t {
  Damage = 1,
  Death = 2,
  Heal = 3,
  Spawn = 4,
  ProjectileSpawn = 5,
  Despawn = 6,
  ShieldDamage = 7,
  ShieldBreak = 8,
  ProjectileImpact = 9,
  ProjectileDeflect = 10,
  ProjectileExpire = 11,
  ProjectileTerminal = 12,
  CardPlay = 13,
};


enum class CombatPool : std::uint8_t {
  None = 0,
  Hitpoints = 1,
  BuiltInShield = 2,
  BuffShield = 3,
};

enum class CombatTerminalReason : std::uint8_t {
  None = 0,
  ObjectImpact = 1,
  SourceLost = 2,
  NonimpactCancel = 3,
  Unknown = 4,
};

// A direct producer scope is deliberately separate from cause_sequence.
// cause_sequence is reserved for same-subject combat transitions (damage ->
// death, terminal -> despawn), whereas a nested spawn has a different child
// identity. This records only an exact native dynamic extent; it never joins
// objects by owner, card, position, or tick.
enum class CombatSpawnProvenanceKind : std::uint8_t {
  None = 0,
  AreaTickNestedSpawn = 1,
  ActionSpawnToLocation = 2,
};

struct CombatEntityFact {
  bool validated = false;
  bool present = false;
  bool visibility_validated = false;
  std::uint32_t native_object_id = 0;
  std::int32_t owner = 0;
  std::int32_t object_index = 0;
  std::int32_t secondary_index = 0;
  std::int32_t card_id = 0;
  std::int32_t object_kind = -1;
  std::int32_t position_x = 0;
  std::int32_t position_y = 0;
  std::int32_t invisible_count = 0;
};

struct CombatDeploymentContext {
  bool validated = false;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::uint64_t deployment_sequence = 0;
  std::int32_t owner = -1;
  std::uint32_t played_card_global_id = 0;
  std::uint32_t effective_card_global_id = 0;
  std::uint32_t card_parameter = 0;
  std::int32_t deck_slot = -1;
  std::int32_t cost = -1;
  std::int32_t form_code = -1;
  std::int32_t consumed_tick = -1;
};

struct CombatSpawnProvenance {
  CombatSpawnProvenanceKind kind = CombatSpawnProvenanceKind::None;
  std::uintptr_t hook_offset = 0;
  std::int32_t source_data_global_id = 0;
};

struct CombatRawRecord {
  std::uint64_t sequence = 0;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::uint64_t cause_sequence = 0;
  std::int32_t tick = -1;
  std::uintptr_t hook_offset = 0;
  std::uintptr_t caller_offset = 0;
  CombatRawKind kind = CombatRawKind::Damage;
  CombatPool pool = CombatPool::None;
  CombatTerminalReason terminal_reason = CombatTerminalReason::None;
  bool lethal = false;
  CombatDeploymentContext deployment;
  CombatSpawnProvenance spawn_provenance;
  CombatEntityFact target;
  CombatEntityFact immediate_source;
  CombatEntityFact source;
  CombatEntityFact projectile;
  CombatEntityFact related;
  CombatEntityFact route_source_before;
  CombatEntityFact route_target_before;
  CombatEntityFact route_source_after;
  CombatEntityFact route_target_after;
  std::int32_t requested_amount = kCombatUnsetInt;
  std::int32_t actual_amount = kCombatUnsetInt;
  std::int32_t pre_hp = kCombatUnsetInt;
  std::int32_t post_hp = kCombatUnsetInt;
  std::int32_t pre_builtin_shield = kCombatUnsetInt;
  std::int32_t post_builtin_shield = kCombatUnsetInt;
  std::int32_t pre_buff_shield = kCombatUnsetInt;
  std::int32_t post_buff_shield = kCombatUnsetInt;
  std::int32_t destination_before_x = kCombatUnsetInt;
  std::int32_t destination_before_y = kCombatUnsetInt;
  std::int32_t destination_after_x = kCombatUnsetInt;
  std::int32_t destination_after_y = kCombatUnsetInt;
};

struct CombatRingSlot {
  std::atomic<std::uint64_t> published_sequence{0};
  CombatRawRecord record;
};

struct CombatCausalMarker {
  bool used = false;
  std::uint64_t state_epoch = 0;
  std::uint64_t sequence = 0;
  std::uint32_t native_object_id = 0;
  CombatTerminalReason terminal_reason = CombatTerminalReason::None;
};

struct CombatCaptureContext {
  void *game_manager = nullptr;
  void *object_manager = nullptr;
  std::uint64_t generation = 0;
  std::uint64_t state_epoch = 0;
  std::int32_t tick = -1;
};

std::atomic<bool> g_combat_hooks_attested{false};
std::atomic<bool> g_combat_hooks_installed{false};
std::atomic<bool> g_combat_hooks_enabled{false};
struct CombatEvents {
  CombatRingSlot event_ring[kCombatEventRingCapacity];
  CombatCausalMarker death_markers[kCombatCausalMarkerCapacity];
  CombatCausalMarker terminal_markers[kCombatCausalMarkerCapacity];
  std::atomic<std::uint64_t> next_sequence{1};
  std::atomic<std::uint64_t> next_deployment_sequence{1};
  std::atomic<std::uint64_t> epoch_first_sequence{1};
  std::atomic<std::uint64_t> overflow_count{0};
  std::atomic<std::uint64_t> rejected_capture_count{0};
  std::mutex epoch_mutex;
  std::atomic<void *> game_manager{nullptr};
  std::atomic<void *> object_manager{nullptr};
  std::atomic<std::uint64_t> generation{0};
  std::atomic<std::uint64_t> state_epoch{0};
  std::atomic<bool> epoch_active{false};
  std::mutex queued_mirror_mutex;
  cr_combat_deployment::QueuedMirrorProofStore queued_mirror_proofs;
};
CombatEvents &combatEvents() {
  static ::crprobe::replay::WorldLocal<CombatEvents> worlds;
  return worlds.get();
}
struct CombatEventsThread {
  CombatDeploymentContext active_deployment;
  CombatDeploymentContext pending_deployments[kPlayerCount];
};
CombatEventsThread &combatEventsThread() {
  static thread_local ::crprobe::replay::WorldLocal<CombatEventsThread> worlds;
  return worlds.get();
}
using Damage=std::int32_t(*)(void*,std::int32_t,std::int32_t,std::int32_t,void*,std::int32_t,void*,void*,bool,std::int32_t*,bool,bool);
static Damage g_original_combat_damage=nullptr;
static std::uint64_t image_base=0;static std::uint64_t combat_image_extent();
static std::atomic<std::uint64_t> callback_count{0};
static bool locally_bound=false;
static std::int32_t capture_start_tick=-1;
static bool capture_enabled_before_load=false,load_commit_matched=false;
template<class T> T read_object_field(const void* p,std::size_t off){T value{};if(p)read_bytes(reinterpret_cast<std::uint64_t>(p)+off,&value,sizeof(value));return value;}
// Android current_combat_capture_context:426-451: hooks/epoch gate, a two-attempt
// epoch double-read (a torn change is retried, never published), object-manager
// re-derivation from the bound game manager when the store is empty, and a
// zero generation/epoch identity guard.
static void* combat_object_manager_from_game_manager(void* game_manager);
static bool read_combat_object_vector(void* manager,void*** data,std::int32_t* count);
static bool current_combat_capture_context(CombatCaptureContext* out){
 if(!out)return false;
 ++callback_count;
 if(!::crprobe::replay::combat_gate(g_combat_hooks_enabled.load(std::memory_order_acquire))||!combatEvents().epoch_active.load(std::memory_order_acquire))return false;
 for(int attempt=0;attempt<2;++attempt){
  const std::uint64_t epoch_before=combatEvents().state_epoch.load(std::memory_order_acquire);
  CombatCaptureContext value;
  value.game_manager=combatEvents().game_manager.load(std::memory_order_acquire);
  value.object_manager=combatEvents().object_manager.load(std::memory_order_acquire);
  value.generation=combatEvents().generation.load(std::memory_order_acquire);
  value.state_epoch=epoch_before;
  if(value.object_manager==nullptr&&value.game_manager!=nullptr)value.object_manager=combat_object_manager_from_game_manager(value.game_manager);
  const std::uint64_t epoch_after=combatEvents().state_epoch.load(std::memory_order_acquire);
  if(epoch_before!=epoch_after||value.game_manager==nullptr||value.generation==0||value.state_epoch==0)continue;
  std::uint64_t tick=0;const char* reason="";
  if(!read_field(reinterpret_cast<std::uint64_t>(value.game_manager),"kManagerTickFieldOffset",4,&tick,&reason))continue;
  value.tick=static_cast<std::int32_t>(tick);
  *out=value;return true;
 }
 return false;
}
static bool process_range_is_readable(const void* ptr,std::size_t size);
static bool combat_range_has_flags(std::uint64_t address,std::size_t size,bool require_readable,bool require_executable){
 if(address==0||size==0||address>UINT64_MAX-size)return false;
 for(std::size_t index=0;index<size;){
  bool mapped=false,readable=false,writable=false,executable=false;
  address_region_facts(address+index,&mapped,&readable,&writable,&executable);
  if(!mapped||(require_readable&&!readable)||(require_executable&&!executable))return false;
  const auto chunk=static_cast<std::size_t>(4096-((address+index)&4095));
  if(size-index<=chunk)break;
  index+=chunk;
 }
 return true;
}
// Android combat_component_type_is:664-675 requires the owner backlink and both
// libg segment permissions before the virtual type getter may run. This port
// proves the same facts from vm_region protection bits (readable <=> PF_R,
// executable <=> PF_X) and additionally bounds the vtable pointer and the
// getter to the loaded image (the iOS counterpart of Android's libg PT_LOAD
// membership), then proves the getter's value: the exact movz-w0/ret (or
// mov w0,wzr) leaf shape is decoded, and any other executable getter is
// invoked through call_at's plain indirect call after that bound (call_at is
// not fault-guarded, so the image membership is what keeps the target inside
// the verified image), exactly as the Android block calls it.
static bool invoke_native_getter(std::uint64_t getter,std::uint64_t object,std::int32_t* type){
 if(!getter||!type)return false;const char* reason="";std::uint64_t value=0;
 if(!call_at(getter,CallShape::kU64OneArg,object,0,&value,&reason))return false;
 *type=static_cast<std::int32_t>(value);return true;
}
static bool pure_native_type(std::uint64_t object,std::size_t slot,std::int32_t* type){
 if(!object||!type)return false;
 std::uint64_t vp=0,getter=0;std::uint32_t a=0,b=0;
 if(!read_u64(object,&vp)||!combat_range_has_flags(vp,slot+sizeof(std::uint64_t),true,false))return false;
 const std::uint64_t extent=combat_image_extent();
 if(image_base==0||extent==0||vp<image_base||vp-image_base>=extent)return false;
 if(!read_u64(vp+slot,&getter)||!combat_range_has_flags(getter,sizeof(std::uint32_t),false,true)||getter<image_base||getter-image_base>=extent)return false;
 if(read_u32(getter,&a)&&read_u32(getter+4,&b)&&b==0xd65f03c0){
  if((a&0xffe0001fU)==0x52800000U){const auto n=static_cast<std::int32_t>((a>>5)&0xffffu);if(n<32){*type=n;return true;}}
  if(a==0x2a1f03e0U){*type=0;return true;}
 }
 return invoke_native_getter(getter,object,type);
}
static bool combat_component_type_is(std::uint64_t component,std::uint64_t owner,std::int32_t expected){
 if(!component||!owner)return false;
 std::uint64_t component_owner=0;std::int32_t type=-1;
 return read_u64(component+8,&component_owner)&&component_owner==owner&&pure_native_type(component,0x20,&type)&&type==expected;
}
static bool component_type(std::uint64_t component,std::uint64_t object,std::int32_t* type){
 if(!component||!object||!type)return false;
 std::uint64_t owner=0;return read_u64(component+8,&owner)&&owner==object&&pure_native_type(component,0x20,type);
}
static std::int32_t combat_object_kind(const void* object){
 if(!object)return -1;std::int32_t kind=-1;
 if(!pure_native_type(reinterpret_cast<std::uint64_t>(object),0x10,&kind))return -1;
 return kind>=0&&kind<32?kind:-1;
}
static bool read_combat_type_two(void*,const void*,std::int32_t*,std::int32_t*);
static bool read_live_combat_type_two(const void* object,std::int32_t* hp,std::int32_t* shield,std::int32_t* maximum_hp,std::int32_t* maximum_shield,bool* vector_valid,bool* type_present){
 if(!vector_valid||!type_present||!maximum_hp||!maximum_shield)return false;
 *vector_valid=false;*type_present=false;
 if(!object||!hp||!shield||!process_range_is_readable(object,0x28))return false;
 const auto o=reinterpret_cast<std::uint64_t>(object);std::uint64_t data=0;std::int32_t cap=0,count=0;
 if(!read_u64(o+0x18,&data)||!read_bytes(o+0x20,&cap,4)||!read_bytes(o+0x24,&count,4)||count<0||cap<count||cap>64||
    (count!=0&&(data==0||!process_range_is_readable(reinterpret_cast<void*>(data),static_cast<std::size_t>(count)*sizeof(void*)))))return false;
 *vector_valid=true;
 for(int i=0;i<count;++i){
  std::uint64_t c=0;
  if(!read_u64(data+static_cast<std::uint64_t>(i)*8,&c))continue;
  if(!c||!process_range_is_readable(reinterpret_cast<void*>(c),0x30)||!combat_component_type_is(c,o,2))continue;
  *type_present=true;
  if(!read_bytes(c+0x10,hp,4)||!read_bytes(c+0x14,maximum_hp,4)||!read_bytes(c+0x28,shield,4)||!read_bytes(c+0x2c,maximum_shield,4))return false;
  return cr_combat_damage::valid_hitpoint_state(*hp,*maximum_hp)&&*maximum_shield>=0&&*shield>=0&&*shield<=*maximum_shield;
 }
 return false;
}
static void capture_fact_kind_visibility(const void* object,CombatEntityFact* fact){
 const auto o=reinterpret_cast<std::uint64_t>(object);fact->object_kind=combat_object_kind(object);
 std::uint64_t data=0,component=0;std::int32_t cap=0,count=0;
 if(!read_u64(o+0x18,&data)||!read_bytes(o+0x20,&cap,4)||!read_bytes(o+0x24,&count,4)||count<0||cap<count||cap>64||(count&&!data))return;
 if(count<=3){fact->visibility_validated=true;fact->invisible_count=0;return;}
 if(!read_u64(data+24,&component))return;if(!component){fact->visibility_validated=true;fact->invisible_count=0;return;}
 std::int32_t type=-1,used=0,capacity=0,invisible=0;
 if(!component_type(component,o,&type)||type!=3||!read_bytes(component+0x20,&capacity,4)||!read_bytes(component+0x24,&used,4)||!read_bytes(component+0x34,&invisible,4)||used<0||capacity<used||capacity>64||invisible<0||invisible>used)return;
 fact->visibility_validated=true;fact->invisible_count=invisible;
}

static void capture_combat_entity(const void* ptr,void* om,CombatEntityFact* out){
 if(!out)return;
 *out={};
 if(!ptr){out->validated=true;return;}
 void** objects=nullptr;std::int32_t count=0;
 if(!read_combat_object_vector(om,&objects,&count))return;
 bool found=false;
 for(int i=0;i<count;++i){
  std::uint64_t candidate=0;
  if(!read_u64(reinterpret_cast<std::uint64_t>(objects)+static_cast<std::uint64_t>(i)*8,&candidate))return;
  if(candidate==reinterpret_cast<std::uint64_t>(ptr)){found=true;break;}
 }
 if(!found)return;
 const auto a=reinterpret_cast<std::uint64_t>(ptr);
 std::uint32_t id=0;if(!read_u32(a+8,&id)||!id)return;
 unsigned pointer_matches=0,id_matches=0;
 for(int i=0;i<count;++i){
  std::uint64_t candidate=0;std::uint32_t candidate_id=0;
  if(!read_u64(reinterpret_cast<std::uint64_t>(objects)+static_cast<std::uint64_t>(i)*8,&candidate))return;
  if(!candidate)continue;
  // Android native_object_id_is_unique_in_vector:2291-2317 walks the same
  // object vector with its cached range check. iOS reads every candidate with
  // read_u32 (read_bytes -> vm_read_overwrite); the vector is bounded by the
  // Android 100000 capacity and no iOS-only object cap is applied.
  if(!read_u32(candidate+8,&candidate_id)||!candidate_id)return;
  pointer_matches+=candidate==a;
  id_matches+=candidate_id==id;
 }
 if(pointer_matches!=1||id_matches!=1)return;
 if(!read_bytes(a+0x78,&out->owner,4)||!read_bytes(a+0x94,&out->object_index,4)||!read_bytes(a+0x98,&out->secondary_index,4)||!read_bytes(a+0xac,&out->card_id,4)||!read_bytes(a+0x7c,&out->position_x,4)||!read_bytes(a+0x80,&out->position_y,4))return;
 out->native_object_id=id;out->present=true;out->validated=true;capture_fact_kind_visibility(ptr,out);
}
static bool read_combat_type_two(void* component,const void* object,std::int32_t* hp,std::int32_t* shield){
 if(!component||!object||!hp||!shield||
    !combat_component_type_is(reinterpret_cast<std::uint64_t>(component),reinterpret_cast<std::uint64_t>(object),2))return false;
 const auto a=reinterpret_cast<std::uint64_t>(component);
 std::int32_t max_hp=0,max_shield=0;
 if(!read_bytes(a+0x10,hp,4)||!read_bytes(a+0x14,&max_hp,4)||!read_bytes(a+0x28,shield,4)||!read_bytes(a+0x2c,&max_shield,4))return false;
 return cr_combat_damage::valid_hitpoint_state(*hp,max_hp)&&max_shield>=0&&*shield>=0&&*shield<=max_shield;
}
// The loaded image's own Mach-O load-command geometry, not a fixed window:
// real (file-backed) LC_SEGMENT_64 vmaddr/vmsize spans every in-image address.
// 0x1895120 is the Android-base canonical action-vtable reference, not an
// address of the approved iOS image (its real span is ~0x1670000), so every
// actual iOS combat anchor stays inside this derived bound.
static std::uint64_t combat_image_extent(){
 static std::atomic<std::uint64_t> cached_base{0},cached_extent{0};
 const std::uint64_t base=image_base;if(base==0)return 0;
 if(cached_base.load(std::memory_order_acquire)==base)return cached_extent.load(std::memory_order_acquire);
 mach_header_64 header{};
 if(!read_bytes(base,&header,sizeof(header))||header.magic!=MH_MAGIC_64||header.sizeofcmds==0||header.sizeofcmds>0x100000)return 0;
 const std::uint64_t begin=base+sizeof(header),end=begin+header.sizeofcmds;
 if(end<begin)return 0;
 std::uint64_t minimum=UINT64_MAX,maximum=0,pos=begin;
 for(std::uint32_t i=0;i<header.ncmds;++i){
  load_command command{};
  if(pos+sizeof(command)>end||!read_bytes(pos,&command,sizeof(command))||command.cmdsize<sizeof(command)||pos+command.cmdsize>end)return 0;
  if(command.cmd==LC_SEGMENT_64){
   segment_command_64 segment{};
   if(command.cmdsize<sizeof(segment)||!read_bytes(pos,&segment,sizeof(segment)))return 0;
   if(segment.vmsize!=0&&segment.filesize!=0){
    if(segment.vmaddr<minimum)minimum=segment.vmaddr;
    if(segment.vmaddr<=UINT64_MAX-segment.vmsize&&segment.vmaddr+segment.vmsize>maximum)maximum=segment.vmaddr+segment.vmsize;
   }
  }
  pos+=command.cmdsize;
 }
 if(minimum==UINT64_MAX||maximum<=minimum)return 0;
 const std::uint64_t extent=maximum-minimum;
 if(extent>UINT64_C(0x100000000))return 0;
 cached_extent.store(extent,std::memory_order_release);cached_base.store(base,std::memory_order_release);
 return extent;
}
// Partial diagnostics: no unknown buff-shield value is fabricated. Original
// damage logic rejects a mismatching native applied amount; this is not AI capture.
static bool read_combat_buff_shield(const void* object,std::int32_t* out){return read_original_buff_shield(reinterpret_cast<std::uint64_t>(object),image_base,read_bytes,out);}
static bool exact_combat_projectile(const void*);
static void select_combat_public_source(const void* source,const CombatCaptureContext& context,CombatRawRecord* out){
 capture_combat_entity(source,context.object_manager,&out->immediate_source);
 out->source=out->immediate_source;
 if(!out->immediate_source.validated||!out->immediate_source.present||!exact_combat_projectile(source))return;
 out->projectile=out->immediate_source;
 std::uint64_t creator=0;if(!read_u64(reinterpret_cast<std::uint64_t>(source)+0x100,&creator))return;
 CombatEntityFact controller;capture_combat_entity(reinterpret_cast<void*>(creator),context.object_manager,&controller);
 if(controller.validated&&controller.present)out->source=controller;
 // Match original795-812: retain immediate projectile if creator is unavailable.
}

CombatRawRecord combat_base_record(const CombatCaptureContext &context, CombatRawKind kind,
                                   std::uintptr_t hook_offset) {
  CombatRawRecord record;
  record.generation = context.generation;
  record.state_epoch = context.state_epoch;
  record.tick = context.tick;
  record.kind = kind;
  record.hook_offset = hook_offset;
  return record;
}

// CU-000177: the FIRSTLIGHT_LOCAL_APP diagnostic log below is defined in
// namespace original_codec after this point; declare it there so both the log
// and append_combat_record() resolve the same function.
namespace original_codec { const char *combat_raw_kind_label(CombatRawKind kind); }

std::uint64_t publish_combat_record(CombatRawRecord record) {
#if defined(FIRSTLIGHT_LOCAL_APP)
  if(record.deployment.validated && (record.kind==CombatRawKind::CardPlay || record.kind==CombatRawKind::Spawn || record.kind==CombatRawKind::ProjectileSpawn)) {
    LOGI("local-app deployment kind=%s tick=%d owner=%d card=%u object=%u timeNs=%lld",original_codec::combat_raw_kind_label(record.kind),record.tick,
        record.deployment.owner,record.deployment.played_card_global_id,record.target.native_object_id,
        static_cast<long long>(probe_process_monotonic_now_ns()));
  }
#endif
  const std::uint64_t sequence = combatEvents().next_sequence.fetch_add(1, std::memory_order_acq_rel);
  record.sequence = sequence;
  CombatRingSlot &slot = combatEvents().event_ring[(sequence - 1) % kCombatEventRingCapacity];
  const std::uint64_t replaced = slot.published_sequence.exchange(0, std::memory_order_acq_rel);
  if (replaced != 0) {
    combatEvents().overflow_count.fetch_add(1, std::memory_order_relaxed);
  }
  slot.record = record;
  slot.published_sequence.store(sequence, std::memory_order_release);
  return sequence;
}

void store_combat_marker(CombatCausalMarker *markers, std::uint64_t state_epoch, std::uint32_t native_object_id,
                         std::uint64_t sequence, CombatTerminalReason reason = CombatTerminalReason::None) {
  if (markers == nullptr || native_object_id == 0 || sequence == 0) {
    return;
  }
  CombatCausalMarker *selected = nullptr;
  for (std::size_t index = 0; index < kCombatCausalMarkerCapacity; ++index) {
    CombatCausalMarker &marker = markers[index];
    if (marker.used && marker.state_epoch == state_epoch && marker.native_object_id == native_object_id) {
      selected = &marker;
      break;
    }
    if (!marker.used && selected == nullptr) {
      selected = &marker;
    }
  }
  if (selected == nullptr) {
    LOGE("combat capture rejected reason=causal-marker-capacity "
         "epoch=%llu nativeObjectId=%u sequence=%llu",
         static_cast<unsigned long long>(state_epoch), native_object_id, static_cast<unsigned long long>(sequence));
    combatEvents().rejected_capture_count.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  selected->used = true;
  selected->state_epoch = state_epoch;
  selected->native_object_id = native_object_id;
  selected->sequence = sequence;
  selected->terminal_reason = reason;
}

CombatCausalMarker consume_combat_marker(CombatCausalMarker *markers, std::uint64_t state_epoch,
                                         std::uint32_t native_object_id) {
  CombatCausalMarker result;
  if (markers == nullptr || native_object_id == 0) {
    return result;
  }
  for (std::size_t index = 0; index < kCombatCausalMarkerCapacity; ++index) {
    CombatCausalMarker &marker = markers[index];
    if (!marker.used || marker.state_epoch != state_epoch || marker.native_object_id != native_object_id) {
      continue;
    }
    result = marker;
    marker = {};
    return result;
  }
  return result;
}
std::int32_t combat_damage_hook(void *component, std::int32_t requested, std::int32_t metadata_two,
                                std::int32_t metadata_three, void *immediate_source, std::int32_t metadata_five,
                                void *auxiliary_six, void *auxiliary_seven, bool option_eight,
                                std::int32_t *applied_amount_out, bool option_ten,
                                bool option_eleven) {
  CombatCaptureContext context;
  CombatRawRecord record;
  const void *target_object = component == nullptr ? nullptr : read_object_field<const void *>(component, 0x08);
  bool capture = current_combat_capture_context(&context);
  if (capture) {
    record = combat_base_record(context, CombatRawKind::Damage, kCombatDamageOffset);
    capture_combat_entity(target_object, context.object_manager, &record.target);
    select_combat_public_source(immediate_source, context, &record);
    capture = record.target.validated && record.target.present &&
              read_combat_type_two(component, target_object, &record.pre_hp, &record.pre_builtin_shield);
    std::int32_t buff_shield = 0;
    if (capture && read_combat_buff_shield(target_object, &buff_shield)) {
      record.pre_buff_shield = buff_shield;
    }
  }

  const std::int32_t lethal = g_original_combat_damage(component, requested, metadata_two, metadata_three,
                                                       immediate_source, metadata_five, auxiliary_six, auxiliary_seven,
                                                       option_eight, applied_amount_out, option_ten, option_eleven);
  if (!capture) {
    return lethal;
  }

  if (!read_combat_type_two(component, target_object, &record.post_hp, &record.post_builtin_shield)) {
    LOGE("combat capture rejected reason=damage-post-state tick=%d "
         "targetNativeObjectId=%u",
         context.tick, record.target.native_object_id);
    combatEvents().rejected_capture_count.fetch_add(1, std::memory_order_relaxed);
    return lethal;
  }
  record.requested_amount = requested;
  record.lethal = (lethal & 1) != 0;
  std::int32_t expected_actual = 0;
  if (record.pre_builtin_shield > 0) {
    record.pool = CombatPool::BuiltInShield;
    expected_actual = record.pre_builtin_shield - record.post_builtin_shield;
  } else if (record.pre_buff_shield > 0) {
    record.pool = CombatPool::BuffShield;
    expected_actual = requested < record.pre_buff_shield ? requested : record.pre_buff_shield;
    if (expected_actual < 0) {
      expected_actual = 0;
    }
    record.post_buff_shield = record.pre_buff_shield - expected_actual;
  } else {
    record.pool = CombatPool::Hitpoints;
    expected_actual = record.pre_hp - record.post_hp;
  }
  const std::int32_t reported_native_actual = applied_amount_out == nullptr ? expected_actual : *applied_amount_out;
  const bool one_hitpoint_survival_clamp =
      record.pool == CombatPool::Hitpoints &&
      cr_combat_damage::is_one_hitpoint_survival_clamp(record.pre_hp, record.post_hp, requested, reported_native_actual,
                                                       record.lethal);
  // Berserker's exact native survival mechanic reports the pre-hit HP as
  // applied damage while retaining one observable HP. The combat event is
  // the state transition, so publish the proved HP delta for this one
  // fully identified clamp rather than poisoning the cumulative ring.
  const std::int32_t native_actual = one_hitpoint_survival_clamp ? expected_actual : reported_native_actual;
  const cr_combat_damage::CaptureDecision capture_decision =
      cr_combat_damage::classify_capture(expected_actual, native_actual, record.lethal);
  if (capture_decision == cr_combat_damage::CaptureDecision::IgnoreNoStateChange) {
    return lethal;
  }
  if (capture_decision == cr_combat_damage::CaptureDecision::RejectInconsistent) {
    LOGE("combat capture rejected reason=damage-amount-mismatch tick=%d "
         "targetNativeObjectId=%u requested=%d nativeActual=%d expectedActual=%d "
         "preHp=%d postHp=%d preBuiltInShield=%d postBuiltInShield=%d "
         "preBuffShield=%d postBuffShield=%d lethal=%d",
         context.tick, record.target.native_object_id, requested, native_actual, expected_actual, record.pre_hp,
         record.post_hp, record.pre_builtin_shield, record.post_builtin_shield, record.pre_buff_shield,
         record.post_buff_shield, record.lethal ? 1 : 0);
    combatEvents().rejected_capture_count.fetch_add(1, std::memory_order_relaxed);
    return lethal;
  }
  record.actual_amount = native_actual;
  const std::uint64_t damage_sequence = publish_combat_record(record);

  if (record.pool == CombatPool::BuiltInShield || record.pool == CombatPool::BuffShield) {
    CombatRawRecord shield_damage = record;
    shield_damage.kind = CombatRawKind::ShieldDamage;
    shield_damage.cause_sequence = damage_sequence;
    shield_damage.lethal = false;
    const std::uint64_t shield_damage_sequence = publish_combat_record(shield_damage);
    const bool broke = record.pool == CombatPool::BuiltInShield
                           ? record.pre_builtin_shield > 0 && record.post_builtin_shield == 0
                           : record.pre_buff_shield > 0 && record.post_buff_shield == 0;
    if (broke) {
      CombatRawRecord shield_break = shield_damage;
      shield_break.kind = CombatRawKind::ShieldBreak;
      shield_break.cause_sequence = shield_damage_sequence;
      publish_combat_record(shield_break);
    }
  }
  if (record.lethal) {
    CombatRawRecord death = record;
    death.kind = CombatRawKind::Death;
    death.cause_sequence = damage_sequence;
    const std::uint64_t death_sequence = publish_combat_record(death);
    store_combat_marker(combatEvents().death_markers, context.state_epoch, record.target.native_object_id, death_sequence);
  }
  return lethal;
}
#include "combat_impact_capture.h"
static thread_local unsigned remove_capture_depth=0;
static std::atomic<std::uint64_t> indexed_remove_calls{0};
static void (*g_original_indexed_remove)(void*,std::uint64_t,void*)=nullptr;
struct ImpactProbe {std::uint64_t vptr=0;std::uint32_t id=0;bool exact=false,capture=false,projectileMember=false,targetMember=false;std::int32_t result=0,preCount=-1,postCount=-1;};
static ImpactProbe impact_probes[8];
static std::atomic<unsigned> impact_probe_count{0};
static std::atomic<std::uint64_t> impact_outcomes[4]{}; // exhaustive diagnostic outcomes, not model input
static std::atomic<std::uint64_t> lifecycle_calls[4]{}; // spawn,impact,terminal,remove
static void (*g_original_combat_spawn)(void*,void*,std::int32_t,std::int32_t)=nullptr;
static void (*g_original_combat_remove)(void*,void*)=nullptr;
static std::int32_t (*g_original_combat_impact)(void*,void*,std::int32_t,std::int32_t,std::int32_t)=nullptr;
static void (*g_original_combat_terminal)(void*)=nullptr;
static void (*g_combat_remaining_spawn_observer)(void*,void*,std::int32_t)=nullptr;
static void (*g_combat_remaining_spawn_provenance_observer)(void*,void*,CombatRawRecord*)=nullptr;
static bool (*g_combat_remaining_remove_begin_observer)(void*,void*)=nullptr;
static void (*g_combat_remaining_remove_end_observer)(bool)=nullptr;
// B05: the remaining consumer of an already validated provenance frame. It
// owns the remaining ring record; this provider owns the combat record.
static CombatRemainingProvenanceNote g_remaining_provenance_note=nullptr;
// B05/CU-000493/494/509/511: the remaining reject counter bridge. Android
// increments the remaining ring rejectedCount in every remaining_reject
// branch; those branches live in this provider half, so the identity is
// handed back exactly once (the combat counters above stay as they are).
static CombatRemainingRejectNote g_remaining_reject_note=nullptr;
static CombatRemainingFact remaining_delivery_fact(const CombatEntityFact& fact){
  CombatRemainingFact out;
  out.validated=fact.validated;out.present=fact.present;out.visibility_validated=fact.visibility_validated;
  out.native_object_id=fact.native_object_id;out.owner=fact.owner;out.object_index=fact.object_index;
  out.secondary_index=fact.secondary_index;out.card_id=fact.card_id;out.object_kind=fact.object_kind;
  out.x=fact.position_x;out.y=fact.position_y;out.invisible_count=fact.invisible_count;
  return out;
}
constexpr std::uintptr_t kCombatSpawnOffset=0x616e4c,kCombatRemoveOffset=0x616f94;
constexpr std::uintptr_t kCombatImpactBoundaryOffset=0x61a324,kCombatProjectileTerminalOffset=0x619084;
static const auto& g_libg_base=image_base;
static void note_action_spawn_assignment(void* manager,void* object);
static bool process_range_is_readable(const void* ptr,std::size_t size){
 const auto a=reinterpret_cast<std::uint64_t>(ptr);if(!a||!size||a>UINT64_MAX-size)return false;
 for(std::size_t i=0;i<size;){bool mapped=false,readable=false,w=false,x=false;address_region_facts(a+i,&mapped,&readable,&w,&x);if(!mapped||!readable)return false;const auto chunk=4096-((a+i)&4095);if(size-i<=chunk)break;i+=chunk;}
 return true;
}
// Android read_combat_object_vector:349-362. The capacity bound is the Android
// 100000; the iOS-only 256-object truncation is gone (it made a >256-object
// match fail closed instead of capturing). The range readability guard is the
// fault-free equivalent of the Android direct-index read: an unreadable range
// is a rejected capture, never a fault.
static bool read_combat_object_vector(void* manager,void*** data,std::int32_t* count){
 if(!manager||!data||!count)return false;
 std::uint64_t address=0;std::int32_t cap=0,n=0;const auto m=reinterpret_cast<std::uint64_t>(manager);
 if(!read_u64(m+8,&address)||!read_bytes(m+16,&cap,4)||!read_bytes(m+20,&n,4)||n<0||cap<n||cap>100000||
    (n&&(!address||!process_range_is_readable(reinterpret_cast<void*>(address),static_cast<std::size_t>(n)*8))))return false;
 *data=reinterpret_cast<void**>(address);*count=n;return true;
}
// Android combat_object_manager_from_game_manager:364-371. The anchors are the
// same three field offsets the iOS configure path already owns
// (kManagerWorldFieldOffset=0xA8, kLiveWorldPlayerArrayOffset=0xE0,
// kLivePlayerObjectManagerOffset=0x10).
static void* combat_object_manager_from_game_manager(void* game_manager){
 if(game_manager==nullptr)return nullptr;
 std::uint64_t world=0,player_zero=0,object_manager=0;const char* reason="";
 if(!read_field(reinterpret_cast<std::uint64_t>(game_manager),"kManagerWorldFieldOffset",8,&world,&reason)||world==0)return nullptr;
 if(!read_field(world,"kLiveWorldPlayerArrayOffset",8,&player_zero,&reason)||player_zero==0)return nullptr;
 if(!read_field(player_zero,"kLivePlayerObjectManagerOffset",8,&object_manager,&reason))return nullptr;
 return reinterpret_cast<void*>(object_manager);
}
// Android bind_combat_event_object_manager:403-415: only the currently bound
// game manager may (re)derive the object manager, and the derived vector must
// be readable before the store is published.
static void bind_combat_event_object_manager(void* game_manager){
 if(game_manager==nullptr||combatEvents().game_manager.load(std::memory_order_acquire)!=game_manager)return;
 void* object_manager=combat_object_manager_from_game_manager(game_manager);
 void** objects=nullptr;std::int32_t count=0;
 if(read_combat_object_vector(object_manager,&objects,&count)){
  (void)objects;(void)count;
  combatEvents().object_manager.store(object_manager,std::memory_order_release);
 }
}
// Android end_combat_event_epoch:417-424: a mismatched manager is ignored; a
// match closes the epoch and clears BOTH manager stores (no stale pointers
// survive until the next begin).
static void end_combat_event_epoch(void* game_manager, std::uint64_t generation = 0,
                                   std::uint64_t state_epoch = 0) {
 std::lock_guard<std::mutex> lock(combatEvents().epoch_mutex);
 if(game_manager!=nullptr&&combatEvents().game_manager.load(std::memory_order_acquire)!=game_manager)return;
 if (generation != 0 && (combatEvents().generation.load() != generation ||
                        combatEvents().state_epoch.load() != state_epoch)) return;
 dagger_end_owned_epoch();
 // Home closes the same capture as a generation-scoped teardown.
 // Physical bindings (locally_bound) survive for the next prepare.
 // A detached analysis window does not own the shared capture gate.
 if (::crprobe::replay::detached) {
  ::crprobe::replay::detached->combat_bound = false;
 } else {
  g_combat_hooks_enabled.store(false, std::memory_order_release);
  g_combat_hooks_attested.store(false, std::memory_order_release);
  g_combat_hooks_installed.store(false, std::memory_order_release);
 }
 combatEvents().epoch_active.store(false,std::memory_order_release);
 combatEvents().object_manager.store(nullptr,std::memory_order_release);
 combatEvents().game_manager.store(nullptr,std::memory_order_release);
}
static bool exact_combat_projectile(const void* object){
 const auto a=reinterpret_cast<std::uint64_t>(object);std::uint64_t vptr=0,getter=0,data=0;std::uint32_t mov=0,ret=0,id=0;
 if(!a||!read_u64(a,&vptr)||vptr!=image_base+0x1423740||!read_u64(vptr+0x10,&getter)||getter!=image_base+0x6187b8||
    !read_u32(getter,&mov)||mov!=0x52800080||!read_u32(getter+4,&ret)||ret!=0xd65f03c0||!read_u64(a+0x48,&data)||!data)return false;
 // Android combat_event_telemetry.inc:775-777: objectData@0x48, then the
 // engine LogicDataType getter must return 0x0a and dataGlobalId@0x40 is
 // non-zero. 0x500CFC is the generated-table iOS mapping of that Android
 // anchor (probe_offsets_generated.h:233), the same function the live entity
 // reader calls through call_at at probe_observe_entities.cpp:969.
 std::uint64_t type=0;const char* reason="";
 if(!call_at(image_base+0x500CFC,CallShape::kU64OneArg,data,0,&type,&reason)||static_cast<std::int32_t>(type)!=0x0a)return false;
 return read_u32(data+0x40,&id)&&id!=0;
}
static void capture_projectile_routes(const void* projectile,void* om,CombatEntityFact* source,CombatEntityFact* target,std::int32_t* x,std::int32_t* y){
 if(!exact_combat_projectile(projectile))return;
 capture_combat_entity(read_object_field<const void*>(projectile,0x100),om,source);
 capture_combat_entity(read_object_field<const void*>(projectile,0x108),om,target);
 if(x)*x=read_object_field<std::int32_t>(projectile,0x120);
 if(y)*y=read_object_field<std::int32_t>(projectile,0x124);
}

void combat_spawn_hook(void *object_manager, void *object, std::int32_t option, std::int32_t commit_to_live) {
  lifecycle_calls[0].fetch_add(1,std::memory_order_relaxed);
  const void *const caller_return = __builtin_return_address(0);
  g_original_combat_spawn(object_manager, object, option, commit_to_live);
  // The stock entry writes child+0x08 at iOS 0x616e90 before its live-vector branch.
  note_action_spawn_assignment(object_manager, object);
  if (g_combat_remaining_spawn_observer != nullptr) {
    g_combat_remaining_spawn_observer(object_manager, object, commit_to_live);
  }
  if (commit_to_live == 0) {
    return;
  }
  CombatCaptureContext context;
  if (!current_combat_capture_context(&context)) {
    return;
  }
  if (context.object_manager == nullptr) {
    combatEvents().object_manager.store(object_manager, std::memory_order_release);
    context.object_manager = object_manager;
  }
  if (context.object_manager != object_manager) {
    return;
  }
  CombatRawRecord record = combat_base_record(context, CombatRawKind::Spawn, kCombatSpawnOffset);
  const std::uintptr_t caller_raw = reinterpret_cast<std::uintptr_t>(caller_return);
  record.caller_offset = caller_return == nullptr || caller_raw < g_libg_base ? 0 : caller_raw - g_libg_base;
  capture_combat_entity(object, object_manager, &record.target);
  if (!record.target.validated || !record.target.present) {
    return;
  }
  // Remaining-runtime owns producer scopes such as an exact AEO tick. It
  // may fill source/immediateSource only after it has independently proved
  // the enclosing producer and both live identities. Generic spawns retain
  // their existing all-absent provenance.
  if (g_combat_remaining_spawn_provenance_observer != nullptr) {
    g_combat_remaining_spawn_provenance_observer(object_manager, object, &record);
  }
  if (combatEventsThread().active_deployment.validated && combatEventsThread().active_deployment.generation == context.generation &&
      combatEventsThread().active_deployment.state_epoch == context.state_epoch) {
    record.deployment = combatEventsThread().active_deployment;
    if (combatEventsThread().active_deployment.owner >= 0 && combatEventsThread().active_deployment.owner < kPlayerCount) {
      combatEventsThread().pending_deployments[combatEventsThread().active_deployment.owner] = {};
    }
  } else if (record.target.owner >= 0 && record.target.owner < kPlayerCount) {
    const CombatDeploymentContext &pending = combatEventsThread().pending_deployments[record.target.owner];
    const bool card_identity_matches =
        record.target.card_id > 0 &&
        (static_cast<std::uint32_t>(record.target.card_id) == pending.played_card_global_id ||
         (pending.effective_card_global_id != 0 &&
          static_cast<std::uint32_t>(record.target.card_id) == pending.effective_card_global_id));
    if (pending.validated && pending.generation == context.generation && pending.state_epoch == context.state_epoch &&
        pending.consumed_tick == context.tick && card_identity_matches) {
      record.deployment = pending;
    }
  }
  if (exact_combat_projectile(object)) {
    record.kind = CombatRawKind::ProjectileSpawn;
    record.projectile = record.target;
    capture_projectile_routes(object, object_manager, &record.route_source_after, &record.route_target_after,
                              &record.destination_after_x, &record.destination_after_y);
    record.source = record.route_source_after;
  }
  publish_combat_record(record);
}

bool combat_try_pointer_membership(void *object_manager, const void *object, bool *is_member) {
  if (is_member == nullptr) {
    return false;
  }
  *is_member = false;
  void **objects = nullptr;
  std::int32_t count = 0;
  if (!read_combat_object_vector(object_manager, &objects, &count)) {
    return false;
  }
  for (std::int32_t index = 0; index < count; ++index) {
    if (objects[index] == object) {
      *is_member = true;
      break;
    }
  }
  return true;
}

void combat_remove_hook(void *object_manager, void *object) {
  lifecycle_calls[3].fetch_add(1,std::memory_order_relaxed);
  ++remove_capture_depth;
  const bool remaining_capture = g_combat_remaining_remove_begin_observer != nullptr &&
                                 g_combat_remaining_remove_begin_observer(object_manager, object);
  CombatCaptureContext context;
  CombatRawRecord record;
  bool capture = current_combat_capture_context(&context) && context.object_manager == object_manager && remove_capture_depth==1;
  if (capture) {
    record = combat_base_record(context, CombatRawKind::Despawn, kCombatRemoveOffset);
    capture_combat_entity(object, object_manager, &record.target);
    capture = record.target.validated && record.target.present;
    if (capture && exact_combat_projectile(object)) {
      record.projectile = record.target;
      capture_projectile_routes(object, object_manager, &record.route_source_before, &record.route_target_before,
                                &record.destination_before_x, &record.destination_before_y);
      record.source = record.route_source_before;
    }
  }
  g_original_combat_remove(object_manager, object);
  --remove_capture_depth;
  bool member_after = false;
  const bool membership_known = combat_try_pointer_membership(object_manager, object, &member_after);
  const bool absent_after = membership_known && !member_after;
  if (remaining_capture && g_combat_remaining_remove_end_observer != nullptr) {
    g_combat_remaining_remove_end_observer(absent_after);
  }
  if (!capture || !absent_after) {
    return;
  }
  const CombatCausalMarker death =
      consume_combat_marker(combatEvents().death_markers, context.state_epoch, record.target.native_object_id);
  const CombatCausalMarker terminal =
      consume_combat_marker(combatEvents().terminal_markers, context.state_epoch, record.target.native_object_id);
  if (death.used) {
    record.cause_sequence = death.sequence;
  } else if (terminal.used) {
    record.cause_sequence = terminal.sequence;
    record.terminal_reason = terminal.terminal_reason;
  }
  publish_combat_record(record);
}
std::int32_t combat_impact_hook(void *projectile, void *candidate, std::int32_t collision_x, std::int32_t collision_y,
                                std::int32_t collision_z) {
  lifecycle_calls[1].fetch_add(1,std::memory_order_relaxed);
  (void)collision_z;
  CombatCaptureContext context;
  CombatRawRecord record;
  std::int32_t pre_count = -1;
  std::int32_t pre_capacity = -1;
  bool capture = current_combat_capture_context(&context) && exact_combat_projectile(projectile);
  if (capture) {
    record = combat_base_record(context, CombatRawKind::ProjectileImpact, kCombatImpactBoundaryOffset);
    capture_combat_entity(projectile, context.object_manager, &record.projectile);
    capture_combat_entity(candidate, context.object_manager, &record.target);
    capture_projectile_routes(projectile, context.object_manager, &record.route_source_before,
                              &record.route_target_before, &record.destination_before_x, &record.destination_before_y);
    record.source = record.route_source_before;
    record.destination_after_x = collision_x;
    record.destination_after_y = collision_y;
    pre_capacity = read_object_field<std::int32_t>(projectile, 0x68);
    pre_count = read_object_field<std::int32_t>(projectile, 0x6c);
    capture = record.projectile.validated && record.projectile.present && record.target.validated &&
              record.target.present && pre_count >= 0 && pre_capacity >= pre_count && pre_capacity <= 100000;
  }
  const unsigned probe_index=impact_probe_count.fetch_add(1);
  ImpactProbe probe;
  read_u64(reinterpret_cast<std::uint64_t>(projectile),&probe.vptr);
  read_u32(reinterpret_cast<std::uint64_t>(projectile)+8,&probe.id);
  probe.exact=exact_combat_projectile(projectile);probe.capture=capture;probe.projectileMember=record.projectile.validated&&record.projectile.present;probe.targetMember=record.target.validated&&record.target.present;probe.preCount=pre_count;
  const std::int32_t result = g_original_combat_impact(projectile, candidate, collision_x, collision_y, collision_z);
  probe.result=result;probe.postCount=read_object_field<std::int32_t>(projectile,0x6c);
  if(probe_index<8)impact_probes[probe_index]=probe;
  if((result&1)==0){impact_outcomes[0].fetch_add(1);return result;}
  if(!capture){impact_outcomes[1].fetch_add(1);return result;}
  const std::int32_t post_count = read_object_field<std::int32_t>(projectile, 0x6c);
  const std::int32_t post_capacity = read_object_field<std::int32_t>(projectile, 0x68);
  const std::int32_t *const processed = read_object_field<const std::int32_t *>(projectile, 0x60);
  const bool processed_readable =
      processed != nullptr && post_count > 0 && post_count <= 100000 &&
      process_range_is_readable(processed, static_cast<std::size_t>(post_count) * sizeof(*processed));
  const cr_combat_impact::ProcessedTargetDecision target_decision =
      processed_readable ? cr_combat_impact::classify_processed_target_append(
                               processed, pre_count, post_count, post_capacity, record.target.native_object_id)
                         : cr_combat_impact::ProcessedTargetDecision::RejectBounds;
  if (target_decision != cr_combat_impact::ProcessedTargetDecision::Publish) {
    impact_outcomes[2].fetch_add(1);
    const std::int32_t last_processed = processed_readable ? processed[post_count - 1] : -1;
    LOGE("combat capture rejected reason=impact-processed-target tick=%d "
         "projectileNativeObjectId=%u targetNativeObjectId=%u "
         "preCount=%d preCapacity=%d postCount=%d postCapacity=%d "
         "processedReadable=%d decision=%d lastProcessed=%d result=%d",
         context.tick, record.projectile.native_object_id, record.target.native_object_id, pre_count, pre_capacity,
         post_count, post_capacity, processed_readable ? 1 : 0, static_cast<std::int32_t>(target_decision),
         last_processed, result);
    combatEvents().rejected_capture_count.fetch_add(1, std::memory_order_relaxed);
    return result;
  }
  const std::uint64_t sequence = publish_combat_record(record);
  impact_outcomes[sequence?3:2].fetch_add(1);
  if (read_object_field<std::uint8_t>(projectile, 0x170) != 0) {
    store_combat_marker(combatEvents().terminal_markers, context.state_epoch, record.projectile.native_object_id, sequence,
                        CombatTerminalReason::ObjectImpact);
  }
  return result;
}

constexpr std::uintptr_t kCombatExpireSourceLostCallOffset=0x61aafc;
constexpr std::uintptr_t kCombatExpireSourceLostReturnOffset=0x61ab00;
constexpr std::uintptr_t kCombatExpireCancelCallOffset=0x61aca4;
constexpr std::uintptr_t kCombatExpireCancelReturnOffset=0x61aca8;
static void classify_terminal_caller(std::uintptr_t caller_offset, CombatRawKind* kind,
                                     CombatTerminalReason* reason, std::uintptr_t* hook_offset) {
  *kind = CombatRawKind::ProjectileTerminal;
  *reason = CombatTerminalReason::Unknown;
  *hook_offset = kCombatProjectileTerminalOffset;
  if (caller_offset == kCombatExpireSourceLostReturnOffset) {
    *kind = CombatRawKind::ProjectileExpire;
    *reason = CombatTerminalReason::SourceLost;
    *hook_offset = kCombatExpireSourceLostCallOffset;
  } else if (caller_offset == kCombatExpireCancelReturnOffset) {
    *kind = CombatRawKind::ProjectileExpire;
    *reason = CombatTerminalReason::NonimpactCancel;
    *hook_offset = kCombatExpireCancelCallOffset;
  }
}

void combat_terminal_hook(void *projectile) {
  lifecycle_calls[2].fetch_add(1,std::memory_order_relaxed);
  CombatCaptureContext context;
  CombatRawRecord record;
  const void *const caller_return = __builtin_return_address(0);
  const std::uintptr_t caller_offset =
      caller_return == nullptr || reinterpret_cast<std::uintptr_t>(caller_return) < g_libg_base
          ? 0
          : reinterpret_cast<std::uintptr_t>(caller_return) - g_libg_base;
  bool capture = current_combat_capture_context(&context) && exact_combat_projectile(projectile) &&
                 read_object_field<std::uint8_t>(projectile, 0x170) == 0;
  if (capture) {
    CombatRawKind kind = CombatRawKind::ProjectileTerminal;
    CombatTerminalReason reason = CombatTerminalReason::Unknown;
    std::uintptr_t hook_offset = kCombatProjectileTerminalOffset;
    classify_terminal_caller(caller_offset,&kind,&reason,&hook_offset);
    record = combat_base_record(context, kind, hook_offset);
    record.caller_offset = caller_offset;
    record.terminal_reason = reason;
    capture_combat_entity(projectile, context.object_manager, &record.projectile);
    capture_projectile_routes(projectile, context.object_manager, &record.route_source_before,
                              &record.route_target_before, &record.destination_before_x, &record.destination_before_y);
    record.source = record.route_source_before;
    record.target = record.route_target_before;
    capture = record.projectile.validated && record.projectile.present;
  }
  g_original_combat_terminal(projectile);
  if (capture && read_object_field<std::uint8_t>(projectile, 0x170) != 0) {
    record.destination_after_x = read_object_field<std::int32_t>(projectile, 0x120);
    record.destination_after_y = read_object_field<std::int32_t>(projectile, 0x124);
    const std::uint64_t sequence = publish_combat_record(record);
    store_combat_marker(combatEvents().terminal_markers, context.state_epoch, record.projectile.native_object_id, sequence,
                        record.terminal_reason);
  }
}
void combat_remove_index_hook(void *object_manager, std::uint64_t index, void *object) {
  indexed_remove_calls.fetch_add(1,std::memory_order_relaxed);
  ++remove_capture_depth;
  const bool remaining_capture = g_combat_remaining_remove_begin_observer != nullptr &&
                                 g_combat_remaining_remove_begin_observer(object_manager, object);
  CombatCaptureContext context;
  CombatRawRecord record;
  bool capture = current_combat_capture_context(&context) && context.object_manager == object_manager && remove_capture_depth==1;
  if (capture) {
    record = combat_base_record(context, CombatRawKind::Despawn, 0x616fe0);
    capture_combat_entity(object, object_manager, &record.target);
    capture = record.target.validated && record.target.present;
    if (capture && exact_combat_projectile(object)) {
      record.projectile = record.target;
      capture_projectile_routes(object, object_manager, &record.route_source_before, &record.route_target_before,
                                &record.destination_before_x, &record.destination_before_y);
      record.source = record.route_source_before;
    }
  }
  g_original_indexed_remove(object_manager, index, object);
  --remove_capture_depth;
  bool member_after = false;
  const bool membership_known = combat_try_pointer_membership(object_manager, object, &member_after);
  const bool absent_after = membership_known && !member_after;
  if (remaining_capture && g_combat_remaining_remove_end_observer != nullptr) {
    g_combat_remaining_remove_end_observer(absent_after);
  }
  if (!capture || !absent_after) {
    return;
  }
  const CombatCausalMarker death =
      consume_combat_marker(combatEvents().death_markers, context.state_epoch, record.target.native_object_id);
  const CombatCausalMarker terminal =
      consume_combat_marker(combatEvents().terminal_markers, context.state_epoch, record.target.native_object_id);
  if (death.used) {
    record.cause_sequence = death.sequence;
  } else if (terminal.used) {
    record.cause_sequence = terminal.sequence;
    record.terminal_reason = terminal.terminal_reason;
  }
  publish_combat_record(record);
}
struct NativeCardSelection {std::uint64_t card_data=0,secondary_data=0;std::uint32_t packed=0;};
static ::crprobe::replay::WorldLocal<MatchState> armed_matches;
static std::atomic<std::uint64_t> consume_calls{0};
static void (*g_original_combat_consume_card)(void*,const NativeCardSelection*,std::int32_t,std::int32_t,std::int32_t,std::int32_t)=nullptr;
constexpr std::uintptr_t kCombatConsumeCardOffset=0x625e1c;
// The consume-card hook's CANONICAL identity in the shared contract
// (FL-Royale baseline probe combat_event_telemetry.inc:30
// `kCombatConsumeCardOffset = 0x00f38a68`).  The iOS binding lives at 0x625e1c
// (probe_eta_image_pin.h:24; hook-remaining-reconciliation.md:80 maps the
// Android canonical site to this iOS entry), but the emitted combatEvents
// contract fields `hookOffset` / `deploymentContext.consumeHookOffset` must
// carry the canonical identity the AI validates
// (rich_telemetry_adapter.py:1026,1260 == COMBAT_CONSUME_CARD_HOOK_OFFSET =
// 0xF38A68).  Emitting the iOS address here is what the carrier rejected.
constexpr std::uintptr_t kCombatConsumeCardCanonicalOffset = 0xF38A68;
// Android read_player_state:3035-3052 + read_card_state:3065-3083, combat-owned
// subset used by capture_combat_deployment:499-558. The owner's LIVE deck-slot
// vector (world+owner*8 -> deck, deck+kLiveDeckSlotVectorOffset vector) must
// bound the slot (count <= kCombatMaxDeckSlots=8) and the slot's card data must
// be the exact slot card data the caller-time identity proof produced. The
// anchors are the same field offsets probe_engine_bridge.cpp uses for
// build_deploy_selection, so the values are live engine state, not a re-derived
// guess.
static std::uint64_t read_combat_deck_state(std::uint64_t world,std::int32_t owner,std::int32_t deck_slot){
 if(!world||owner<0||owner>=kPlayerCount||deck_slot<0||deck_slot>=8)return 0;
 std::uint64_t deck_array=0,vector_offset=0,slot_card_data_offset=0;const char* reason="";
 if(!offset_lookup("kLiveWorldDeckArrayOffset",&deck_array,&reason)||
    !offset_lookup("kLiveDeckSlotVectorOffset",&vector_offset,&reason)||
    !offset_lookup("kLiveDeckSlotCardDataOffset",&slot_card_data_offset,&reason))return 0;
 std::uint64_t deck=0,data=0,slot_pointer=0,card_data=0;std::int32_t capacity=0,count=0;
 if(!read_u64(world+deck_array+static_cast<std::uint64_t>(owner)*8,&deck)||!deck)return 0;
 if(!read_u64(deck+vector_offset,&data)||!read_bytes(deck+vector_offset+8,&capacity,4)||
    !read_bytes(deck+vector_offset+12,&count,4)||count<0||capacity<count||capacity>32||count>8||
    (count&&!data)||deck_slot>=count)return 0;
 if(!read_u64(data+static_cast<std::uint64_t>(deck_slot)*8,&slot_pointer)||!slot_pointer)return 0;
 if(!read_u64(slot_pointer+slot_card_data_offset,&card_data))return 0;
 return card_data;
}
// Android read_player_state:3035-3052, the subset capture_combat_deployment
// :499-558 consumes. Every candidate owner must expose a live player root,
// identity root and deck root, and the deck/hand/cycle vectors must satisfy
// the Android read_native_vector bounds; an unreadable hand or cycle vector
// therefore rejects the deployment instead of being silently ignored.
static bool combat_vector_is_readable(std::uint64_t object,std::uint64_t offset,std::int32_t maximum_capacity){
 if(!object)return false;
 std::uint64_t data=0;std::int32_t capacity=0,count=0;
 if(!read_u64(object+offset,&data)||!read_bytes(object+offset+8,&capacity,4)||!read_bytes(object+offset+12,&count,4))return false;
 return count>=0&&capacity>=count&&capacity<=maximum_capacity&&(count==0||data!=0);
}
static bool read_combat_player_state(std::uint64_t world,std::int32_t owner,std::uint64_t* player_out,
                                     std::uint64_t* account_out=nullptr){
 if(!world||!player_out||owner<0||owner>=kPlayerCount)return false;
 std::uint64_t players=0,stride=0,identities=0,decks=0;const char* reason="";
 if(!offset_lookup("kLiveWorldPlayerArrayOffset",&players,&reason)||
    !offset_lookup("kLiveWorldPlayerStride",&stride,&reason)||
    !offset_lookup("kLiveWorldIdentityArrayOffset",&identities,&reason)||
    !offset_lookup("kLiveWorldDeckArrayOffset",&decks,&reason))return false;
 std::uint64_t player=0,identity=0,deck=0;
 if(!read_u64(world+players+static_cast<std::uint64_t>(owner)*stride,&player)||!player)return false;
 if(!read_u64(world+identities+static_cast<std::uint64_t>(owner)*stride,&identity)||!identity)return false;
 if(!read_u64(world+decks+static_cast<std::uint64_t>(owner)*8,&deck)||!deck)return false;
 if(!combat_vector_is_readable(deck,0x20,32)||!combat_vector_is_readable(player,0x220,16)||
    !combat_vector_is_readable(player,0x230,32))return false;
 *player_out=player;if(account_out)*account_out=identity;return true;
}

struct QueuedDeployCommand {
  std::uint32_t account_high=0, effective_card=0, packed=0;
  std::uint64_t account_low=0;
};

// FirstLight d7d7deb cr_replay_probe.cpp:5831-5846. Both the local product and
// diagnostic append paths emit this exact ct=86 shape. Parse its numbers
// with range checks because the diagnostic path also accepts supplied JSON.
static bool parse_queued_deploy_command(std::string_view json,QueuedDeployCommand* command) {
  auto field=[&](std::string_view prefix,auto& value) {
    if (json.substr(0,prefix.size())!=prefix) return false;
    json.remove_prefix(prefix.size());
    const auto parsed=std::from_chars(json.data(),json.data()+json.size(),value);
    if (parsed.ec!=std::errc{}) return false;
    json.remove_prefix(static_cast<std::size_t>(parsed.ptr-json.data()));
    return true;
  };
  std::int32_t tick=0,due=0,x=0,y=0;
  return field("{\"ct\":86,\"c\":{\"t\":",tick) && field(",\"t2\":",due) &&
         field(",\"idHi\":",command->account_high) && field(",\"idLo\":",command->account_low) &&
         field(",\"px\":",x) && field(",\"py\":",y) &&
         field(",\"sid\":-1,\"sel\":{\"os\":",command->effective_card) &&
         field(",\"pd\":",command->packed) && json=="}}}";
}

static void remember_enqueued_mirror_descriptor(std::uint64_t manager,const char* command_json) {
  QueuedDeployCommand command{};
  if (!command_json || !parse_queued_deploy_command(command_json,&command) ||
      cr_combat_deployment::form_code(command.packed)!=cr_combat_deployment::kBasicFormCode) return;
  const auto slot=static_cast<std::int32_t>((command.packed>>22)&0x3fU)-1;
  if (slot<0 || slot>=8) return;
  CombatCaptureContext capture{};
  if (!current_combat_capture_context(&capture) ||
      reinterpret_cast<std::uint64_t>(capture.game_manager)!=manager) return;
  std::uint64_t world=0,high_offset=0,low_offset=0;
  const char* reason="";
  if (!read_field(manager,"kManagerWorldFieldOffset",8,&world,&reason) || !world ||
      !offset_lookup("kLiveIdentityAccountIdHighOffset",&high_offset,&reason) ||
      !offset_lookup("kLiveIdentityAccountIdLowOffset",&low_offset,&reason)) return;
  for (int owner=0;owner<kPlayerCount;++owner) {
    std::uint64_t player=0,account=0;
    std::uint32_t high=0,low=0;
    if (!read_combat_player_state(world,owner,&player,&account) ||
        !read_u32(account+high_offset,&high) || !read_u32(account+low_offset,&low) ||
        high!=command.account_high || low!=command.account_low) continue;
    const auto root=read_combat_deck_state(world,owner,slot);
    std::uint32_t root_id=0,effective_id=0;
    if (!root || !read_u32(root+0x40,&root_id) || root_id!=cr_combat_deployment::kMirrorCardGlobalId) return;
    MatchState selection{};
    selection.valid=true;
    selection.world=world;
    HookSelectionIdentity descriptor{};
    if (!engine_hook_selection_identity(selection,image_base,owner,slot,&descriptor) ||
        descriptor.player!=player || descriptor.slot_card_data!=root || descriptor.card_data!=root ||
        descriptor.packed!=command.packed || !descriptor.secondary_data ||
        !read_u32(descriptor.secondary_data+0x40,&effective_id) || effective_id!=command.effective_card) return;
    const cr_combat_deployment::QueuedMirrorProof proof{
        false,capture.generation,capture.state_epoch,owner,slot,capture.tick,
        {descriptor.card_data,descriptor.secondary_data,descriptor.packed}};
    std::lock_guard<std::mutex> lock(combatEvents().queued_mirror_mutex);
    if (!combatEvents().epoch_active.load(std::memory_order_acquire) ||
        !::crprobe::replay::combat_gate(g_combat_hooks_enabled.load(std::memory_order_acquire)) ||
        combatEvents().game_manager.load(std::memory_order_acquire)!=capture.game_manager ||
        combatEvents().generation.load(std::memory_order_acquire)!=capture.generation ||
        combatEvents().state_epoch.load(std::memory_order_acquire)!=capture.state_epoch) return;
    if (!combatEvents().queued_mirror_proofs.remember(proof)) {
      LOGE("combat capture rejected reason=queued-mirror-proof-capacity tick=%d owner=%d",capture.tick,owner);
      combatEvents().rejected_capture_count.fetch_add(1,std::memory_order_relaxed);
    }
    return;
  }
}

static bool capture_combat_deployment(const CombatCaptureContext& capture,void* owner_root,
    const NativeCardSelection* descriptor,CombatDeploymentContext* result){
 if(!result)return false;*result={};NativeCardSelection selection{};
 if(!capture.game_manager||!capture.object_manager||!owner_root||!descriptor||!read_bytes(reinterpret_cast<std::uint64_t>(descriptor),&selection,20)||!selection.card_data)return false;
 const auto form=static_cast<std::int32_t>(selection.packed&15u);const auto slot=static_cast<std::int32_t>((selection.packed>>22)&63u)-1;const auto cost=static_cast<std::int32_t>(selection.packed>>28);
 if(form<0||form>5||slot<0||slot>=8)return false;
 void** objects=nullptr;std::int32_t count=0;if(!read_combat_object_vector(capture.object_manager,&objects,&count))return false;
 int owner=-1;
 for(int candidate=0;candidate<kPlayerCount;++candidate){std::uint64_t player=0;if(!read_combat_player_state(armed_matches.get().world,candidate,&player))return false;if(player==reinterpret_cast<std::uint64_t>(owner_root)){if(owner!=-1)return false;owner=candidate;}}
 if(owner<0)return false;
 const auto root=read_combat_deck_state(armed_matches.get().world,owner,slot);
 std::uint32_t root_id=0;
 if(!root || !read_u32(root+0x40,&root_id) || static_cast<std::int32_t>(root_id)<=0){
  LOGE("deployment validation rejected at live-player-card-state owner=%d slot=%d",owner,slot);
  return false;
 }
 HookSelectionIdentity identity{};
 const bool rebuilt_available=engine_hook_selection_identity(armed_matches.get(),image_base,owner,slot,&identity);
 if(rebuilt_available && (identity.player!=reinterpret_cast<std::uint64_t>(owner_root) ||
     identity.slot_card_data!=root || identity.card_id!=root_id))return false;
 const cr_combat_deployment::DescriptorIdentity consumed{selection.card_data,selection.secondary_data,selection.packed},rebuilt{identity.card_data,identity.secondary_data,identity.packed};
 bool mirror=false;
 if(selection.card_data!=root){
  std::lock_guard<std::mutex> lock(combatEvents().queued_mirror_mutex);
  const bool queued=combatEvents().queued_mirror_proofs.consume(
      root_id,root,consumed,capture.generation,capture.state_epoch,owner,slot,capture.tick);
  mirror=queued || (rebuilt_available && cr_combat_deployment::exact_mirror_descriptor_match(root_id,consumed,rebuilt));
  if(!mirror)return false;
 }else if(!rebuilt_available){return false;}
 std::uint32_t primary=0,effective=0;if(!read_u32(selection.card_data+0x40,&primary)||(!mirror&&primary!=root_id))return false;
 if(mirror){effective=primary;}
 else if(form==cr_combat_deployment::kHeroFormCode){
  if(!cr_combat_deployment::exact_hero_descriptor_match(consumed,rebuilt))return false;
  // Original626-629: associated subtype unproved; do not dereference for a GID.
 }else if(form==0){effective=root_id;}
 else if(form==1){
  auto read=[](std::uint64_t address,void* out,std::size_t size){return read_bytes(address,out,size);};
  if(!resolve_evolution_identity(selection.card_data,form,&effective,read))return false;
 }
 if(!mirror&&form!=cr_combat_deployment::kHeroFormCode&&selection.secondary_data){
  std::uint32_t secondary=0;if(!read_u32(selection.secondary_data+0x40,&secondary)||!secondary||(effective&&secondary!=effective))return false;effective=secondary;
 }
 result->validated=true;result->generation=capture.generation;result->state_epoch=capture.state_epoch;result->deployment_sequence=combatEvents().next_deployment_sequence.fetch_add(1);result->owner=owner;result->played_card_global_id=root_id;result->effective_card_global_id=effective;result->card_parameter=selection.packed;result->deck_slot=slot;result->cost=cost;result->form_code=form;result->consumed_tick=capture.tick;
 return result->deployment_sequence!=0;
}

void combat_consume_card_hook(void *owner_root, const NativeCardSelection *descriptor, std::int32_t argument_two,
                              std::int32_t argument_three, std::int32_t argument_four, std::int32_t argument_five) {
  consume_calls.fetch_add(1,std::memory_order_relaxed);
  const CombatDeploymentContext previous = combatEventsThread().active_deployment;
  CombatDeploymentContext deployment;
  CombatCaptureContext capture;
  const bool capture_active = current_combat_capture_context(&capture);
  const bool deployment_valid =
      capture_active && capture_combat_deployment(capture, owner_root, descriptor, &deployment);
  if (capture_active && !deployment_valid) {
    combatEvents().rejected_capture_count.fetch_add(1, std::memory_order_relaxed);
  }
  combatEventsThread().active_deployment = deployment_valid ? deployment : CombatDeploymentContext{};
  if (deployment_valid && deployment.owner >= 0 && deployment.owner < kPlayerCount) {
    combatEventsThread().pending_deployments[deployment.owner] = deployment;
  }
  g_original_combat_consume_card(owner_root, descriptor, argument_two, argument_three, argument_four, argument_five);
  if (deployment_valid) {
    CombatRawRecord record = combat_base_record(capture, CombatRawKind::CardPlay, kCombatConsumeCardCanonicalOffset);
    record.deployment = deployment;
    publish_combat_record(record);
  }
  combatEventsThread().active_deployment = previous;
}
static std::atomic<std::uint64_t> heal_calls{0},deflect_calls{0};
static void (*g_original_combat_heal)(void*,std::int32_t,std::int32_t,void*,std::int32_t,std::int32_t,std::int32_t)=nullptr;
static std::int32_t (*g_original_combat_deflect)(void*,void*)=nullptr;
extern "C" void cr_ios_combat_heal_entry();
constexpr std::uintptr_t kCombatHealOffset=0x64dc34,kCombatDeflectOffset=0x60994c;
constexpr std::uintptr_t kCombatHealEffectReturnOffset=0x6137b4,kCombatHealProjectileReturnOffset=0x61bb44;
constexpr std::uintptr_t kCombatHealAreaReturnOffset=0x621024;

extern "C" void cr_ios_combat_heal_bridge(void *component, std::int32_t requested, std::int32_t modifier,
                                      void *context_pointer, std::int32_t metadata_four, std::int32_t metadata_five,
                                      std::int32_t metadata_six, const void *caller_x19, const void *caller_frame,
                                      const void *caller_return, const void *caller_stack) {
  heal_calls.fetch_add(1,std::memory_order_relaxed);
  CombatCaptureContext context;
  CombatRawRecord record;
  const void *target_object = component == nullptr ? nullptr : read_object_field<const void *>(component, 0x08);
  bool capture = current_combat_capture_context(&context);
  if (capture) {
    record = combat_base_record(context, CombatRawKind::Heal, kCombatHealOffset);
    capture_combat_entity(target_object, context.object_manager, &record.target);
    capture = record.target.validated && record.target.present &&
              read_combat_type_two(component, target_object, &record.pre_hp, &record.pre_builtin_shield);
    record.caller_offset = caller_return == nullptr || reinterpret_cast<std::uintptr_t>(caller_return) < g_libg_base
                               ? 0
                               : reinterpret_cast<std::uintptr_t>(caller_return) - g_libg_base;
    const void *immediate_source = nullptr;bool mapped_source=false;
    if(record.caller_offset==kCombatHealEffectReturnOffset && caller_x19){mapped_source=read_bytes(reinterpret_cast<std::uint64_t>(caller_x19)+0x38,&immediate_source,sizeof(immediate_source));}
    else if(record.caller_offset==kCombatHealProjectileReturnOffset && exact_combat_projectile(caller_x19)){immediate_source=caller_x19;mapped_source=true;}
    else if(record.caller_offset==kCombatHealAreaReturnOffset && caller_stack){mapped_source=read_bytes(reinterpret_cast<std::uint64_t>(caller_stack)+0x68,&immediate_source,sizeof(immediate_source));}
    if(mapped_source)select_combat_public_source(immediate_source,context,&record);
    (void)caller_frame; // Kept unchanged; iOS area path uses the observed caller SP+0x68.

  }

  g_original_combat_heal(component, requested, modifier, context_pointer, metadata_four, metadata_five, metadata_six);
  if (!capture) {
    return;
  }
  if (!read_combat_type_two(component, target_object, &record.post_hp, &record.post_builtin_shield)) {
    bool member_after = true;
    const bool membership_known = combat_try_pointer_membership(context.object_manager, target_object, &member_after);
    if (membership_known && !member_after) {
      // Some native heal-like actions replace or remove their subject
      // inside the call.  The pre-state was exact, and the bounded live
      // vector now proves there is no post-state to publish; this is an
      // absent transition, not a dropped heal record.
      return;
    }
    CombatEntityFact target_after;
    if (membership_known && member_after) {
      capture_combat_entity(target_object, context.object_manager, &target_after);
      if (target_after.validated && target_after.present &&
          target_after.native_object_id != record.target.native_object_id) {
        // The address was recycled during the call.  The old target's
        // post-state is absent; never attribute the new object's HP to
        // the historical heal subject.
        return;
      }
      bool component_vector_valid = false;
      bool type_two_present = false;
      std::int32_t live_maximum_hp = 0;
      std::int32_t live_maximum_shield = 0;
      if (target_after.validated && target_after.present &&
          read_live_combat_type_two(target_object, &record.post_hp, &record.post_builtin_shield, &live_maximum_hp,
                                    &live_maximum_shield, &component_vector_valid, &type_two_present)) {
        // The native call replaced its HP component in place.  The
        // current bounded component vector is authoritative for the
        // same live native identity.
      } else if (component_vector_valid && !type_two_present) {
        // The same live object no longer has an HP component, so this
        // heal-like call has no public post-state or positive delta.
        return;
      } else {
        LOGE("combat capture rejected reason=heal-post-state tick=%d "
             "targetNativeObjectId=%u membershipKnown=%d memberAfter=%d "
             "targetAfterValidated=%d targetAfterPresent=%d "
             "targetAfterNativeObjectId=%u componentVectorValid=%d "
             "typeTwoPresent=%d requested=%d modifier=%d "
             "preHp=%d postHp=%d maximumHp=%d preShield=%d "
             "postShield=%d maximumShield=%d",
             context.tick, record.target.native_object_id, membership_known ? 1 : 0, member_after ? 1 : 0,
             target_after.validated ? 1 : 0, target_after.present ? 1 : 0, target_after.native_object_id,
             component_vector_valid ? 1 : 0, type_two_present ? 1 : 0, requested, modifier, record.pre_hp,
             record.post_hp, live_maximum_hp, record.pre_builtin_shield, record.post_builtin_shield,
             live_maximum_shield);
        combatEvents().rejected_capture_count.fetch_add(1, std::memory_order_relaxed);
        return;
      }
    } else {
      LOGE("combat capture rejected reason=heal-post-state tick=%d "
           "targetNativeObjectId=%u membershipKnown=%d memberAfter=%d",
           context.tick, record.target.native_object_id, membership_known ? 1 : 0, member_after ? 1 : 0);
      combatEvents().rejected_capture_count.fetch_add(1, std::memory_order_relaxed);
      return;
    }
  }
  record.requested_amount = requested;
  if (record.pre_builtin_shield > 0) {
    record.pool = CombatPool::BuiltInShield;
    record.actual_amount = record.post_builtin_shield - record.pre_builtin_shield;
  } else {
    record.pool = CombatPool::Hitpoints;
    record.actual_amount = record.post_hp - record.pre_hp;
  }
  if (record.actual_amount > 0) {
    publish_combat_record(record);
  }
}
std::int32_t combat_deflect_hook(void *area_effect, void *projectile) {
  deflect_calls.fetch_add(1,std::memory_order_relaxed);
  CombatCaptureContext context;
  CombatRawRecord record;
  bool capture = current_combat_capture_context(&context) && exact_combat_projectile(projectile);
  if (capture) {
    record = combat_base_record(context, CombatRawKind::ProjectileDeflect, kCombatDeflectOffset);
    capture_combat_entity(projectile, context.object_manager, &record.projectile);
    capture_combat_entity(area_effect, context.object_manager, &record.related);
    // Android combat_deflect_hook:1340-1362 reads the creator raw at
    // area_effect+0x130 and captures it unconditionally (a null pointer becomes a
    // validated-absent fact). read_verified_area_creator added a vtable proof that
    // the Android block does not perform, so it is replaced by the exact read.
    const void* creator=area_effect==nullptr?nullptr:read_object_field<const void*>(area_effect,0x130);
    capture_combat_entity(creator,context.object_manager,&record.source);
    capture_projectile_routes(projectile, context.object_manager, &record.route_source_before,
                              &record.route_target_before, &record.destination_before_x, &record.destination_before_y);
    capture = record.projectile.validated && record.projectile.present;
  }
  const std::int32_t result = g_original_combat_deflect(area_effect, projectile);
  if (capture && (result & 1) != 0) {
    capture_projectile_routes(projectile, context.object_manager, &record.route_source_after,
                              &record.route_target_after, &record.destination_after_x, &record.destination_after_y);
    record.target = record.route_target_after;
    publish_combat_record(record);
  }
  return result;
}
#include "action_spawn_eta_adapter.inc"
#include "action_mode1_eta_bridge.inc"
// Original remaining_runtime_telemetry.inc:521-561 and 928-984 combat portion.
static void (*g_original_area_effect_tick)(void*)=nullptr;
struct AreaTickSpawnContext {bool active=false;CombatCaptureContext capture{};const void* area_pointer=nullptr;std::uint32_t area_native_object_id=0;std::int32_t area_data_global_id=-1;std::uint64_t area_vtable_offset=0;};
static thread_local AreaTickSpawnContext area_tick_scopes[16]{};
static thread_local unsigned area_tick_depth=0;
static std::atomic<std::uint64_t> area_tick_calls{0},area_source_records{0},area_source_rejected{0},area_scope_pushes{0},area_scope_nested_callbacks{0};
static bool area_source_data_id(const void* object,std::int32_t* id){std::uint64_t data=0;std::uint32_t value=0;return object&&read_u64(reinterpret_cast<std::uint64_t>(object)+0x48,&data)&&data&&read_u32(data+0x40,&value)&&value&&(*id=static_cast<std::int32_t>(value),true);}
static bool area_tick_context_push(void* area){
 CombatCaptureContext context{};if(!current_combat_capture_context(&context)||!context.object_manager)return false;CombatEntityFact fact{};capture_combat_entity(area,context.object_manager,&fact);std::uint64_t vp=0;std::int32_t gid=0;
 if(!fact.validated||!fact.present||fact.object_kind!=3||!read_u64(reinterpret_cast<std::uint64_t>(area),&vp)||vp!=image_base+0x1422e00||!area_source_data_id(area,&gid))return false;
 if(area_tick_depth>=16){area_source_rejected.fetch_add(1);combatEvents().rejected_capture_count.fetch_add(1);if(g_remaining_reject_note!=nullptr)g_remaining_reject_note(context.generation,context.state_epoch,context.tick,539);return false;}
 area_scope_pushes.fetch_add(1);auto& pending=area_tick_scopes[area_tick_depth++];pending={true,context,area,fact.native_object_id,gid,vp-image_base};return true;
}
static void combat_area_effect_tick_hook(void* area){area_tick_calls.fetch_add(1);const bool pushed=area_tick_context_push(area);g_original_area_effect_tick(area);if(pushed){--area_tick_depth;area_tick_scopes[area_tick_depth]={};}}
static void apply_area_tick_spawn_provenance(void* object_manager,void* object,CombatRawRecord* record){
 if(apply_action_spawn_provenance(object_manager,object,record))return;
 if(!record||!area_tick_depth)return;area_scope_nested_callbacks.fetch_add(1);const auto& pending=area_tick_scopes[area_tick_depth-1];if(!pending.active||!object||object==pending.area_pointer||!object_manager)return;
 CombatCaptureContext context{};if(!current_combat_capture_context(&context))return;if(!context.object_manager)context.object_manager=object_manager;
 auto reject=[&](){area_source_rejected.fetch_add(1);combatEvents().rejected_capture_count.fetch_add(1);if(g_remaining_reject_note!=nullptr)g_remaining_reject_note(context.generation,context.state_epoch,context.tick,959);};
 if(context.object_manager!=object_manager||context.generation!=pending.capture.generation||context.state_epoch!=pending.capture.state_epoch){reject();return;}
 CombatEntityFact source{};capture_combat_entity(pending.area_pointer,object_manager,&source);std::uint64_t vp=0;std::int32_t source_gid=-1,child_gid=-1;
 if(!source.validated||!source.present||source.native_object_id!=pending.area_native_object_id||source.native_object_id==record->target.native_object_id||source.object_kind!=3||!read_u64(reinterpret_cast<std::uint64_t>(pending.area_pointer),&vp)||vp-image_base!=pending.area_vtable_offset||pending.area_vtable_offset!=0x1422e00||!area_source_data_id(pending.area_pointer,&source_gid)||!area_source_data_id(object,&child_gid)||source_gid!=pending.area_data_global_id){reject();return;}
 record->immediate_source=source;
 record->source=source;
 record->spawn_provenance.kind=CombatSpawnProvenanceKind::AreaTickNestedSpawn;
 record->spawn_provenance.hook_offset=cr_remaining_runtime::kAreaEffectObjectTickOffset;
 record->spawn_provenance.source_data_global_id=source_gid;
 area_source_records.fetch_add(1);
 // B05/E16: Android's remaining body publishes the AreaActionSpawn sibling
 // in the same call (remaining_runtime_telemetry.inc:978-991). The combat
 // record above stays this provider's observable; the remaining consumer
 // owns the remaining ring record.
 if(g_remaining_provenance_note!=nullptr){
  CombatRemainingProvenance delivery{};
  delivery.generation=context.generation;
  delivery.state_epoch=context.state_epoch;
  delivery.tick=context.tick;
  delivery.object_manager=object_manager;
  delivery.child_pointer=object;
  delivery.source_vtable_offset=pending.area_vtable_offset;
  delivery.source_data_global_id=source_gid;
  delivery.configured_data_global_id=source_gid;
  delivery.hook_offset=cr_remaining_runtime::kAreaEffectObjectTickOffset;
  delivery.kind=CombatRemainingProvenanceKind::AreaTickNestedSpawn;
  delivery.target=remaining_delivery_fact(record->target);
  delivery.source=remaining_delivery_fact(source);
  g_remaining_provenance_note(delivery);
 }
}

namespace original_codec {
using crprobe::original_event_codec::JsonWriter;
constexpr std::int32_t kNativeObjectIdEntityKeyTag=-2;
bool derive_native_entity_key(std::uint32_t native_object_id, std::int32_t object_index, std::int32_t secondary_index,
                              std::int32_t *key_object_index, std::int64_t *key_secondary_index) {
  if (native_object_id == 0 || key_object_index == nullptr || key_secondary_index == nullptr) {
    return false;
  }
  (void)object_index;
  (void)secondary_index;
  *key_object_index = kNativeObjectIdEntityKeyTag;
  *key_secondary_index = native_object_id;
  return true;
}

bool format_native_entity_key_json(char *destination, std::size_t destination_size, std::uint32_t native_object_id,
                                   std::int32_t owner, std::int32_t object_index, std::int32_t secondary_index) {
  std::int32_t key_object_index = 0;
  std::int64_t key_secondary_index = 0;
  if (destination == nullptr || destination_size == 0 ||
      !derive_native_entity_key(native_object_id, object_index, secondary_index, &key_object_index,
                                &key_secondary_index)) {
    return false;
  }
  const int written = std::snprintf(destination, destination_size, "[%d,%d,%lld]", owner, key_object_index,
                                    static_cast<long long>(key_secondary_index));
  return written >= 0 && static_cast<std::size_t>(written) < destination_size;
}
const char *combat_raw_kind_label(CombatRawKind kind) {
  switch (kind) {
  case CombatRawKind::Damage:
    return "damage";
  case CombatRawKind::Death:
    return "death";
  case CombatRawKind::Heal:
    return "heal";
  case CombatRawKind::Spawn:
    return "spawn";
  case CombatRawKind::ProjectileSpawn:
    return "projectile_spawn";
  case CombatRawKind::Despawn:
    return "despawn";
  case CombatRawKind::ShieldDamage:
    return "shield_damage";
  case CombatRawKind::ShieldBreak:
    return "shield_break";
  case CombatRawKind::ProjectileImpact:
    return "projectile_impact";
  case CombatRawKind::ProjectileDeflect:
    return "projectile_deflect";
  case CombatRawKind::ProjectileExpire:
    return "projectile_expire";
  case CombatRawKind::ProjectileTerminal:
    return "projectile_terminal";
  case CombatRawKind::CardPlay:
    return "card_play";
  }
  return "unknown";
}

const char *combat_pool_label(CombatPool pool) {
  switch (pool) {
  case CombatPool::None:
    return "none";
  case CombatPool::Hitpoints:
    return "hitpoints";
  case CombatPool::BuiltInShield:
    return "built_in_shield";
  case CombatPool::BuffShield:
    return "buff_shield";
  }
  return "none";
}

const char *combat_terminal_reason_label(CombatTerminalReason reason) {
  switch (reason) {
  case CombatTerminalReason::None:
    return "none";
  case CombatTerminalReason::ObjectImpact:
    return "object_impact";
  case CombatTerminalReason::SourceLost:
    return "source_lost";
  case CombatTerminalReason::NonimpactCancel:
    return "nonimpact_cancel";
  case CombatTerminalReason::Unknown:
    return "unknown";
  }
  return "unknown";
}

const char *combat_spawn_provenance_label(CombatSpawnProvenanceKind kind) {
  switch (kind) {
  case CombatSpawnProvenanceKind::AreaTickNestedSpawn:
    return "area_tick_nested_spawn";
  case CombatSpawnProvenanceKind::ActionSpawnToLocation:
    return "action_spawn_to_location";
  case CombatSpawnProvenanceKind::None:
    break;
  }
  return "none";
}

const char *combat_card_form_label(std::int32_t form_code) {
  switch (form_code) {
  case 0:
    return "BasicForm";
  case 1:
    return "EvoForm";
  case 2:
    return "HeroForm";
  case 3:
    return "AutoChessForm";
  case 4:
    return "FormEnd";
  case 5:
    return "FlexSlot";
  }
  return nullptr;
}
bool append_combat_deployment_context(char *response, std::size_t response_size, std::size_t *used,
                                      const CombatDeploymentContext &deployment) {
  JsonWriter json(response, response_size, used);
  if (!deployment.validated) {
    return json.append("null");
  }
  json.begin_object();
  json.field("deploymentSequence", deployment.deployment_sequence);
  json.field("owner", deployment.owner);
  json.field("playedCardGlobalId", deployment.played_card_global_id);
  json.nullable("effectiveCardGlobalId", deployment.effective_card_global_id, deployment.effective_card_global_id != 0);
  json.field("cardParameter", deployment.card_parameter);
  json.field("deckSlot", deployment.deck_slot);
  json.field("cost", deployment.cost);
  json.field("formCode", deployment.form_code);
  json.field("formName", combat_card_form_label(deployment.form_code));
  json.field("consumeHookOffset", kCombatConsumeCardCanonicalOffset);
  return json.end_object();
}

bool append_combat_entity_fact(char *response, std::size_t response_size, std::size_t *used,
                               const CombatEntityFact &fact) {
  JsonWriter json(response, response_size, used);
  json.begin_object();
  json.field("validated", fact.validated);
  json.field("present", fact.present);
  json.nullable("nativeObjectId", fact.native_object_id, fact.present);
  char entity_key[96] = {};
  if (fact.present && !format_native_entity_key_json(entity_key, sizeof(entity_key), fact.native_object_id, fact.owner,
                                                     fact.object_index, fact.secondary_index)) {
    return false;
  }
  json.raw("entityKey", fact.present ? entity_key : "null");
  json.nullable("owner", fact.owner, fact.present);
  json.nullable("objectIndex", fact.object_index, fact.present);
  json.nullable("secondaryIndex", fact.secondary_index, fact.present);
  json.nullable("cardId", fact.card_id, fact.present);
  json.nullable("objectKind", fact.object_kind, fact.present);
  if (fact.present) {
    json.begin_array("position");
    json.element(fact.position_x);
    json.element(fact.position_y);
    json.end_array();
  } else {
    json.raw("position", "null");
  }
  json.field("visibilityValidated", fact.visibility_validated);
  json.nullable("invisibleCount", fact.invisible_count, fact.visibility_validated);
  return json.end_object();
}

bool append_combat_spawn_provenance(char *response, std::size_t response_size, std::size_t *used,
                                    const CombatSpawnProvenance &provenance) {
  JsonWriter json(response, response_size, used);
  if (provenance.kind == CombatSpawnProvenanceKind::None) {
    return json.append("null");
  }
  if (provenance.hook_offset == 0 || provenance.source_data_global_id == 0) {
    return false;
  }
  json.begin_object();
  json.field("kind", combat_spawn_provenance_label(provenance.kind));
  json.field("hookOffset", provenance.hook_offset);
  json.field("sourceDataGlobalId", static_cast<std::uint32_t>(provenance.source_data_global_id));
  return json.end_object();
}

void append_combat_destination(JsonWriter &json, const char *name, std::int32_t x, std::int32_t y) {
  if (x == kCombatUnsetInt || y == kCombatUnsetInt) {
    json.raw(name, "null");
  } else {
    json.begin_array(name);
    json.element(x);
    json.element(y);
    json.end_array();
  }
}

bool append_combat_record(JsonWriter &json, const CombatRawRecord &record) {
  json.begin_object();
  json.field("sequence", record.sequence);
  json.field("tick", record.tick);
  json.field("generation", record.generation);
  json.field("stateEpoch", record.state_epoch);
  json.field("kind", original_codec::combat_raw_kind_label(record.kind));
  json.field("hookOffset", record.hook_offset);
  json.nullable("callerOffset", record.caller_offset, record.caller_offset != 0);
  json.nullable("causeSequence", record.cause_sequence, record.cause_sequence != 0);
  json.field("pool", combat_pool_label(record.pool));
  json.field("terminalReason", combat_terminal_reason_label(record.terminal_reason));
  json.field("lethal", record.lethal);
  json.record("deploymentContext", append_combat_deployment_context, record.deployment);
  json.record("target", append_combat_entity_fact, record.target);
  json.record("immediateSource", append_combat_entity_fact, record.immediate_source);
  json.record("source", append_combat_entity_fact, record.source);
  json.record("projectile", append_combat_entity_fact, record.projectile);
  json.record("related", append_combat_entity_fact, record.related);
  json.record("routeSourceBefore", append_combat_entity_fact, record.route_source_before);
  json.record("routeTargetBefore", append_combat_entity_fact, record.route_target_before);
  json.record("routeSourceAfter", append_combat_entity_fact, record.route_source_after);
  json.record("routeTargetAfter", append_combat_entity_fact, record.route_target_after);
  json.record("spawnProvenance", append_combat_spawn_provenance, record.spawn_provenance);
  json.nullable_ints(
      {
          {"requestedAmount", record.requested_amount},
          {"actualAmount", record.actual_amount},
          {"preHp", record.pre_hp},
          {"postHp", record.post_hp},
          {"preBuiltInShield", record.pre_builtin_shield},
          {"postBuiltInShield", record.post_builtin_shield},
          {"preBuffShield", record.pre_buff_shield},
          {"postBuffShield", record.post_buff_shield},
      },
      kCombatUnsetInt);
  append_combat_destination(json, "destinationBefore", record.destination_before_x, record.destination_before_y);
  append_combat_destination(json, "destinationAfter", record.destination_after_x, record.destination_after_y);
  return json.end_object();
}
}

} // namespace eta_partial

bool eta_dagger_source_context(const dagger_post_action::Owner& owner,std::uint64_t runtime,DaggerSourceContext* out) {
  using namespace eta_partial;
  if (!out || !owner.valid() || !runtime) return false;
  CombatCaptureContext context{};
  std::uint64_t world=0,source=0; const char* reason="";
  if (!current_combat_capture_context(&context) ||
      reinterpret_cast<std::uint64_t>(context.game_manager)!=owner.manager ||
      context.generation!=owner.generation || context.state_epoch!=owner.epoch || context.tick<0 ||
      !read_field(owner.manager,"kManagerWorldFieldOffset",8,&world,&reason) || world!=owner.world ||
      !read_u64(runtime+0x20,&source) || !source) return false;
  // Never trust a previous object-manager cache after world replacement.
  void* fresh=combat_object_manager_from_game_manager(context.game_manager);
  if (!fresh || (context.object_manager && fresh!=context.object_manager)) return false;
  CombatEntityFact fact{};
  capture_combat_entity(reinterpret_cast<void*>(source),fresh,&fact);
  if (!fact.validated || !fact.present || !fact.native_object_id || fact.owner<0 || fact.owner>1) return false;
  CombatCaptureContext after{};
  std::uint64_t source_after=0,world_after=0;
  if (!current_combat_capture_context(&after) || after.game_manager!=context.game_manager ||
      after.generation!=context.generation || after.state_epoch!=context.state_epoch || after.tick!=context.tick ||
      !read_u64(runtime+0x20,&source_after) || source_after!=source ||
      !read_field(owner.manager,"kManagerWorldFieldOffset",8,&world_after,&reason) || world_after!=world) return false;
  *out={source,fact.native_object_id,fact.owner,context.tick};
  return true;
}

// CU-000395/E14: resolve the Chef target with the original direct
// capture_combat_entity contract, not a snapshot-vector scan. A null pointer is
// authoritative (present=false); a non-null pointer must be the unique current
// vector member with a non-zero native id and owner in [0,1].
bool eta_tower_target_context(const dagger_post_action::Owner& owner,std::uint64_t target_pointer,DaggerTargetContext* out) {
  using namespace eta_partial;
  if (!out || !owner.valid()) return false;
  *out = {};
  if (!target_pointer) { out->validated = true; return true; }
  CombatCaptureContext context{};
  if (!current_combat_capture_context(&context) ||
      reinterpret_cast<std::uint64_t>(context.game_manager)!=owner.manager ||
      context.generation!=owner.generation || context.state_epoch!=owner.epoch || context.tick<0) return false;
  void* fresh=combat_object_manager_from_game_manager(context.game_manager);
  if (!fresh || (context.object_manager && fresh!=context.object_manager)) return false;
  CombatEntityFact fact{};
  capture_combat_entity(reinterpret_cast<void*>(target_pointer),fresh,&fact);
  if (!fact.validated || !fact.present || !fact.native_object_id || fact.owner<0 || fact.owner>1) return false;
  out->validated=true; out->present=true;
  out->native_id=fact.native_object_id; out->owner=fact.owner;
  return true;
}

// C19-B D-3.3/D-8.2: raw provider accessor. The flags are the owning module's
// state (reset false at eta_begin_owned_epoch, set at eta_commit_owned_load);
// no manager/generation/epoch precondition is imposed here.
bool eta_provider_state(EtaProviderState *out) {
  if (out == nullptr) return false;
  out->attested = ::crprobe::replay::combat_gate(eta_partial::g_combat_hooks_attested.load(std::memory_order_acquire));
  out->installed = ::crprobe::replay::combat_gate(eta_partial::g_combat_hooks_installed.load(std::memory_order_acquire));
  return true;
}
// B05/CU-000523: static install proof. The shared remaining gate runs at
// remaining install, before any match; on iOS the combat callbacks are
// build-time carriers, so the physical branch + replayed word + writable slot
// is the installed set and the replayed stock word is the attestation. The
// per-match eta_provider_state() flags stay a different event (owned load
// commit) and are not used here.
bool eta_carrier_provider_state(EtaProviderState *out) {
  if (out == nullptr) return false;
  *out = EtaProviderState{};
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.base == 0) return false;
  auto carrier_row = [&image](std::size_t index) -> bool {
    if (index >= sizeof(combat_carrier::kRows) / sizeof(combat_carrier::kRows[0])) return false;
    const auto &row = combat_carrier::kRows[index];
    std::uint32_t entry_word = 0, replay = 0;
    std::uint64_t slot = 0;
    if (!read_u32(image.base + row.entry, &entry_word)) return false;
    const auto delta = static_cast<std::int64_t>(row.cave) - static_cast<std::int64_t>(row.entry);
    const std::uint32_t expected = 0x14000000u | (static_cast<std::uint32_t>(delta >> 2) & 0x3ffffffu);
    if (entry_word != expected) return false;
    if (!read_u32(image.base + row.cave + 32, &replay)) return false;
    // The spawn cave rewrites the displaced CBZ into CBNZ + local branch
    // thunks (patch_combat_carrier.py cave_bytes); every other row replays
    // the first stock word verbatim.
    const std::uint32_t expected_replay = row.entry == 0x616e4c ? 0xb5000041u : row.original;
    if (replay != expected_replay) return false;
    bool mapped = false, readable = false, writable = false, executable = false;
    if (!address_region_facts(image.base + row.slot, &mapped, &readable, &writable, &executable)) return false;
    if (!mapped || !readable || !writable || executable) return false;
    if (!read_u64(image.base + row.slot, &slot)) return false;
    // The slot is either still unarmed (startup) or already holds this
    // provider's exact callback (a re-install). A foreign callback is not an
    // installed provider.
    const std::uint64_t expected_callback =
        index == 3 ? reinterpret_cast<std::uint64_t>(&eta_partial::combat_spawn_hook)
                   : reinterpret_cast<std::uint64_t>(&eta_partial::combat_remove_hook);
    return slot == 0 || slot == expected_callback;
  };
  // Shared committed spawn (kRows[3]) and shared confirmed remove (kRows[4]).
  out->installed = carrier_row(3) && carrier_row(4);
  out->attested = out->installed;
  return true;
}
static bool eta_begin_owned_epoch(const MatchState& state,bool before_load,char* response,std::size_t capacity){
 using namespace eta_partial;std::size_t used=0;JsonWriter json(response,capacity,used);

  EngineImage image{};engine_image(&image);
  bool mapped=false,readable=false,writable=false,executable=false;
  std::uint32_t entry=0,trampoline=0;
  if(!image.located||!state.manager||!state.generation||!state.state_epoch||state.fixture){json.begin_object();json.field("ok",false);json.field("error","owned-live-match-required");json.end_object();return false;}
  image_base=image.base;
  // Full-entry carriers coexist with T3's entry+4 recorders. Never publish a
  // callback into T3's total_seq CELL. Exact image verification precedes this.
  const auto& damage_carrier=combat_carrier::kRows[0];
  std::uint32_t first_word=0;
  const auto modern_branch=0x14000000u|(static_cast<std::uint32_t>((damage_carrier.cave-damage_carrier.entry)>>2)&0x3ffffffu);
  const bool modern=read_u32(image.base+kCombatDamageOffset,&first_word)&&first_word==modern_branch;
  const std::uint64_t cave=modern?damage_carrier.cave:0x1366000,slot=modern?damage_carrier.slot:0x16099f0;
  address_region_facts(image.base+slot,&mapped,&readable,&writable,&executable);
  const auto delta=static_cast<std::int64_t>(cave)-static_cast<std::int64_t>(kCombatDamageOffset);
  const std::uint32_t branch=0x14000000|(static_cast<std::uint32_t>(delta>>2)&0x3ffffff);
  if(!mapped||!writable||executable||!read_u32(image.base+kCombatDamageOffset,&entry)||entry!=branch||!read_u32(image.base+cave+32,&trampoline)||trampoline!=0xd10303ff){
   json.begin_object();json.field("ok",false);json.field("error","eta-damage-entry-or-slot-not-verified");json.field("actualTrampoline",trampoline);json.end_object();return false;
  }
  struct Binding {std::uint64_t entry,cave,slot,callback;std::uint32_t original;};
  Binding extra[]={
   {0x61a0bc,0x1366100,0x1609a00,reinterpret_cast<std::uint64_t>(&combat_impact_hook),0xd10203ff},
   {0x619084,0x1366180,0x1609a08,reinterpret_cast<std::uint64_t>(&combat_terminal_hook),0xa9be4ff4},
   {0x616e4c,0x1366200,0x1609a10,reinterpret_cast<std::uint64_t>(&combat_spawn_hook),0xb4000961},
   {0x616f94,0x1366300,0x1609a20,reinterpret_cast<std::uint64_t>(&combat_remove_hook),0xa9be4ff4},
   {0x616fe0,0x1366400,0x1609a30,reinterpret_cast<std::uint64_t>(&combat_remove_index_hook),0xa9bd57f6},
   {kCombatConsumeCardOffset,0x1366280,0x1609a18,reinterpret_cast<std::uint64_t>(&combat_consume_card_hook),0xd10383ff},
   {0x64dc34,0x1366080,0x16099f8,reinterpret_cast<std::uint64_t>(&cr_ios_combat_heal_entry),0xd101c3ff},
   {0x60994c,0x1366380,0x1609a28,reinterpret_cast<std::uint64_t>(&combat_deflect_hook),0xd10203ff},
   {0x607cec,0x1366480,0x1609a38,reinterpret_cast<std::uint64_t>(&combat_area_effect_tick_hook),0xd10503ff},
   {0x597fb0,0x1366500,0x1609a40,reinterpret_cast<std::uint64_t>(&combat_action_spawn_execute_hook),0xd10343ff},
   {0x616cc0,0x1366580,0x1609a48,reinterpret_cast<std::uint64_t>(&combat_pending_object_add_hook),0x3941e002},
   {0x61fb3c,0x1366600,0x1609a50,reinterpret_cast<std::uint64_t>(&cr_ios_action_mode1_entry),0xa9bc5ff8}};
  if(modern){
   static_assert(sizeof(combat_carrier::kRows)/sizeof(combat_carrier::kRows[0])==sizeof(extra)/sizeof(extra[0])+1,"combat carrier count");
   for(std::size_t i=0;i<sizeof(extra)/sizeof(extra[0]);++i){
    const auto& row=combat_carrier::kRows[i+1];
    if(extra[i].entry!=row.entry||extra[i].original!=row.original){json.begin_object();json.field("ok",false);json.field("error","combat-carrier-layout-mismatch");json.end_object();return false;}
    extra[i].cave=row.cave;extra[i].slot=row.slot;
   }
  }
  for(const auto& e:extra){
   std::uint32_t word=0,replay=0;std::uint64_t existing=0;
   address_region_facts(image.base+e.slot,&mapped,&readable,&writable,&executable);
   const auto delta=static_cast<std::int64_t>(e.cave)-static_cast<std::int64_t>(e.entry);
   const auto b=0x14000000|(static_cast<std::uint32_t>(delta>>2)&0x3ffffff);
   const bool spawn=e.entry==0x616e4c;
   if(!mapped||!writable||executable||!read_u32(image.base+e.entry,&word)||word!=b||!read_u32(image.base+e.cave+32,&replay)||
      (!spawn&&replay!=e.original)||(spawn&&(replay&0xff00001f)!=0xb5000001)||!read_u64(image.base+e.slot,&existing)||(existing&&existing!=e.callback)){
    json.begin_object();json.field("ok",false);json.field("error","eta-lifecycle-entry-not-verified");json.field("entry",e.entry);json.end_object();return false;
   }
  }
  std::uint64_t current=0;read_u64(image.base+slot,&current);
  if(current && current!=reinterpret_cast<std::uint64_t>(&combat_damage_hook)){json.begin_object();json.field("ok",false);json.field("error","foreign-callback-slot");json.end_object();return false;}
  std::lock_guard<std::mutex> lock(combatEvents().epoch_mutex);
  g_combat_hooks_enabled.store(false);
  g_original_combat_damage=reinterpret_cast<Damage>(image.base+cave+32);
  g_original_combat_impact=reinterpret_cast<decltype(g_original_combat_impact)>(image.base+extra[0].cave+32);
  g_original_combat_terminal=reinterpret_cast<decltype(g_original_combat_terminal)>(image.base+extra[1].cave+32);
  g_original_combat_spawn=reinterpret_cast<decltype(g_original_combat_spawn)>(image.base+extra[2].cave+32);
  g_original_combat_remove=reinterpret_cast<decltype(g_original_combat_remove)>(image.base+extra[3].cave+32);
  g_original_indexed_remove=reinterpret_cast<decltype(g_original_indexed_remove)>(image.base+extra[4].cave+32);
  g_original_combat_consume_card=reinterpret_cast<decltype(g_original_combat_consume_card)>(image.base+extra[5].cave+32);
  g_original_combat_heal=reinterpret_cast<decltype(g_original_combat_heal)>(image.base+extra[6].cave+32);
  g_original_combat_deflect=reinterpret_cast<decltype(g_original_combat_deflect)>(image.base+extra[7].cave+32);
  g_original_area_effect_tick=reinterpret_cast<decltype(g_original_area_effect_tick)>(image.base+extra[8].cave+32);g_combat_remaining_spawn_provenance_observer=&apply_area_tick_spawn_provenance;area_tick_calls.store(0);area_source_records.store(0);area_source_rejected.store(0);area_scope_pushes.store(0);area_scope_nested_callbacks.store(0);
  if(!bind_action_spawn_verified_originals(reinterpret_cast<decltype(g_original_action_spawn_execute)>(image.base+extra[9].cave+32),reinterpret_cast<decltype(g_original_pending_object_add)>(image.base+extra[10].cave+32))){json.begin_object();json.field("ok",false);json.field("error","action-spawn-original-binding-conflict");json.end_object();return false;}
  cr_ios_action_mode1_original=reinterpret_cast<void*>(image.base+extra[11].cave+32);mode1_calls.store(0);mode1_matching_calls.store(0);mode1_stored.store(0);mode1_rejected.store(0);reset_mode1_tuples();
  g_action_spawn_contract.get().clear_pending();reset_action_entry_diagnostics();action_spawn_calls.store(0);action_scope_pushes.store(0);pending_add_calls.store(0);pending_source_stores.store(0);action_source_records.store(0);
  heal_calls.store(0);deflect_calls.store(0);
  armed_matches.get()=state;consume_calls.store(0);combatEventsThread().active_deployment={};for(auto& d:combatEventsThread().pending_deployments)d={};
  for(auto& count:impact_outcomes)count.store(0);
  indexed_remove_calls.store(0);impact_probe_count.store(0);for(auto& p:impact_probes)p={};
  for(auto& c:lifecycle_calls)c.store(0);
  for(auto& s:combatEvents().event_ring)s.published_sequence.store(0);
  for(auto& m:combatEvents().death_markers)m={};
  for(auto& m:combatEvents().terminal_markers)m={};
  {
   std::lock_guard<std::mutex> proof_lock(combatEvents().queued_mirror_mutex);
   combatEvents().queued_mirror_proofs.clear();
  }
  combatEvents().epoch_first_sequence.store(combatEvents().next_sequence.load());combatEvents().overflow_count.store(0);combatEvents().rejected_capture_count.store(0);callback_count.store(0);
  combatEvents().game_manager.store(reinterpret_cast<void*>(state.manager));combatEvents().object_manager.store(nullptr,std::memory_order_release);combatEvents().generation.store(state.generation);combatEvents().state_epoch.store(state.state_epoch);
  // Android begin_combat_event_epoch:386-401 leaves the object manager null;
  // bind_combat_event_object_manager:403-415 runs after the load/channel decode
  // (cr_replay_probe.cpp:8567 / cold_player_scene.inc:142), never at begin.
  std::uint64_t start_tick=0;const char* start_reason="";if(read_field(state.manager,"kManagerTickFieldOffset",4,&start_tick,&start_reason))capture_start_tick=static_cast<std::int32_t>(start_tick);
  const std::uint64_t callback=reinterpret_cast<std::uint64_t>(&combat_damage_hook);
  // Only a pre-existing RW DATA slot changes at runtime. No executable write.
  std::memcpy(reinterpret_cast<void*>(image.base+slot),&callback,8);
  std::uint64_t after=0;const bool bound=read_u64(image.base+slot,&after)&&after==callback;
  bool all_bound=bound;
  for(const auto& e:extra){std::memcpy(reinterpret_cast<void*>(image.base+e.slot),&e.callback,8);std::uint64_t after=0;all_bound=all_bound&&read_u64(image.base+e.slot,&after)&&after==e.callback;}
  locally_bound=all_bound;capture_enabled_before_load=before_load;load_commit_matched=false;combatEvents().epoch_active.store(all_bound);g_combat_hooks_enabled.store(all_bound);g_combat_hooks_attested.store(false);g_combat_hooks_installed.store(false);
  return all_bound;
}
static bool eta_prepare_combat_load(const MatchState& pending,char* response,std::size_t capacity){
 EtaImageVerification image{};if(!eta_verify_loaded_image(&image))return eta_image_verification_json(response,capacity)&&false;
 EngineImage native_image{};engine_image(&native_image);
 if(!native_image.located||!probe_native_step_bind(native_image.base)){
  std::snprintf(response,capacity,"{\"ok\":false,\"error\":\"native-step-binding-rejected\"}");return false;
 }
 const struct {const char* name;std::uint64_t expected;const char* kind;} canonical[]={
  {"kCombatDamageOffset",0x64d290,"function"},
  {"kCombatHealOffset",0x64dc34,"function"},
  {"kCombatDeflectOffset",0x60994c,"function"},
  {"kCombatSpawnOffset",0x616e4c,"function"},
  {"kCombatRemoveOffset",0x616f94,"function"},
  {"kCombatConsumeCardOffset",0x625e1c,"function"},
  {"kCombatImpactFunctionOffset",0x61a0bc,"function"},
  {"kCombatProjectileTerminalOffset",0x619084,"function"},
  {"kCombatHealEffectReturnOffset",0x6137b4,"code_site"},
  {"kCombatHealProjectileReturnOffset",0x61bb44,"code_site"},
  {"kCombatHealAreaReturnOffset",0x621024,"code_site"},
  {"kCombatExpireSourceLostCallOffset",0x61aafc,"code_site"},
  {"kCombatExpireSourceLostReturnOffset",0x61ab00,"code_site"},
  {"kCombatExpireCancelCallOffset",0x61aca4,"code_site"},
  {"kCombatExpireCancelReturnOffset",0x61aca8,"code_site"},
  {"kCombatImpactBoundaryOffset",0x61a324,"code_site"},
  {"kAreaEffectObjectTickOffset",0x607cec,"function"},
  {"kAreaEffectObjectVtableOffset",0x1422e00,"constant"},
 };
 for(const auto& entry:canonical){
  std::uint64_t actual=0;const char* gap=nullptr;
  if(!offset_lookup(entry.name,&actual,&gap)||actual!=entry.expected||std::strcmp(offset_kind(entry.name),entry.kind)!=0){
   std::size_t used=0;JsonWriter json(response,capacity,used);json.begin_object();json.field("ok",false);json.field("error","eta-canonical-entry-mismatch");json.field("anchor",entry.name);json.field("actual",actual);json.end_object();return false;
  }
 }
 return eta_begin_owned_epoch(pending,true,response,capacity);
}
bool eta_prepare_owned_load(const MatchState& pending,char* response,std::size_t capacity){
 if(!eta_prepare_combat_load(pending,response,capacity))return false;
 {
  using namespace eta_partial;
  std::lock_guard<std::mutex> lock(combatEvents().epoch_mutex);
  if (pending.manager != reinterpret_cast<std::uint64_t>(combatEvents().game_manager.load()) ||
      pending.generation != combatEvents().generation.load() ||
      pending.state_epoch != combatEvents().state_epoch.load()) return false;
  if (dagger_prepare_owned_load(pending)) return true;
 }
 eta_abandon_scene_epoch({pending.manager, pending.generation, pending.state_epoch, true});
  std::snprintf(response,capacity,"{\"ok\":false,\"error\":\"dagger-binding-rejected\"}");return false;
}
static bool eta_commit_prepared_load(const MatchState& committed, bool prepare_tower){
 using namespace eta_partial;
 std::lock_guard<std::mutex> lock(combatEvents().epoch_mutex);
 const auto om=reinterpret_cast<std::uint64_t>(combatEvents().object_manager.load());
 if(!committed.valid||committed.fixture||!combatEvents().epoch_active.load()||committed.manager!=reinterpret_cast<std::uint64_t>(combatEvents().game_manager.load())||committed.generation!=combatEvents().generation.load()||committed.state_epoch!=combatEvents().state_epoch.load()||(om&&om!=committed.object_manager))return false;
 struct DaggerCommitScope {
  bool accepted=false;
  ~DaggerCommitScope(){if(!accepted)dagger_end_owned_epoch();}
 } dagger_commit;
 bind_combat_event_object_manager(reinterpret_cast<void*>(committed.manager));
 if(combatEvents().object_manager.load(std::memory_order_acquire)!=reinterpret_cast<void*>(committed.object_manager))return false;
 // A cold scene has no usable world before packet decode. The tower binder
 // owns its own readiness; failure leaves tower unavailable without erasing
 // the combat and sibling records already captured for the same epoch.
 if (prepare_tower) (void)dagger_prepare_owned_load(committed);
 armed_matches.get()=committed;load_commit_matched=true;
 // A1: real attestation, never a constant. The hook set is attested only when
 // every callback slot read back bound AND the loaded image is the pinned
 // executable by byte evidence (the same measurement as eta-verify-image).
 EtaImageVerification verified{};
 const bool attested=eta_verify_loaded_image(&verified)&&verified.ok()&&locally_bound;
 g_combat_hooks_installed.store(locally_bound);g_combat_hooks_attested.store(attested);
 // Never consume from a prepared-but-uncommitted manager. The DATA callback
 // stays published for stock continuation, but this exact epoch owns the body.
 const bool accepted=!probe_native_step_image_present() || (attested && probe_native_step_arm(committed));
 dagger_commit.accepted=accepted;
 return accepted;
}
bool eta_commit_owned_load(const MatchState& committed){
 return eta_commit_prepared_load(committed, false);
}
// Integration seam for the five non-combat ring resets that Android
// begin_runtime_telemetry_epoch performs between end_combat_event_epoch and
// begin_combat_event_epoch (cr_replay_probe.cpp:4695-4701).
using RuntimeTelemetrySiblingBegin=void(*)(std::uint64_t,std::uint64_t);
static RuntimeTelemetrySiblingBegin g_runtime_telemetry_sibling_begin=nullptr;
void eta_set_runtime_telemetry_sibling_begin(RuntimeTelemetrySiblingBegin begin){
 g_runtime_telemetry_sibling_begin=begin;
}
// FIX B (doc 95 §5): arm/attest the combat-ring epoch on the LIVE SINGLE OWNER (the
// visible scene manager), called when the scene owner is promoted as THE match. In the
// original the ring is on the scene manager the snapshot is decoded into
// (cold_player_scene.inc:133-151 `g_cold_scene_manager = manager`); this port armed it
// only on the configure match (probe_engine_bridge.cpp:1631). Idempotent: the 13 slots
// already hold these callbacks, so re-arming rewrites the same values and re-tags the
// epoch identity to the scene owner. Fail-closed: returns false on any verify/commit
// mismatch and leaves the ring untouched (no fabricated attestation).
// Android begin_runtime_telemetry_epoch:4692-4702, combat half. The five
// sibling ring resets (phase, special movement, action movement, character
// state, tower troop) live in probe_observe_telemetry.inc; that owner
// registers the exact ordered begin once, between the combat close and the
// combat begin.
static bool eta_arm_owned_epoch(const MatchState& owner,char* response,std::size_t capacity){
 if(!owner.valid||owner.fixture||owner.manager==0||owner.world==0||owner.generation==0||owner.state_epoch==0)return false;
 // A failed re-arm must not leave the previous epoch's step owner usable, but it
 // must also not end the local-app session: the reference local runtime keeps
 // its frames/commands across end_combat_event_epoch and a snapshot restore
 // (cr_replay_probe.cpp:2907 ++g_state_epoch). Releasing the owner is enough;
 // the new commit re-binds it, and a same-battle generation+manager keeps the
 // queued observations (probe_local_session.inc session_bind_native_owner).
 probe_native_step_release_owner();
 if(!eta_prepare_owned_load(owner,response,capacity))return false;
 return eta_commit_owned_load(owner);
}
// Android begin_runtime_telemetry_epoch:4692-4702 closes the combat gate
// before any epoch identity is rewritten, so a failed prepare cannot leave
// the previous manager bound to an old epoch.
bool eta_rebind_owned_epoch(const MatchState& owner,char* response,std::size_t capacity){
 eta_partial::end_combat_event_epoch(nullptr);
 return eta_arm_owned_epoch(owner,response,capacity);
}
// The load boundary (Android cr_replay_probe.cpp:8525-8528) begins the epoch
// with the predicted identity before loadReplay: close combat, run the five
// sibling begins in Android order, then the combat half prepares/commits.
// A private world never publishes an engine owner or installs physical
// callbacks. Publish only its freshly decoded, verified manager identity.
// A process without a committed carrier can still do physical rollouts.
bool eta_bind_analysis_world(void *manager, std::uint32_t generation) {
  using namespace eta_partial;
  if (!replay::detached || !manager || !generation || !locally_bound ||
      !g_combat_hooks_installed.load() || !g_combat_hooks_attested.load()) return false;
  auto &ring = combatEvents();
  std::lock_guard<std::mutex> lock(ring.epoch_mutex);
  if (ring.epoch_active.load()) return false;
  MatchState state{};
  state.manager = reinterpret_cast<std::uint64_t>(manager);
  state.generation = state.state_epoch = generation;
  const char *reason = "";
  if (!read_field(state.manager, "kManagerWorldFieldOffset", 8, &state.world, &reason) || !state.world)
    return false;
  ring.game_manager.store(manager);
  bind_combat_event_object_manager(manager);
  state.object_manager = reinterpret_cast<std::uint64_t>(ring.object_manager.load());
  if (!state.object_manager) { ring.game_manager.store(nullptr); return false; }
  state.valid = true;
  armed_matches.get() = state;
  ring.generation.store(generation);
  ring.state_epoch.store(generation);
  dagger_begin_analysis_epoch(state);
  replay::detached->combat_bound = true;
  ring.epoch_active.store(true, std::memory_order_release);
  return true;
}

bool eta_begin_runtime_telemetry_epoch_pending(const MatchState& state){
 if(!state.valid||state.fixture||state.manager==0||state.generation==0||state.state_epoch==0)return false;
 eta_partial::end_combat_event_epoch(nullptr);
 if(g_runtime_telemetry_sibling_begin!=nullptr)g_runtime_telemetry_sibling_begin(state.generation,state.state_epoch);
 return true;
}
bool eta_begin_runtime_telemetry_epoch(const MatchState& state,char* response,std::size_t capacity){
 if(!eta_begin_runtime_telemetry_epoch_pending(state))return false;
 return eta_arm_owned_epoch(state,response,capacity);
}
// cold_player_scene.inc:141: begin the full epoch on the manager that is about
// to receive the decoded objects, before `channel(packet)`. The object manager
// does not exist yet, so the commit half is deferred (see eta_finish_scene_epoch).
SceneEpochAttempt eta_begin_scene_epoch(std::uint64_t manager, std::uint64_t generation,
                                        std::uint32_t state_epoch, char* response,
                                        std::size_t capacity) {
  MatchState begin{};
  begin.valid = true;
  begin.manager = manager;
  begin.generation = generation;
  begin.state_epoch = state_epoch;
  // The sibling reset is complete even if preparing combat subsequently
  // fails. Carry that fact with this particular decode.
  if (!eta_begin_runtime_telemetry_epoch_pending(begin)) return {};
  probe_native_step_release_owner();
  return {manager, generation, state_epoch, eta_prepare_combat_load(begin, response, capacity)};
}
bool eta_finish_scene_epoch(MatchState* owner, const SceneEpochAttempt& attempt) {
  if (!owner || !attempt.manager || owner->manager != attempt.manager) return false;
  MatchState committed = *owner;
  committed.generation = attempt.generation;
  committed.state_epoch = attempt.state_epoch;
  if (!attempt.prepared || !eta_commit_prepared_load(committed, true)) {
    eta_abandon_scene_epoch(attempt);
    return false;
  }
  *owner = committed;
  return true;
}
void eta_abandon_scene_epoch(const SceneEpochAttempt& attempt) {
  if (attempt.manager != 0)
    eta_partial::end_combat_event_epoch(reinterpret_cast<void*>(attempt.manager),
                                        attempt.generation, attempt.state_epoch);
}
// cold_player_scene.inc:143. The original bind_combat_event_object_manager
// runs right after channel(packet) and before the owner/prepare/cleanup; it
// only publishes when the manager is the epoch-bound game manager.
void eta_bind_scene_object_manager(const SceneEpochAttempt& attempt) {
  if (!attempt.prepared) return;
  using namespace eta_partial;
  std::lock_guard<std::mutex> lock(combatEvents().epoch_mutex);
  if (combatEvents().generation.load() == attempt.generation &&
      combatEvents().state_epoch.load() == attempt.state_epoch)
    bind_combat_event_object_manager(reinterpret_cast<void*>(attempt.manager));
}
void eta_end_runtime_telemetry_epoch(){
 using namespace eta_partial;
 end_combat_event_epoch(nullptr);
 // Home ends the old owned epoch; the armed step owner must not survive it.
 // Unlike eta_before_owned_configure this does not reset the local session
 // (terminal/frames stay until the next battle start, local_app_scene.inc:231-235).
 probe_native_step_release_owner();
}
void eta_before_owned_configure(){
 probe_native_step_disarm();
 eta_partial::end_combat_event_epoch(nullptr);
}
// A2: measured ring facts from current native state. installed comes from the
// physical slot read-back, attested from the computed epoch attestation. Both
// the identity test and completeness mirror the original envelope exactly
// (combat_event_telemetry.inc:1589-1592 / :1630):
//   identity_matches = installed && epoch_active && game_manager==manager &&
//                      generation==generation && state_epoch==state_epoch
//   complete         = !installed || (identity_matches && rejected==0)
// No field is a hardcoded assertion; an incomplete ring reports itself.
static void combat_facts_from_state(std::uint64_t manager,std::uint32_t generation,std::uint32_t epoch,AtomicCombatFacts* out){
 using namespace eta_partial;
 if(!out)return;out->installed=locally_bound;out->attested=::crprobe::replay::combat_gate(g_combat_hooks_attested.load());
 out->rejected_capture_count=combatEvents().rejected_capture_count.load();
 out->identity_matches=out->installed&&combatEvents().epoch_active.load()&&
   reinterpret_cast<std::uint64_t>(combatEvents().game_manager.load())==manager&&
   combatEvents().generation.load()==generation&&combatEvents().state_epoch.load()==epoch;
 const auto next=combatEvents().next_sequence.load();
 const auto epoch_first=combatEvents().epoch_first_sequence.load();
 const auto first=next>epoch_first+kCombatEventRingCapacity?next-kCombatEventRingCapacity:epoch_first;
 out->events_empty=(next==first);
 out->next_sequence=next;
 out->epoch_first_sequence=out->identity_matches?epoch_first:next;
 out->overflow_count=out->identity_matches?combatEvents().overflow_count.load():0;
 out->complete=!out->installed||(out->identity_matches&&out->rejected_capture_count==0);
}
bool eta_original_event_records_json(char* response,std::size_t capacity){
 using namespace eta_partial;
 MatchState current{};std::size_t used=0;crprobe::original_event_codec::JsonWriter json(response,capacity,used);
 const auto generation=combatEvents().generation.load(),epoch=combatEvents().state_epoch.load();
 if(!engine_match_state(&current)||!combatEvents().epoch_active.load()||current.manager!=reinterpret_cast<std::uint64_t>(combatEvents().game_manager.load())||current.generation!=generation||current.state_epoch!=epoch){
  json.begin_object();json.field("ok",false);json.field("error","event-ring-epoch-inactive-or-changed");json.field("diagnosticOnly",true);json.end_object();return true;
 }
 std::uint64_t tick=0;const char* reason="";if(!read_field(current.manager,"kManagerTickFieldOffset",4,&tick,&reason))return false;
 const auto next=combatEvents().next_sequence.load();const auto epoch_first=combatEvents().epoch_first_sequence.load();const auto first=next>epoch_first+kCombatEventRingCapacity?next-kCombatEventRingCapacity:epoch_first;
 // local_event_delta.inc:1-2 keeps one ordered consumer per ring. This route is
 // the port's diagnostic twin (eta-original-events, diagnosticOnly:true), so it
 // keeps the full retained window; eta_atomic_event_json is ring 0's consumer.
 const auto transmit_from=first;
 json.begin_object();json.field("ok",true);json.field("schema","native-combat-events.v1");json.field("diagnosticOnly",true);json.field("aiInputAccepted",false);json.field("generation",generation);json.field("stateEpoch",epoch);json.field("observationTick",tick);json.field("capacity",kCombatEventRingCapacity);
 AtomicCombatFacts facts{};combat_facts_from_state(current.manager,generation,epoch,&facts);
 json.field("physicalEntrySetBound",locally_bound);json.field("hookSetInstalled",facts.installed);json.field("hookSetAttested",facts.attested);json.field("complete",facts.complete);json.field("captureStartTick",capture_start_tick);json.field("captureEnabledBeforeLoad",capture_enabled_before_load);json.field("loadCommitMatched",load_commit_matched);json.field("historyFromEpochStartVerified",false);
 json.begin_object("capability");json.field("status",facts.identity_matches?"derived":"unavailable");json.field("source","iOS native build-time callbacks; owner-bound epoch");json.field("validation","physical slot read-back bound + epoch committed + loaded image byte-evidence verified (eta-verify-image); live match snapshot matches epoch identity");json.field("confidence",facts.attested?"high: measured native source in the verified pinned image":"low: physical binding present without verified pinned-image byte evidence");json.field("failClosed",true);json.end_object();
 json.field("epochFirstSequence",epoch_first);json.field("oldestRetainedSequence",first);json.field("transmitFromSequence",transmit_from);json.field("nextSequence",next);json.field("overflowCount",combatEvents().overflow_count.load());json.field("sequenceGapBeforeOldest",first>epoch_first);json.field("rejectedCaptureCount",combatEvents().rejected_capture_count.load());
 json.begin_array("events");bool initial=true;
 for(auto seq=first;seq<next;++seq){const auto& slot=combatEvents().event_ring[(seq-1)%kCombatEventRingCapacity];if(slot.published_sequence.load()!=seq){std::snprintf(response,capacity,"{\"ok\":false,\"error\":\"event-slot-sequence-mismatch\"}");return true;}const auto record=slot.record;
  if(record.sequence!=seq||record.generation!=generation||record.state_epoch!=epoch||record.tick>static_cast<std::int32_t>(tick)){std::snprintf(response,capacity,"{\"ok\":false,\"error\":\"event-record-boundary-mismatch\"}");return true;}
  if(!initial)json.append(",");if(!original_codec::append_combat_record(json,record)){std::snprintf(response,capacity,"{\"ok\":false,\"error\":\"original-event-serialization-failed\"}");return true;}initial=false;
 }
 json.end_array();json.end_object();return json.good();
}

// CU-000117 combatEvents: Android append_combat_events_json
// (combat_event_telemetry.inc:1582-1650). It always emits the ring-derived
// envelope; installation/identity only decide whether records are iterated.
// A torn slot aborts the whole rich section (returns null here), never an
// in-band ok:false or a fabricated 1/1/1/0/0 window.
char* combat_events_ring_json(std::uint64_t manager,std::uint32_t generation,std::uint32_t epoch,
                              std::int32_t observation_tick,std::size_t capacity){
 using namespace eta_partial;
 char* response=static_cast<char*>(std::calloc(capacity,1));if(!response)return nullptr;
 std::size_t used=0;crprobe::original_event_codec::JsonWriter json(response,capacity,used);
 const bool installed=::crprobe::replay::combat_gate(g_combat_hooks_installed.load(std::memory_order_acquire));
 const bool identity_matches=installed&&combatEvents().epoch_active.load(std::memory_order_acquire)&&
   reinterpret_cast<std::uint64_t>(combatEvents().game_manager.load())==manager&&
   combatEvents().generation.load()==generation&&combatEvents().state_epoch.load()==epoch;
 const std::uint64_t next=combatEvents().next_sequence.load(std::memory_order_acquire);
 const std::uint64_t epoch_first=identity_matches?combatEvents().epoch_first_sequence.load(std::memory_order_acquire):next;
 const std::uint64_t retained=next>epoch_first+kCombatEventRingCapacity?next-kCombatEventRingCapacity:epoch_first;
 const std::uint64_t transmit_from=localstate::session_event_transmit_from(
   localstate::session_event_delta_capture(),0,generation,epoch,retained,next);
 const std::uint64_t overflow=identity_matches?combatEvents().overflow_count.load(std::memory_order_acquire):0;
 const std::uint64_t rejected=identity_matches?combatEvents().rejected_capture_count.load(std::memory_order_acquire):0;
 json.begin_object();
 json.field("ok",true);
 json.field("schema","native-combat-events.v1");
 json.field("generation",static_cast<long long>(generation));
 json.field("stateEpoch",static_cast<long long>(epoch));
 json.field("observationTick",static_cast<long long>(observation_tick));
 json.field("capacity",static_cast<long long>(kCombatEventRingCapacity));
 json.field("hookSetAttested",::crprobe::replay::combat_gate(g_combat_hooks_attested.load(std::memory_order_acquire)));
 json.field("hookSetInstalled",installed);
 json.begin_object("capability");
 json.field("status",identity_matches?"derived":"unavailable");
 json.field("source","exact-build-native-hook-ring");
 json.field("validation","libg-sha-build-id-offset-prologue-abi-bounded-identity");
 json.field("confidence","high");
 json.field("failClosed",true);
 json.end_object();
 json.field("epochFirstSequence",static_cast<long long>(epoch_first));
 json.field("oldestRetainedSequence",static_cast<long long>(retained));
 json.field("transmitFromSequence",static_cast<long long>(transmit_from));
 json.field("nextSequence",static_cast<long long>(next));
 json.field("overflowCount",static_cast<long long>(overflow));
 json.field("sequenceGapBeforeOldest",retained>epoch_first);
 json.field("rejectedCaptureCount",static_cast<long long>(rejected));
 json.field("complete",!installed||(identity_matches&&rejected==0));
 json.begin_array("events");
 if(identity_matches){
  for(std::uint64_t sequence=transmit_from;sequence<next;++sequence){
   const auto& slot=combatEvents().event_ring[(sequence-1)%kCombatEventRingCapacity];
   if(slot.published_sequence.load(std::memory_order_acquire)!=sequence){std::free(response);return nullptr;}
   const auto record=slot.record;
   if(record.sequence!=sequence||record.generation!=generation||record.state_epoch!=epoch||
      record.tick>observation_tick||slot.published_sequence.load(std::memory_order_acquire)!=sequence){
    std::free(response);return nullptr;
   }
   if(transmit_from!=sequence&&!json.append(",")){std::free(response);return nullptr;}
   if(!original_codec::append_combat_record(json,record)){std::free(response);return nullptr;}
  }
 }
 json.end_array();json.end_object();
 if(!json.good()){std::free(response);return nullptr;}
 return response;
}


bool eta_atomic_boundary(std::uint64_t manager,std::uint32_t generation,std::uint32_t epoch,std::int32_t* tick,std::uint64_t* sequence){
 using namespace eta_partial;
 if(!tick||!sequence||!locally_bound||!::crprobe::replay::combat_gate(load_commit_matched)||!::crprobe::replay::combat_gate(g_combat_hooks_enabled.load())||!combatEvents().epoch_active.load()||manager!=reinterpret_cast<std::uint64_t>(combatEvents().game_manager.load())||generation!=combatEvents().generation.load()||epoch!=combatEvents().state_epoch.load())return false;
 std::uint64_t value=0;const char* reason="";if(!read_field(manager,"kManagerTickFieldOffset",4,&value,&reason))return false;
 *tick=static_cast<std::int32_t>(value);*sequence=combatEvents().next_sequence.load(std::memory_order_acquire);return true;
}

namespace {
void copy_atomic_combat_fact(const eta_partial::CombatEntityFact &source, AtomicCombatFact *out) {
 out->validated=source.validated;out->present=source.present;out->visibility_validated=source.visibility_validated;
 out->native_object_id=source.native_object_id;out->owner=source.owner;out->object_index=source.object_index;
 out->secondary_index=source.secondary_index;out->card_id=source.card_id;out->object_kind=source.object_kind;
 out->position_x=source.position_x;out->position_y=source.position_y;out->invisible_count=source.invisible_count;
}
}
// B22/CU-000620: value copy of one published ring record.  Android's CRTF
// writer does exactly this (resident_multimatch.inc:1247-1288): read the slot
// sequence, copy the record, read the sequence again, then validate the copy's
// identity/tick/hook/deployment fields before writing.  Returning a mirror
// keeps the source ring private and one owner (CU-000338).
bool eta_atomic_combat_record(std::uint64_t manager,std::uint32_t generation,std::uint32_t epoch,
                              std::int32_t observation_tick,std::uint64_t before_sequence,
                              std::uint64_t sequence,AtomicCombatRecord* out){
 using namespace eta_partial;
 if(!out||sequence==0)return false;
 *out=AtomicCombatRecord{};
 std::int32_t tick=-1;std::uint64_t next=0;
 if(!eta_atomic_boundary(manager,generation,epoch,&tick,&next))return false;
 if(tick!=observation_tick||next!=before_sequence)return false;
 const std::uint64_t epoch_first=combatEvents().epoch_first_sequence.load(std::memory_order_acquire);
 const std::uint64_t oldest=next>epoch_first+kCombatEventRingCapacity?next-kCombatEventRingCapacity:epoch_first;
 if(oldest==0||sequence<oldest||sequence>=next)return false;
 CombatRingSlot &slot=combatEvents().event_ring[(sequence-1)%kCombatEventRingCapacity];
 if(slot.published_sequence.load(std::memory_order_acquire)!=sequence)return false;
 const CombatRawRecord record=slot.record;
 if(slot.published_sequence.load(std::memory_order_acquire)!=sequence)return false;
 if(record.sequence!=sequence||record.generation!=generation||record.state_epoch!=epoch||
    record.tick>observation_tick||record.hook_offset==0)return false;
 constexpr std::int32_t kViewMaxDeckSlots=8;
 if(record.deployment.validated &&
    (record.deployment.generation!=generation||record.deployment.state_epoch!=epoch||
     record.deployment.deployment_sequence==0||record.deployment.owner<0||
     record.deployment.owner>=kPlayerCount||record.deployment.played_card_global_id==0||
     record.deployment.deck_slot<0||record.deployment.deck_slot>=kViewMaxDeckSlots||
     record.deployment.cost<0||record.deployment.cost>15||
     record.deployment.form_code<0||record.deployment.form_code>5))return false;
 out->sequence=record.sequence;out->generation=record.generation;out->state_epoch=record.state_epoch;
 out->cause_sequence=record.cause_sequence;out->tick=record.tick;out->hook_offset=record.hook_offset;
 out->caller_offset=record.caller_offset;out->kind=static_cast<std::uint8_t>(record.kind);
 out->pool=static_cast<std::uint8_t>(record.pool);
 out->terminal_reason=static_cast<std::uint8_t>(record.terminal_reason);out->lethal=record.lethal;
 out->deployment.validated=record.deployment.validated;out->deployment.generation=record.deployment.generation;
 out->deployment.state_epoch=record.deployment.state_epoch;
 out->deployment.deployment_sequence=record.deployment.deployment_sequence;
 out->deployment.owner=record.deployment.owner;
 out->deployment.played_card_global_id=record.deployment.played_card_global_id;
 out->deployment.effective_card_global_id=record.deployment.effective_card_global_id;
 out->deployment.card_parameter=record.deployment.card_parameter;out->deployment.deck_slot=record.deployment.deck_slot;
 out->deployment.cost=record.deployment.cost;out->deployment.form_code=record.deployment.form_code;
 out->deployment.consumed_tick=record.deployment.consumed_tick;
 out->spawn_provenance.kind=static_cast<std::uint8_t>(record.spawn_provenance.kind);
 out->spawn_provenance.hook_offset=record.spawn_provenance.hook_offset;
 out->spawn_provenance.source_data_global_id=record.spawn_provenance.source_data_global_id;
 copy_atomic_combat_fact(record.target,&out->target);copy_atomic_combat_fact(record.immediate_source,&out->immediate_source);
 copy_atomic_combat_fact(record.source,&out->source);copy_atomic_combat_fact(record.projectile,&out->projectile);
 copy_atomic_combat_fact(record.related,&out->related);
 copy_atomic_combat_fact(record.route_source_before,&out->route_source_before);
 copy_atomic_combat_fact(record.route_target_before,&out->route_target_before);
 copy_atomic_combat_fact(record.route_source_after,&out->route_source_after);
 copy_atomic_combat_fact(record.route_target_after,&out->route_target_after);
 out->requested_amount=record.requested_amount;out->actual_amount=record.actual_amount;
 out->pre_hp=record.pre_hp;out->post_hp=record.post_hp;
 out->pre_builtin_shield=record.pre_builtin_shield;out->post_builtin_shield=record.post_builtin_shield;
 out->pre_buff_shield=record.pre_buff_shield;out->post_buff_shield=record.post_buff_shield;
 out->destination_before_x=record.destination_before_x;out->destination_before_y=record.destination_before_y;
 out->destination_after_x=record.destination_after_x;out->destination_after_y=record.destination_after_y;
 return true;
}
char* eta_atomic_event_json(std::uint64_t manager,std::uint32_t generation,std::uint32_t epoch,std::int32_t observation_tick,std::uint64_t before_sequence,std::size_t capacity){
 using namespace eta_partial;
 std::int32_t tick=-1;std::uint64_t next=0;
 if(!eta_atomic_boundary(manager,generation,epoch,&tick,&next)||tick!=observation_tick||next!=before_sequence)return nullptr;
 char* response=static_cast<char*>(std::calloc(capacity,1));if(!response)return nullptr;std::size_t used=0;crprobe::original_event_codec::JsonWriter json(response,capacity,used);
 const auto epoch_first=combatEvents().epoch_first_sequence.load();const auto first=next>epoch_first+kCombatEventRingCapacity?next-kCombatEventRingCapacity:epoch_first;
 // combat_event_telemetry.inc:1596-1604 / local_event_delta.inc:10-18. Ring 0 of
 // the one LocalSession delta; with no installed scope the helper returns the
 // retained oldest, which is the Android #else body this port used to compile.
 const auto transmit_from=localstate::session_event_transmit_from(
  localstate::session_event_delta_capture(),0,generation,epoch,first,next);
 json.begin_object();json.field("ok",true);json.field("schema","native-combat-events.v1");json.field("generation",generation);json.field("stateEpoch",epoch);json.field("observationTick",observation_tick);json.field("capacity",kCombatEventRingCapacity);
 // A2: the envelope reports MEASURED attestation/completeness, aligned with the
 // original formulas (combat_event_telemetry.inc:1618 capability.status derives
 // from identity_matches; :1630 complete = !installed || (identity_matches && rejected==0)).
 AtomicCombatFacts facts{};combat_facts_from_state(manager,generation,epoch,&facts);
 json.field("hookSetInstalled",facts.installed);json.field("hookSetAttested",facts.attested);json.field("complete",facts.complete);
 json.begin_object("capability");json.field("status",facts.identity_matches?"derived":"unavailable");json.field("source","iOS native build-time callbacks; owner-bound epoch, same-collect boundary");json.field("validation","physical slot read-back bound + epoch committed + loaded image byte-evidence verified (eta-verify-image); manager/generation/stateEpoch/tick/nextSequence stable across one collect");json.field("confidence",facts.attested?"high: measured native source in the verified pinned image":"low: physical binding present without verified pinned-image byte evidence");json.field("failClosed",true);json.end_object();
 json.field("epochFirstSequence",epoch_first);json.field("oldestRetainedSequence",first);json.field("transmitFromSequence",transmit_from);json.field("nextSequence",next);json.field("overflowCount",combatEvents().overflow_count.load());json.field("sequenceGapBeforeOldest",first>epoch_first);json.field("rejectedCaptureCount",combatEvents().rejected_capture_count.load());
 json.begin_array("events");bool initial=true;
 for(auto seq=transmit_from;seq<next;++seq){const auto& slot=combatEvents().event_ring[(seq-1)%kCombatEventRingCapacity];if(slot.published_sequence.load(std::memory_order_acquire)!=seq){std::free(response);return nullptr;}const auto record=slot.record;
  if(record.sequence!=seq||record.generation!=generation||record.state_epoch!=epoch||record.tick>observation_tick){std::free(response);return nullptr;}
  if(!initial)json.append(",");if(!original_codec::append_combat_record(json,record)){std::free(response);return nullptr;}initial=false;
 }
 json.end_array();json.end_object();std::int32_t end_tick=-1;std::uint64_t end_sequence=0;
 if(!json.good()||!eta_atomic_boundary(manager,generation,epoch,&end_tick,&end_sequence)||end_tick!=observation_tick||end_sequence!=next){std::free(response);return nullptr;}
 return response;
}

bool eta_atomic_combat_facts(std::uint64_t manager,std::uint32_t generation,std::uint32_t epoch,std::int32_t observation_tick,std::uint64_t before_sequence,AtomicCombatFacts* out){
 if(!out)return false;*out=AtomicCombatFacts{};
 std::int32_t tick=-1;std::uint64_t next=0;
 if(!eta_atomic_boundary(manager,generation,epoch,&tick,&next)||tick!=observation_tick||next!=before_sequence)return false;
 combat_facts_from_state(manager,generation,epoch,out);out->available=true;return true;
}

bool eta_combat_command(const char* command,char* response,std::size_t capacity){
 if(!std::strcmp(command,"eta-verify-image"))return eta_image_verification_json(response,capacity);
 using namespace eta_partial;
 if(!std::strcmp(command,"eta-original-events"))return eta_original_event_records_json(response,capacity);
 if(std::strcmp(command,"eta-combat-arm")&&std::strcmp(command,"eta-combat-events"))return false;
 std::size_t used=0;JsonWriter json(response,capacity,used);
 if(!std::strcmp(command,"eta-combat-arm")){
  MatchState state{};if(!engine_match_state(&state)||state.fixture)return false;
  const bool same_epoch=combatEvents().epoch_active.load()&&state.manager==reinterpret_cast<std::uint64_t>(combatEvents().game_manager.load())&&state.generation==combatEvents().generation.load()&&state.state_epoch==combatEvents().state_epoch.load();
  if(!same_epoch&&!eta_begin_owned_epoch(state,false,response,capacity))return true;
 }

 json.begin_object();json.field("ok",true);json.field("diagnosticOnly",true);json.field("aiInputAccepted",false);json.field("completeHookSetInstalled",false);json.field("completeHookSetAttested",false);json.field("damageEntryBound",locally_bound);json.field("partialEntriesBound",locally_bound?13:0);append_mode1_tuples(json);json.field("mode1Calls",mode1_calls.load());json.field("mode1MatchingCalls",mode1_matching_calls.load());json.field("mode1Stored",mode1_stored.load());json.field("mode1Rejected",mode1_rejected.load());append_action_entry_diagnostics(json);json.field("actionSpawnCalls",action_spawn_calls.load());json.field("actionScopePushes",action_scope_pushes.load());json.field("pendingAddCalls",pending_add_calls.load());json.field("pendingSourceStores",pending_source_stores.load());json.field("actionSourceRecords",action_source_records.load());json.field("areaTickCalls",area_tick_calls.load());json.field("areaScopePushes",area_scope_pushes.load());json.field("areaScopeNestedCallbacks",area_scope_nested_callbacks.load());json.field("areaSourceRecords",area_source_records.load());json.field("areaSourceRejected",area_source_rejected.load());json.field("healCalls",heal_calls.load());json.field("deflectCalls",deflect_calls.load());json.field("consumeCalls",consume_calls.load());json.field("indexedRemoveCalls",indexed_remove_calls.load());
 json.begin_array("lifecycleCalls");for(auto& c:lifecycle_calls)json.element(c.load());json.end_array();
 json.begin_object("impactOutcomeCounts");json.field("nativeReturnRejected",impact_outcomes[0].load());json.field("nativeAcceptedCaptureUnavailable",impact_outcomes[1].load());json.field("nativeAcceptedNotPublished",impact_outcomes[2].load());json.field("published",impact_outcomes[3].load());json.end_object();json.field("impactSampleLimit",8);json.field("impactCallsTotal",lifecycle_calls[1].load());
 json.begin_array("impactProbeSamples");for(unsigned i=0;i<8&&i<impact_probe_count.load();++i){const auto& p=impact_probes[i];json.element_object();json.field("classRva",p.vptr>=image_base?p.vptr-image_base:0);json.field("rawNativeId",p.id);json.field("exactProjectile",p.exact);json.field("preCaptureAccepted",p.capture);json.field("projectileMember",p.projectileMember);json.field("targetMember",p.targetMember);json.field("nativeResult",p.result);json.field("preCount",p.preCount);json.field("postCount",p.postCount);json.end_object();}json.end_array();
 json.field("generation",combatEvents().generation.load());json.field("stateEpoch",combatEvents().state_epoch.load());json.field("epochActive",combatEvents().epoch_active.load());json.field("callbacks",callback_count.load());json.field("rejected",combatEvents().rejected_capture_count.load());json.field("overflow",combatEvents().overflow_count.load());
 json.begin_array("events");
 const auto next=combatEvents().next_sequence.load(std::memory_order_acquire);
 const auto epoch_first=combatEvents().epoch_first_sequence.load();
 const auto first=next>epoch_first+kCombatEventRingCapacity?next-kCombatEventRingCapacity:epoch_first;
 for(auto seq=first;seq<next;++seq){auto& s=combatEvents().event_ring[(seq-1)%kCombatEventRingCapacity];if(s.published_sequence.load()!=seq)continue;const auto& r=s.record;
  json.element_object();json.field("deploymentValidated",r.deployment.validated);json.field("deploymentSequence",r.deployment.deployment_sequence);json.field("deploymentOwner",r.deployment.owner);json.field("playedCardGlobalId",r.deployment.played_card_global_id);json.field("effectiveCardGlobalId",r.deployment.effective_card_global_id);json.field("cardParameter",r.deployment.card_parameter);json.field("deckSlot",r.deployment.deck_slot);json.field("cost",r.deployment.cost);json.field("formCode",r.deployment.form_code);json.field("consumeTick",r.deployment.consumed_tick);json.field("projectileNativeId",r.projectile.native_object_id);json.field("projectileValidated",r.projectile.validated);json.field("routeSourceBefore",r.route_source_before.native_object_id);json.field("routeTargetBefore",r.route_target_before.native_object_id);json.field("routeSourceAfter",r.route_source_after.native_object_id);json.field("routeTargetAfter",r.route_target_after.native_object_id);json.field("terminalReason",static_cast<unsigned>(r.terminal_reason));json.field("callerOffset",r.caller_offset);json.field("sequence",r.sequence);json.field("kind",static_cast<unsigned>(r.kind));json.field("tick",r.tick);json.field("targetValidated",r.target.validated);json.field("targetNativeId",r.target.native_object_id);json.field("targetOwner",r.target.owner);json.field("targetKind",r.target.object_kind);json.field("targetVisibilityValidated",r.target.visibility_validated);json.field("targetInvisibleCount",r.target.invisible_count);json.field("immediateSourceValidated",r.immediate_source.validated);json.field("immediateSourceNativeId",r.immediate_source.native_object_id);json.field("sourceValidated",r.source.validated);json.field("sourceNativeId",r.source.native_object_id);json.field("preHp",r.pre_hp);json.field("postHp",r.post_hp);json.field("preShield",r.pre_builtin_shield);json.field("postShield",r.post_builtin_shield);json.field("requested",r.requested_amount);json.field("actual",r.actual_amount);json.field("lethal",r.lethal);json.field("causeSequence",r.cause_sequence);json.end_object();
 }
 json.end_array();json.end_object();if(!json.good())std::snprintf(response,capacity,"{\"ok\":false,\"error\":\"diagnostic-response-capacity-exceeded\",\"aiInputAccepted\":false}");return true;
}


bool telemetry_combat_object_is_committed(const void *object, bool *vector_valid) {
  if (vector_valid) *vector_valid = false;
  if (object == nullptr) return false;
  void *manager = eta_partial::combatEvents().object_manager.load(std::memory_order_acquire);
  if (manager == nullptr) return false;
  void **objects = nullptr;
  std::int32_t count = 0;
  if (!eta_partial::read_combat_object_vector(manager, &objects, &count)) return false;
  if (vector_valid) *vector_valid = true;
  for (std::int32_t index = 0; index < count; ++index) {
    if (objects[index] == object) return true;
  }
  return false;
}

// B04: exact Android combat_component_type_is over the native component.
bool telemetry_combat_component_type_is(const void *component, const void *owner,
                                         std::int32_t expected) {
  return eta_partial::combat_component_type_is(
      reinterpret_cast<std::uint64_t>(component), reinterpret_cast<std::uint64_t>(owner), expected);
}

bool telemetry_combat_epoch_snapshot(CombatTelemetryEpoch *out) {
  if (out == nullptr) return false;
  *out = CombatTelemetryEpoch{};
  eta_partial::CombatCaptureContext context{};
  if (!eta_partial::current_combat_capture_context(&context)) return false;
  out->generation = context.generation;
  out->state_epoch = context.state_epoch;
  out->tick = context.tick;
  out->object_manager = context.object_manager;
  out->game_manager = context.game_manager;
  return out->generation != 0 && out->state_epoch != 0;
}

void telemetry_note_queued_deploy(std::uint64_t manager,const char* command_json) {
  eta_partial::remember_enqueued_mirror_descriptor(manager,command_json);
}

// Android capture_combat_entity:723-761 over the explicit context manager.
bool telemetry_capture_combat_entity(const void *object, void *object_manager,
                                     CombatEntityCapture *out) {
  if (out == nullptr) return false;
  *out = CombatEntityCapture{};
  if (object == nullptr || object_manager == nullptr) return false;
  eta_partial::CombatEntityFact fact{};
  eta_partial::capture_combat_entity(object, object_manager, &fact);
  out->validated = fact.validated;
  out->present = fact.present;
  out->visibility_validated = fact.visibility_validated;
  out->native_object_id = fact.native_object_id;
  out->owner = fact.owner;
  out->object_index = fact.object_index;
  out->secondary_index = fact.secondary_index;
  out->card_id = fact.card_id;
  out->object_kind = fact.object_kind;
  out->x = fact.position_x;
  out->y = fact.position_y;
  out->invisible_count = fact.invisible_count;
  return out->validated && out->present;
}

bool telemetry_combat_object_is_committed_in_manager(const void *object, void *object_manager,
                                                     bool *vector_valid) {
  if (vector_valid) *vector_valid = false;
  if (object == nullptr || object_manager == nullptr) return false;
  void **objects = nullptr;
  std::int32_t count = 0;
  if (!eta_partial::read_combat_object_vector(object_manager, &objects, &count)) return false;
  if (vector_valid) *vector_valid = true;
  for (std::int32_t index = 0; index < count; ++index) {
    if (objects[index] == object) return true;
  }
  return false;
}

// B05 (K14/E16): the shared observer registration Android performs inside
// install_remaining_runtime_hooks (remaining_runtime_telemetry.inc:2316-2321).
// The combat lane keeps its exact call positions; only the owners of the
// remaining state are swapped in here. Null unbinds.
void telemetry_bind_remaining_lifecycle_observers(CombatRemainingSpawnNote spawn,
                                                  CombatRemainingRemoveBegin remove_begin,
                                                  CombatRemainingRemoveEnd remove_end,
                                                  CombatRemainingProvenanceNote provenance) {
  eta_partial::g_combat_remaining_spawn_observer = spawn;
  eta_partial::g_combat_remaining_remove_begin_observer = remove_begin;
  eta_partial::g_combat_remaining_remove_end_observer = remove_end;
  eta_partial::g_remaining_provenance_note = provenance;
}
// B05: register the remaining reject counter bridge; null unbinds.
void telemetry_bind_remaining_reject_observer(CombatRemainingRejectNote reject) {
  eta_partial::g_remaining_reject_note = reject;
}
} // namespace crprobe
#undef LOGE
