#pragma once
#include "probe_action_spawn_contract.h"
#include <cstdint>
#include <cstddef>
namespace crprobe::action_spawn {
enum class EntryStage : unsigned {NotRead,NoArguments,ActionVptrUnreadable,WrongActionVptr,SourceUnreadable,NullSource,SourceNotMember,SourceDataUnreadable,SourceGidInvalid,ActionGidInvalid,SourceVptrUnreadable,SourceVptrInvalid,Accepted,CaptureUnavailable};
inline const char* entry_stage_name(EntryStage s){
  constexpr const char* names[]={"not-read","null-arguments","action-vptr-unreadable","action-vptr-mismatch","context-source-unreadable","null-source","source-not-live-member","source-data-unreadable","source-gid-unreadable-or-zero","action-gid-unreadable-or-zero","source-vptr-unreadable","source-vptr-invalid","accepted","capture-context-unavailable"};
  const auto i=static_cast<unsigned>(s);return i<14?names[i]:"unknown";
}
struct EntryTrace {
  EntryStage stage=EntryStage::NotRead;
  bool action_vptr_read=false,source_read=false,source_data_read=false,source_gid_read=false,action_gid_read=false,source_vptr_read=false;
  std::uint64_t action_vptr=0,source=0,source_data=0,source_vptr=0;
  std::uint32_t source_gid=0,action_gid=0,source_native_id=0;
  bool source_fact_read=false,source_validated=false,source_present=false;
  bool source_data_vptr_read=false,source_table_read=false,source_table_type_read=false,action_table_read=false,action_table_type_read=false;
  std::uint64_t source_data_vptr=0,source_table=0,action_table=0;
  std::int32_t source_table_type=0,action_table_type=0;
};
template<class Read> bool read_global_id(std::uint64_t data,std::int32_t* out,Read& read,bool* read_ok=nullptr,std::uint32_t* observed=nullptr) {
  std::uint32_t raw=0;
  if(read_ok)*read_ok=false;
  if(!data||!out||!read(data+0x40,&raw,sizeof(raw)))return false;
  if(read_ok)*read_ok=true;
  if(observed)*observed=raw;
  if(!raw)return false;
  *out=static_cast<std::int32_t>(raw);return true;
}
template<class Fact,class Read,class Capture>
bool read_producer_entry(const void* action_data,const void* action_context,Epoch epoch,
                         std::uint64_t image_base,Read& read,Capture& capture,Producer<Fact>* out,EntryTrace* trace=nullptr) {
  EntryTrace local{};EntryTrace& t=trace?*trace:local;t={};
  if(!out){t.stage=EntryStage::NoArguments;return false;}
  *out={};
  if(!action_data||!action_context){t.stage=EntryStage::NoArguments;return false;}
  const auto action=reinterpret_cast<std::uint64_t>(action_data);
  const auto context=reinterpret_cast<std::uint64_t>(action_context);
  t.action_vptr_read=read(action,&t.action_vptr,sizeof(t.action_vptr));
  if(!t.action_vptr_read){t.stage=EntryStage::ActionVptrUnreadable;return false;}
  if(t.action_vptr!=image_base+0x141af98){t.stage=EntryStage::WrongActionVptr;return false;}
  t.source_read=read(context+8,&t.source,sizeof(t.source));
  if(!t.source_read){t.stage=EntryStage::SourceUnreadable;return false;}
  if(!t.source){t.stage=EntryStage::NullSource;return false;}
  Fact fact{};capture(reinterpret_cast<const void*>(t.source),epoch.object_manager,&fact);
  t.source_fact_read=true;t.source_validated=fact.validated;t.source_present=fact.present;t.source_native_id=fact.native_object_id;
  if(!fact.validated||!fact.present){t.stage=EntryStage::SourceNotMember;return false;}
  std::int32_t source_gid=-1,action_gid=-1;
  t.source_data_read=read(t.source+0x48,&t.source_data,sizeof(t.source_data));
  if(!t.source_data_read){t.stage=EntryStage::SourceDataUnreadable;return false;}
  if(!read_global_id(t.source_data,&source_gid,read,&t.source_gid_read,&t.source_gid)){t.stage=EntryStage::SourceGidInvalid;return false;}
  if(!read_global_id(action,&action_gid,read,&t.action_gid_read,&t.action_gid)){t.stage=EntryStage::ActionGidInvalid;return false;}
  t.source_vptr_read=read(t.source,&t.source_vptr,sizeof(t.source_vptr));
  if(!t.source_vptr_read){t.stage=EntryStage::SourceVptrUnreadable;return false;}
  if(t.source_vptr<=image_base){t.stage=EntryStage::SourceVptrInvalid;return false;}
  out->active=true;out->capture=epoch;out->source_pointer=reinterpret_cast<const void*>(t.source);
  out->source_native_object_id=fact.native_object_id;out->source=fact;
  out->source_vtable_offset=t.source_vptr-image_base;out->source_data_global_id=source_gid;
  out->action_data_global_id=action_gid;
  // Original optional metadata: missing mode remains -1, missing expected gid=0.
  // Neither introduces a new entry-acceptance condition.
  std::int32_t mode=-1;std::uint64_t expected_data=0;
  if(read(action+0xec,&mode,sizeof(mode)))out->action_mode=mode;
  if(read(action+0xf0,&expected_data,sizeof(expected_data)))out->expected_child_data_read=read_global_id(expected_data,&out->expected_child_data_global_id,read);
  // Same-entry copied metadata only, no new acceptance condition and no engine call.
  t.source_data_vptr_read=read(t.source_data,&t.source_data_vptr,sizeof(t.source_data_vptr));
  t.source_table_read=read(t.source_data+0x10,&t.source_table,sizeof(t.source_table));
  if(t.source_table_read&&t.source_table)t.source_table_type_read=read(t.source_table+0x84,&t.source_table_type,sizeof(t.source_table_type));
  t.action_table_read=read(action+0x10,&t.action_table,sizeof(t.action_table));
  if(t.action_table_read&&t.action_table)t.action_table_type_read=read(t.action_table+0x84,&t.action_table_type,sizeof(t.action_table_type));
  t.stage=EntryStage::Accepted;return true;
}
} // namespace crprobe::action_spawn
