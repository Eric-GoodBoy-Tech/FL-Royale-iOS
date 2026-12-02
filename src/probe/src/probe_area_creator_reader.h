#pragma once
#include <cstdint>
#include <cstddef>
namespace crprobe {
template<class Read> bool read_verified_area_creator(std::uint64_t address,std::uint64_t base,std::uint64_t* creator,Read read){
 if(!creator)return false;*creator=0;if(!address||!base)return false;
 std::uint64_t vptr=0,value=0;
 if(!read(address,&vptr,sizeof(vptr))||vptr!=base+0x1422e00)return false;
 if(!read(address+0x130,&value,sizeof(value)))return false;
 *creator=value;return true;
}
}
