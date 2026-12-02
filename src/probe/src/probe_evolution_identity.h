#pragma once
#include <cstdint>
#include <cstring>
#include <cstddef>
namespace crprobe {
// Original combat_event_telemetry.inc453-495 and cr_replay_probe.cpp2525-2534.
// iOS matching original card-form consumer553ed0-553f58; no native calls.
template<class Read> bool resolve_evolution_identity(std::uint64_t root, std::int32_t form,
    std::uint32_t* output,Read read) {
 if(!root||!output||form!=1)return false;
 unsigned char base[0x230]{};if(!read(root,base,sizeof(base)))return false;
 std::uint64_t data=0;std::int32_t capacity=0,count=0;
 std::memcpy(&data,base+0x220,8);std::memcpy(&capacity,base+0x228,4);std::memcpy(&count,base+0x22c,4);
 if(count<0||capacity<count||capacity>16||(count&&data==0))return false;
 std::uint64_t items[16]{};if(count&&!read(data,items,static_cast<std::size_t>(count)*8))return false;
 bool selected=false;std::uint32_t selected_gid=0;
 for(std::int32_t i=0;i<count;++i){
  unsigned char candidate[0x2b0]{},metadata[0x68]{};std::uint64_t meta=0;std::int32_t code=-1;
  if(!items[i]||!read(items[i],candidate,sizeof(candidate)))return false;
  std::memcpy(&meta,candidate+0x2a8,8);if(!meta||!read(meta,metadata,sizeof(metadata)))return false;
  std::memcpy(&code,metadata+0x64,4);if(code<0||code>5)return false;
  if(code!=form)continue;
  if(selected) { return false; }
  selected=true;std::memcpy(&selected_gid,candidate+0x40,4);
 }
 if(!selected||!selected_gid) { return false; }
 *output=selected_gid;return true;
}
}
