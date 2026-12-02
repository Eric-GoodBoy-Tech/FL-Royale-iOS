#pragma once
#include <cstdint>
#include "probe_disk_macho_pin_v2.h"
namespace crprobe {
struct DiskMachOIdentity {bool signature_layout=false,normalized_hash=false;std::uint64_t file_bytes=0;char raw_sha[65]={},normalized_sha[65]={};const char* reason="not-checked";bool ok()const{return signature_layout&&normalized_hash;}};
bool eta_verify_disk_macho_identity(const char* path,DiskMachOIdentity* out,const disk_macho_pin::Geometry& geometry=disk_macho_pin::kStockGeometry);
}
