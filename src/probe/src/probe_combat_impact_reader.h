#pragma once
#include <cstddef>
#include <cstdint>
#include "combat_impact_capture.h"
namespace crprobe { namespace combat {
using Read = bool(*)(std::uint64_t, void*, std::size_t);
using Readable = bool(*)(std::uint64_t, std::size_t);
struct ProcessedHeader { std::uint64_t data=0; std::int32_t capacity=0, count=0; };
// Exact iOS impact61a0bc -> append02a60c evidence: vector60, capacity68,count6c.
inline bool read_processed_header(Read read, std::uint64_t object, ProcessedHeader* out) {
  if (!read || !out || object>UINT64_MAX-0x70) return false;
  ProcessedHeader value;
  if (!read(object+0x60,&value.data,sizeof(value.data)) ||
      !read(object+0x68,&value.capacity,sizeof(value.capacity)) ||
      !read(object+0x6c,&value.count,sizeof(value.count)) ||
      value.count<0 || value.capacity<value.count || value.capacity>100000 ||
      (value.count!=0 && value.data==0)) return false;
  *out=value;return true;
}
inline cr_combat_impact::ProcessedTargetDecision classify_impact_append(
    const ProcessedHeader& before,const ProcessedHeader& after,std::uint32_t id,Readable readable) {
  using D=cr_combat_impact::ProcessedTargetDecision;
  if (!readable || after.count<0 || after.capacity<after.count || after.capacity>100000 || !after.data ||
      !readable(after.data,static_cast<std::size_t>(after.count)*sizeof(std::int32_t))) return D::RejectBounds;
  return cr_combat_impact::classify_processed_target_append(
      reinterpret_cast<const std::int32_t*>(after.data),before.count,after.count,after.capacity,id);
}
}}
