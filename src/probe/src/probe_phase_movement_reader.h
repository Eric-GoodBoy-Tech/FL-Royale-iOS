#pragma once
#include <cstdint>
#include <cstring>
#include "phase_runtime_layout.h"
namespace crprobe::phase_movement {
constexpr std::int32_t kUnset=(-2147483647-1);
struct Snapshot { bool component_valid=false, progress_read=false, valid=false; std::int32_t progress=kUnset; };
// Original phase_component_at:354-371, snapshot:504-511; native field
// proven in the paired MovementDelta methods, not copied from Android alone.
// The progress gate is the named Android helper (phase_runtime_telemetry.inc:505-511).
template<class Read,class Identity> Snapshot capture(std::uint64_t object,Read read,Identity identity) {
 Snapshot out; unsigned char header[0x28]{}; std::uint64_t vector=0,component=0,owner=0;
 std::int32_t capacity=0,count=0;
 if(!object || !read(object,header,sizeof(header)))return out;
 std::memcpy(&vector,header+0x18,8);std::memcpy(&capacity,header+0x20,4);std::memcpy(&count,header+0x24,4);
 if(!vector || count<=1 || capacity<count || capacity>64)return out;
 std::uint64_t slots[64]{};
 if(!read(vector,slots,static_cast<std::size_t>(count)*8))return out;
 component=slots[1];
 if(!component || !read(component,header,sizeof(header)))return out;
 std::memcpy(&owner,header+8,8);
 if(owner!=object || !identity(component))return out;
 out.component_valid=true;
 if(!read(component+cr_phase_runtime::kClassicChargeProgressOffset,&out.progress,4))return out;
 out.progress_read=true;
 out.valid=cr_phase_runtime::valid_classic_charge_progress(out.progress);
 return out;
}
}
