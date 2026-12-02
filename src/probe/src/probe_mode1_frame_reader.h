#pragma once
#include <cstdint>
#include <cstddef>
namespace crprobe::action_spawn {
struct Mode1Frame {std::uint64_t caller=0,request_slot=0;bool forwarded=false;};
// Native only: known616cd4 frame(-30), savedLR+28, outer request argument+158.
// Original accepted caller stays616544. No arbitrary stack walking or new caller.
template<class Read> Mode1Frame recover_mode1_frame(std::uint64_t base,std::uint64_t caller,
                                                  std::uint64_t caller_sp,std::uint64_t direct_slot,Read& read){
 Mode1Frame result{caller,direct_slot,false};
 if(caller!=base+0x616d40||!caller_sp)return result;
 std::uint64_t outer=0,slot=0;
 if(!read(caller_sp+0x28,&outer,sizeof(outer))||outer!=base+0x616544||
    !read(caller_sp+0x188,&slot,sizeof(slot)))return result;
 result.caller=outer;result.request_slot=slot;result.forwarded=true;return result;
}
} // namespace crprobe::action_spawn
