#pragma once
#include <cstdint>
#include <cstddef>
namespace crprobe {
using CombatShieldRead=bool(*)(std::uint64_t,void*,std::size_t);
// Original combat_event_telemetry.inc863-901, known effects/Buff classes.
inline bool read_original_buff_shield(std::uint64_t object,std::uint64_t base,CombatShieldRead read,std::int32_t* out){
 if(!object||!base||!read||!out)return false;
 auto ptr=[&](std::uint64_t a,std::uint64_t& n){return read(a,&n,sizeof(n));};
 auto num=[&](std::uint64_t a,std::int32_t& n){return read(a,&n,sizeof(n));};
 std::uint64_t components=0,component=0,vptr=0,owner=0,entries=0;std::int32_t cap=0,count=0,capacity=0,used=0;
 if(!ptr(object+0x18,components)||!num(object+0x20,cap)||!num(object+0x24,count)||count<=3||cap<count||cap>64||!components||!ptr(components+24,component)||!component)return false;
 if(!ptr(component,vptr)||vptr!=base+0x1428870||!ptr(component+8,owner)||owner!=object||!ptr(component+0x18,entries)||!num(component+0x20,capacity)||!num(component+0x24,used)||used<0||capacity<used||capacity>64||(used&&!entries))return false;
 for(std::int32_t index=0;index<used;++index){std::uint64_t entry=0,asset=0,asset_class=0;std::int32_t shield_config=0,current=0;
  if(!ptr(entries+static_cast<std::uint64_t>(index)*8,entry))return false;
  if(!entry)continue;
  if(!ptr(entry+0x18,asset))return false;
  if(!asset)continue;
  if(!ptr(asset,asset_class))return false;
  if(asset_class!=base+0x1408940)continue;
  if(!num(asset+0x140,shield_config))return false;
  if(shield_config<=0)continue;
  if(!num(entry+0x54,current)||current<0)return false;
  *out=current;
  return true;
 }
 return false;
}
}
