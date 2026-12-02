#pragma once
#include <cstdint>
#include <cstring>
#include "probe_phase_config_reader.h"
// Exact-build phase object/buff offsets shared with the native hook layer
// (Android phase_runtime_layout.h). Buff-scale readback needs the same
// component/entry/asset offsets the Android snapshot uses.
#include "phase_runtime_layout.h"
namespace crprobe::phase_base {
constexpr std::int32_t kUnset=(-2147483647-1);
struct Snapshot {
 bool component_valid=false,data_readable=false,values_read=false,valid=false;
 phase_config::Snapshot config=phase_config::capture(nullptr,0);
 std::int32_t stage=kUnset,timeline=kUnset,load=kUnset,deploy=kUnset,previous=kUnset;
};
// Original phase_component_at354-371/read_native_phase_snapshot463-492.
// Field offsets backed by paired TargetSet/StateSetter producers.
template<class Read,class Identity> Snapshot capture(std::uint64_t object,Read read,Identity identity) {
 Snapshot out;unsigned char entity[0x164]{},component_bytes[0x2c]{},data_probe[0x6a4]{};
 std::uint64_t vector=0,component=0,owner=0,data=0;std::int32_t capacity=0,count=0;
 if(!object || !read(object,entity,sizeof(entity)))return out;
 std::memcpy(&vector,entity+0x18,8);std::memcpy(&capacity,entity+0x20,4);std::memcpy(&count,entity+0x24,4);
 if(!vector || count<=0 || capacity<count || capacity>64)return out;
 std::uint64_t slots[64]{};
 if(!read(vector,slots,static_cast<std::size_t>(count)*8))return out;
 component=slots[0];
 if(!component || !read(component,component_bytes,sizeof(component_bytes)))return out;
 std::memcpy(&owner,component_bytes+8,8);
 if(owner!=object || !identity(component))return out;
 out.component_valid=true;
 std::memcpy(&data,entity+0x48,8);
 if(!data || !read(data,data_probe,sizeof(data_probe)))return out;
 out.data_readable=true;
 std::memcpy(&out.stage,component_bytes+0x20,4);std::memcpy(&out.timeline,component_bytes+0x24,4);
 std::memcpy(&out.load,component_bytes+0x28,4);std::memcpy(&out.deploy,entity+0x15c,4);std::memcpy(&out.previous,entity+0x160,4);
 out.values_read=true;
 const auto time_valid=[](std::int32_t value){return value>=0 && value<=3600000;};
 out.valid=out.stage>=-1 && out.stage<=255 && time_valid(out.timeline) && time_valid(out.load) && time_valid(out.deploy) && time_valid(out.previous);
 if(out.valid)out.config=phase_config::capture(data_probe,sizeof(data_probe));
 return out;
}
} // namespace crprobe::phase_base
