#pragma once
#include <cstdint>
#include <cstring>
#include "phase_runtime_layout.h"
namespace crprobe::phase_decay {
constexpr std::int32_t kUnset=(-2147483647-1);
enum class Status { NotApplicable,Valid,Invalid };
struct Snapshot {
 Status status=Status::Invalid;
 bool progress_known=false,decay_known=false;
 std::int32_t progress=kUnset,decay=kUnset;
};
// Layout is a SOURCE-contract parameter, NOT an attested iOS binding.
struct Layout {std::uint64_t head=0x10,count=0x18,next=0,hash=8,key=0x10,value=0x14,node_size=0x18;};
constexpr std::int32_t kProgressKey=1846274699,kDecayKey=531698662;
constexpr std::uint64_t kMaximumCount=128;
constexpr std::int32_t kProgressLimit=50,kDecayDuration=7000;
// Port of phase_runtime_telemetry.inc380-460. No engine calls or writes.
// Caller must prove the platform map/node layout BEFORE using engine memory.
template<class Read> Snapshot capture(std::uint64_t map,std::int32_t stage,Read read,Layout l={}) {
 Snapshot out;
 const auto field=[&](std::uint64_t base,std::uint64_t off,auto *value){
  return base && off<=UINT64_MAX-base && read(base+off,value,sizeof(*value));
 };
 std::uint64_t head=0,count=0;
 if(!field(map,l.head,&head) || !field(map,l.count,&count) || count>kMaximumCount || ((count==0)!=(head==0)))return out;
 if(!count){out.status=Status::NotApplicable;return out;}
 std::uint64_t seen[kMaximumCount]={};std::int32_t keys[kMaximumCount]={};
 // Source nodes are 24 bytes; larger unproven layouts are not guessed.
 if(l.node_size!=24 || l.next>16 || l.hash>16 || l.key>20 || l.value>20)return out;
 auto node=head;
 for(std::uint64_t i=0;i<count;++i){
  unsigned char bytes[24];
  if(!node || !read(node,bytes,sizeof(bytes)))return {};
  for(std::uint64_t j=0;j<i;++j)if(seen[j]==node)return {};
  std::int64_t hash;std::int32_t key,value;std::uint64_t next;
  std::memcpy(&hash,bytes+l.hash,8);std::memcpy(&key,bytes+l.key,4);
  std::memcpy(&value,bytes+l.value,4);std::memcpy(&next,bytes+l.next,8);
  if(hash!=std::int64_t(key))return {};
  for(std::uint64_t j=0;j<i;++j)if(keys[j]==key)return {};
  seen[i]=node;keys[i]=key;
  if(key==kProgressKey){out.progress_known=true;out.progress=value;}
  else if(key==kDecayKey){out.decay_known=true;out.decay=value;}
  node=next;
 }
 std::uint64_t final_head=0,final_count=0;
 if(node || !field(map,l.head,&final_head) || !field(map,l.count,&final_count) || final_head!=head || final_count!=count)return {};
 if(!out.progress_known && !out.decay_known){out.status=Status::NotApplicable;return out;}
 if(out.progress_known && (out.progress<0 || out.progress>kProgressLimit || cr_phase_runtime::attack_sequence_stage_from_progress(out.progress)!=stage))return {};
 if(out.decay_known && (out.decay<0 || out.decay>kDecayDuration))return {};
 out.status=Status::Valid;return out;
}
}
