#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
namespace crprobe::phase_config {
constexpr std::int32_t kUnset=(-2147483647-1);
enum Field : std::size_t { DeployTime,HitSpeed,DashTime,BaseSpeed,ChargeMultiplier,Count };
struct Value {bool located=false,read=false;std::int32_t raw=kUnset;};
struct Snapshot {Value values[Count]{};bool complete=false;};
// These iOS offsets are paired from original/native callers/getters.

inline Snapshot capture(const unsigned char *data,std::size_t size){
 Snapshot out;
 struct Known {Field field;std::size_t offset;};
 constexpr Known known[]={{DeployTime,0x490},{HitSpeed,0x418},{BaseSpeed,0x410},{ChargeMultiplier,0x43c},{DashTime,0x6a0}};
 for(const auto &k:known){
  auto &v=out.values[k.field];v.located=true;
  if(data && k.offset<=size && sizeof(v.raw)<=size-k.offset){std::memcpy(&v.raw,data+k.offset,sizeof(v.raw));v.read=true;}
 }
 out.complete=true;
 for(const auto &v:out.values)out.complete=out.complete && v.located && v.read;
 return out;
}
}
