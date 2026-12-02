#include "probe_disk_macho_identity.h"
#include "probe_disk_macho_pin_v2.h"
#include <CommonCrypto/CommonDigest.h>
#include <mach-o/loader.h>
#include <cstdio>
#include <cstring>
#include <algorithm>
namespace crprobe {
namespace {void hex(const unsigned char* bytes,char* out){for(unsigned i=0;i<CC_SHA256_DIGEST_LENGTH;++i)std::snprintf(out+i*2,3,"%02x",bytes[i]);}}
bool eta_verify_disk_macho_identity(const char* path,DiskMachOIdentity* out,const disk_macho_pin::Geometry& geometry){
 if(!out)return false;*out={};FILE* file=std::fopen(path,"rb");if(!file){out->reason="disk-image-unreadable";return false;}
 if(std::fseek(file,0,SEEK_END)){std::fclose(file);out->reason="disk-image-size-unavailable";return false;}const auto size=std::ftell(file);if(size<=0){std::fclose(file);out->reason="disk-image-empty";return false;}out->file_bytes=static_cast<std::uint64_t>(size);
 linkedit_data_command signature{};segment_command_64 segment{};
 const bool sig_read=!std::fseek(file,static_cast<long>(geometry.signature_command),SEEK_SET)&&std::fread(&signature,1,sizeof(signature),file)==sizeof(signature);
 const bool seg_read=!std::fseek(file,static_cast<long>(geometry.linkedit_command),SEEK_SET)&&std::fread(&segment,1,sizeof(segment),file)==sizeof(segment);
 out->signature_layout=sig_read&&seg_read&&signature.cmd==LC_CODE_SIGNATURE&&signature.cmdsize==sizeof(signature)&&signature.dataoff==geometry.prefix_bytes&&std::uint64_t(signature.dataoff)+signature.datasize==out->file_bytes&&segment.cmd==LC_SEGMENT_64&&!std::strncmp(segment.segname,"__LINKEDIT",16)&&segment.vmaddr==geometry.linkedit_vmaddr&&segment.vmsize==geometry.linkedit_vmsize&&segment.fileoff==geometry.linkedit_fileoffset&&segment.fileoff+segment.filesize==out->file_bytes;
 if(!out->signature_layout){std::fclose(file);out->reason="signature-linkedit-layout-mismatch";return false;}
 if(std::fseek(file,0,SEEK_SET)){std::fclose(file);out->reason="disk-image-seek-failed";return false;}
 CC_SHA256_CTX raw{},normalized{};CC_SHA256_Init(&raw);CC_SHA256_Init(&normalized);std::uint8_t block[32768]={};std::uint64_t done=0;
 while(done<out->file_bytes){const auto count=static_cast<std::size_t>(std::min<std::uint64_t>(sizeof(block),out->file_bytes-done));if(std::fread(block,1,count,file)!=count){std::fclose(file);out->reason="disk-image-read-failed";return false;}CC_SHA256_Update(&raw,block,static_cast<CC_LONG>(count));
  const auto normalized_count=done<geometry.prefix_bytes?static_cast<std::size_t>(std::min<std::uint64_t>(count,geometry.prefix_bytes-done)):0;
  for(std::size_t i=0;i<geometry.normalized_range_count;++i){const auto& range=geometry.normalized_ranges[i];const auto begin=std::max(done,range.offset),end=std::min(done+normalized_count,range.offset+range.size);if(begin<end)std::memset(block+begin-done,0,static_cast<std::size_t>(end-begin));}
  if(normalized_count)CC_SHA256_Update(&normalized,block,static_cast<CC_LONG>(normalized_count));done+=count;
 }
 std::fclose(file);unsigned char digest[CC_SHA256_DIGEST_LENGTH]={};CC_SHA256_Final(digest,&raw);hex(digest,out->raw_sha);CC_SHA256_Final(digest,&normalized);hex(digest,out->normalized_sha);out->normalized_hash=!std::strcmp(out->normalized_sha,geometry.normalized_sha);out->reason=out->ok()?"normalized-disk-macho-identity-verified":"normalized-disk-macho-hash-mismatch";return out->ok();
}
}
