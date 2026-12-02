#include "probe_eta_image_verify.h"
#include "probe_eta_image_pin_v2.h"
#include "probe_b04_image_pin.h"
#include "probe_joint_device_pin.h"
#include "probe_joint_catalyst_pin.h"
#include "probe_homebrew_image_pin.h"
#include "probe_native_step_image_pin.h"
#include "probe_native_step_device_pin.h"
#include "probe_tower_device_pin.h"
#include "probe_no_temp_sweep_image_pin.h"
#include "probe_dagger_image_pin.h"
#include "probe_dagger_carrier.h"
#include "probe_native_step_carrier.h"
#include "probe_disk_macho_identity.h"
#include "probe_image_digest.h"
#include "probe_engine_bridge.h"
#include "probe_json.h"
#include <CommonCrypto/CommonDigest.h>
#include <mach-o/loader.h>
#include <mach/machine.h>
#include <cstdio>
#include <cstring>
#include <algorithm>
namespace crprobe {
namespace {
void hex_sha(const unsigned char* bytes,char* out){for(unsigned i=0;i<CC_SHA256_DIGEST_LENGTH;++i)std::snprintf(out+i*2,3,"%02x",bytes[i]);}
// Loaded-text reader used only for the pinned __text hash. The verifier runs
// in the target process, and loaded_text_start is the __text section it just
// validated against the image's own load commands, so a direct byte read is
// exact. Measured on the live macCatalyst client: vm_read_overwrite copied 0x00
// for the byte at __text+0xFFFEEC while both the on-disk __text and a direct
// read hold 0xf6 (the direct read hashes to the pin's 07d9d3bd...). This changes
// only how the loaded bytes are copied, not the gate: every byte of the loaded
// __text is still hashed and compared with the pin.
bool read_loaded_text(std::uint64_t address,void* out,std::size_t size){
 if(address==0||out==nullptr||size==0)return false;
 volatile const unsigned char* source=reinterpret_cast<volatile const unsigned char*>(static_cast<std::uintptr_t>(address));
 unsigned char* destination=static_cast<unsigned char*>(out);
 for(std::size_t i=0;i<size;++i)destination[i]=source[i];
 return true;
}
std::uint32_t image_platform(std::uint64_t base,const mach_header_64& header){
 std::uint64_t pos=base+sizeof(header),end=pos+header.sizeofcmds;
 for(std::uint32_t i=0;i<header.ncmds;++i){
  load_command cmd{};if(!read_bytes(pos,&cmd,sizeof(cmd))||cmd.cmdsize<sizeof(cmd)||pos+cmd.cmdsize>end)return 0;
  if(cmd.cmd==LC_BUILD_VERSION){build_version_command b{};if(!read_bytes(pos,&b,sizeof(b)))return 0;return b.platform;}
  pos+=cmd.cmdsize;
 }
 return 0;
}
const eta_image_pin::Profile* select_profile(const mach_header_64& header,std::uint64_t base){
 // B04 branch carrier: the stamped cave is a stronger identity than geometry.
 // Checked before the historical geometry matches; the branch profile is
 // regenerated after every semantic merge.
 if(header.ncmds==b04_image_pin::kProfile.load_command_count&&header.sizeofcmds==b04_image_pin::kProfile.load_command_bytes){
  std::uint8_t stamp[16]={};
  std::uint32_t rows=0;
  if(read_bytes(base+b04_image_pin::kStampOffset,stamp,sizeof(stamp))&&
     !std::memcmp(stamp,"CRB04CAR",8)&&
     (std::memcpy(&rows,stamp+8,sizeof(rows)),rows==b04_image_pin::kStampRows))
   return &b04_image_pin::kProfile;
 }
 // Joint B03+B04+B06 device product: the whole final main carries the B04
 // stamp, the B04 tail caves and the four tower carrier entries.  Selecting it
 // before the per-batch device profiles makes the single verified joint profile
 // the exact identity for every B03/B04/B06 consumer.
 if(header.ncmds==joint_device_pin::kProfile.load_command_count&&header.sizeofcmds==joint_device_pin::kProfile.load_command_bytes){
  std::uint8_t stamp[16]={};
  std::uint32_t rows=0;
  bool tower_any=false,tower_all=true;
  for(const auto& row:dagger_carrier::kRows){
   std::uint32_t word=0;
   const bool patched=read_u32(base+row.entry,&word)&&word==(0x14000000u|((row.cave-row.entry)>>2 & 0x3ffffffu));
   tower_any=tower_any||patched;tower_all=tower_all&&patched;
  }
  if(read_bytes(base+joint_device_pin::kStampOffset,stamp,sizeof(stamp))&&
     !std::memcmp(stamp,"CRB04CAR",8)&&
     (std::memcpy(&rows,stamp+8,sizeof(rows)),rows==joint_device_pin::kStampRows)&&
     tower_any&&tower_all)
  // The joint geometry is shared by the device product and the macCatalyst
  // product.  The platform field (LC_BUILD_VERSION) selects the exact pin: the
  // Catalyst assembler rewrites the declaration of the device main, so the
  // header/load-command blocks and the whole-image identity differ even though
  // __text and the carrier ranges are the same bytes.
  return image_platform(base,header)==6u?&joint_catalyst_pin::kProfile:&joint_device_pin::kProfile;
 }
 if(header.ncmds==eta_image_pin::kStockProfile.load_command_count&&header.sizeofcmds==eta_image_pin::kStockProfile.load_command_bytes)return &eta_image_pin::kStockProfile;
 if(header.ncmds==eta_image_pin::kPatchedProfile.load_command_count&&header.sizeofcmds==eta_image_pin::kPatchedProfile.load_command_bytes)return &eta_image_pin::kPatchedProfile;
 if(header.ncmds==homebrew_image_pin::kProfile.load_command_count&&header.sizeofcmds==homebrew_image_pin::kProfile.load_command_bytes){
  // All personal candidates share load-command geometry. The platform selects
  // the device product lane (2) or the personal macCatalyst lane (6); the
  // native entry branch then selects the step profile. A device image never
  // falls through to a Catalyst pin even if the bytes happen to agree.
  const std::uint32_t platform=image_platform(base,header);
  std::uint32_t entry=0;
  const auto delta=static_cast<std::int64_t>(native_step_carrier::kCave)-static_cast<std::int64_t>(native_step_carrier::kEntry);
  const bool native_entry=read_u32(base+native_step_carrier::kEntry,&entry)&&entry==(0x14000000u | ((delta>>2)&0x3ffffffu));
  if(platform==2u){
   // CU-000398/399/408 device lane: the four-entry tower carrier extends the
   // existing B03/native-step product. A partially patched tower set is
   // invalid; an unpatched image keeps the prior native-step device pin.
   bool tower_any=false,tower_all=true;
   for(const auto& row:dagger_carrier::kRows){
    std::uint32_t word=0;
    const bool patched=read_u32(base+row.entry,&word)&&word==(0x14000000u|((row.cave-row.entry)>>2 & 0x3ffffffu));
    tower_any=tower_any||patched;tower_all=tower_all&&patched;
   }
   if(tower_any)return tower_all?&tower_device_pin::kProfile:nullptr;
   if(native_entry)return &native_step_device_pin::kProfile;
   return nullptr;
  }
  // Personal Catalyst candidates share load-command geometry. The native entry
  // branch selects the step lane; the exact swept/nonswept call word chooses
  // one distinct full-image profile. Any other word still fails the old pin.
  std::uint32_t dagger=0;
  const auto& d=dagger_carrier::kRows[0];
  if(read_u32(base+d.entry,&dagger) && dagger==(0x14000000u|((d.cave-d.entry)>>2 & 0x3ffffffu)))
   return &dagger_image_pin::kProfile;
  if(native_entry){
   std::uint32_t sweep=0;
   if(read_u32(base+0xDDDB9C,&sweep)&&sweep==0xD503201Fu)
    return &no_temp_sweep_image_pin::kProfile;
   return &native_step_image_pin::kProfile;
  }
  return &homebrew_image_pin::kProfile;
 }
 return nullptr;
}
std::uint32_t fnv1a32(const std::uint8_t* bytes,std::size_t size){std::uint32_t hash=0x811c9dc5u;for(std::size_t i=0;i<size;++i){hash^=bytes[i];hash*=0x01000193u;}return hash;}
bool read_file_at(FILE* file,std::uint64_t offset,void* out,std::size_t size){return offset<=0x7fffffffull&&!std::fseek(file,static_cast<long>(offset),SEEK_SET)&&std::fread(out,1,size,file)==size;}
// code cave layout: code[code_size] + "CRPATCH1" + schema(u32=1) + crc(u32=fnv(code))
bool cave_matches(const std::uint8_t* bytes,const eta_image_pin::Profile& profile){
 if(profile.cave_code_size+16>profile.cave_size)return false;
 if(fnv1a32(bytes,profile.cave_code_size)!=profile.cave_code_fnv1a32)return false;
 if(std::memcmp(bytes+profile.cave_code_size,profile.cave_magic,8))return false;
 std::uint32_t schema=0,crc=0;std::memcpy(&schema,bytes+profile.cave_code_size+8,4);std::memcpy(&crc,bytes+profile.cave_code_size+12,4);
 return schema==1&&crc==profile.cave_code_fnv1a32;
}
// Restore approved ranges inside one 32 KiB text block to their `before` bytes.
void restore_disk_ranges(std::uint8_t* block,std::uint64_t start,std::uint64_t stop,const eta_image_pin::RangeSpan* spans,std::size_t span_count){
 for(std::size_t s=0;s<span_count;++s)for(std::size_t i=0;i<spans[s].count;++i){const auto& r=spans[s].ranges[i];const auto begin=std::max(start,r.file_offset),finish=std::min(stop,r.file_offset+r.size);if(begin<finish)std::memcpy(block+begin-start,r.before+begin-r.file_offset,static_cast<std::size_t>(finish-begin));}
}
void restore_runtime_ranges(std::uint8_t* block,std::uint64_t start,std::uint64_t stop,const eta_image_pin::RuntimeSpan* spans,std::size_t span_count){
 for(std::size_t s=0;s<span_count;++s)for(std::size_t i=0;i<spans[s].count;++i){const auto& r=spans[s].ranges[i];const auto begin=std::max(start,r.file_offset),finish=std::min(stop,r.file_offset+r.size);if(begin<finish)std::memcpy(block+begin-start,r.before+begin-r.file_offset,static_cast<std::size_t>(finish-begin));}
}
}
bool eta_verify_loaded_image(EtaImageVerification* out){
 if(!out)return false;*out={};EngineImage image{};engine_image(&image);
 if(!image.located){out->reason="engine-image-unavailable";return false;}
 std::snprintf(out->uuid,sizeof(out->uuid),"%s",image.uuid);
 mach_header_64 header{};
 if(!read_bytes(image.base,&header,sizeof(header))||header.magic!=MH_MAGIC_64||header.cputype!=CPU_TYPE_ARM64||header.filetype!=MH_EXECUTE){out->reason="image-identity-mismatch";return false;}
 // Exactly one profile is selected from the image's own load-command geometry.
 // Historical profiles and the explicitly pinned homebrew candidate are exact.
 const eta_image_pin::Profile* profile=select_profile(header,image.base);
 if(profile==nullptr||std::strcmp(image.uuid,eta_image_pin::kUuid)){out->reason="image-identity-mismatch";return false;}
 out->pin_profile=profile->name;
 const bool dagger=profile==&dagger_image_pin::kProfile;
 const bool tower_device=profile==&tower_device_pin::kProfile;
 const bool b04=profile==&b04_image_pin::kProfile;
 const bool joint=profile==&joint_device_pin::kProfile;
 const bool catalyst=profile==&joint_catalyst_pin::kProfile;
 const bool device=b04||joint||catalyst||tower_device||profile==&native_step_device_pin::kProfile;
 if(catalyst)out->catalyst_text_identity=true;
 const bool native_step=dagger||profile==&native_step_image_pin::kProfile||profile==&no_temp_sweep_image_pin::kProfile;
 const bool safe_sweep=profile==&no_temp_sweep_image_pin::kProfile;
 const bool homebrew=native_step||device||profile==&homebrew_image_pin::kProfile;
 for(std::size_t s=0;s<profile->disk_span_count;++s)out->expected_ranges+=profile->disk_spans[s].count;
 for(std::size_t s=0;s<profile->runtime_span_count;++s)out->expected_runtime_ranges+=profile->runtime_spans[s].count;
 // A re-sign rewrites only the declared signature fields: __LINKEDIT
 // vmsize/filesize and LC_CODE_SIGNATURE dataoff/datasize. The normalized
 // whole-image digest checked below zeros exactly these fields, so a profile
 // that pins that digest compares its range table under the same rule.
 const bool signature_fields_owned=b04||joint||catalyst;
 std::uint64_t signature_field_offsets[4]={0};std::size_t signature_field_count=0;
 std::uint64_t loaded_text_start=0;
 bool platform=false,text_section=false,slots_section=false;
 std::uint64_t pos=image.base+sizeof(header),end=pos+header.sizeofcmds;
 for(std::uint32_t i=0;i<header.ncmds;++i){
  load_command cmd{};if(!read_bytes(pos,&cmd,sizeof(cmd))||cmd.cmdsize<sizeof(cmd)||pos+cmd.cmdsize>end){out->reason="load-command-unreadable";return false;}
  if(cmd.cmd==LC_BUILD_VERSION){build_version_command b{};if(!read_bytes(pos,&b,sizeof(b)))return false;platform=(b.platform==6)||(device&&b.platform==2);}
  if(signature_fields_owned&&cmd.cmd==LC_CODE_SIGNATURE&&signature_field_count<4)
   signature_field_offsets[signature_field_count++]=pos-image.base+8;
  if(cmd.cmd==LC_SEGMENT_64){
   segment_command_64 seg{};if(!read_bytes(pos,&seg,sizeof(seg))||sizeof(seg)+std::uint64_t(seg.nsects)*sizeof(section_64)>cmd.cmdsize)return false;
   if(signature_fields_owned&&!std::strncmp(seg.segname,"__LINKEDIT",16)&&signature_field_count+2<=4){
    signature_field_offsets[signature_field_count++]=pos-image.base+32;
    signature_field_offsets[signature_field_count++]=pos-image.base+48;
   }
   const bool text_segment=!std::strncmp(seg.segname,"__TEXT",16),data_segment=!std::strncmp(seg.segname,"__DATA",16);
   for(std::uint32_t j=0;j<seg.nsects;++j){
    section_64 section{};if(!read_bytes(pos+sizeof(seg)+j*sizeof(section),&section,sizeof(section)))return false;
    if(text_segment&&!std::strncmp(section.sectname,"__text",16)){
     text_section=section.offset==profile->text_offset&&section.size==profile->text_size&&section.addr>=seg.vmaddr&&section.size<=seg.vmsize&&section.addr-seg.vmaddr<=seg.vmsize-section.size;
     if(text_section)loaded_text_start=image.base+section.addr-seg.vmaddr;
    }
    if(data_segment&&profile->cave_slots&&!std::strncmp(section.sectname,"__crprobe_slots",16))
     slots_section=section.addr==profile->slot_section_addr&&section.size==profile->slot_section_size&&section.offset==0&&(section.flags&0xffu)==1u&&profile->slot_authority_offset>=section.addr&&profile->slot_authority_offset+8<=section.addr+section.size&&profile->slot_setter_offset==profile->slot_authority_offset+8&&profile->slot_setter_offset+8<=section.addr+section.size;
    if(data_segment&&homebrew&&!std::strncmp(section.sectname,"__crprobe_slots",16))
     slots_section=section.addr==(tower_device?tower_device_pin::kSlotAddress:(device?native_step_device_pin::kSlotAddress:(dagger?dagger_image_pin::kSlotAddress:(safe_sweep?no_temp_sweep_image_pin::kSlotAddress:(native_step?native_step_image_pin::kSlotAddress:homebrew_image_pin::kSlotAddress)))))&&section.size==(tower_device?tower_device_pin::kSlotSize:(device?native_step_device_pin::kSlotSize:(dagger?dagger_image_pin::kSlotSize:(safe_sweep?no_temp_sweep_image_pin::kSlotSize:(native_step?native_step_image_pin::kSlotSize:homebrew_image_pin::kSlotSize)))))&&section.offset==0&&(section.flags&0xffu)==1u;
   }
  }
  pos+=cmd.cmdsize;
 }
 if(!platform||!text_section){out->reason="platform-or-text-layout-mismatch";return false;}
 if((profile->cave_slots||homebrew)&&!slots_section){out->reason="slot-section-mismatch";return false;}
 out->identity=true;
 DiskMachOIdentity whole{};
 const bool patched=profile==&eta_image_pin::kPatchedProfile;
 bool whole_ok=true;
 if(!device){
  const auto& geometry=dagger?dagger_image_pin::kGeometry:safe_sweep?no_temp_sweep_image_pin::kGeometry:(native_step?native_step_image_pin::kGeometry:(homebrew?homebrew_image_pin::kGeometry:(patched?disk_macho_pin::kPatchedGeometry:disk_macho_pin::kStockGeometry)));
  whole_ok=eta_verify_disk_macho_identity(image.path,&whole,geometry);
  out->normalized_disk_image=whole.normalized_hash;out->signature_layout=whole.signature_layout;out->disk_file_bytes=whole.file_bytes;
  std::snprintf(out->raw_disk_sha,sizeof(out->raw_disk_sha),"%s",whole.raw_sha);std::snprintf(out->normalized_disk_sha,sizeof(out->normalized_disk_sha),"%s",whole.normalized_sha);
 }else{
  // Device product: signing rewrites only LINKEDIT/signature bytes, so the
  // whole-image geometry cannot be a stable pin. The pin is the full __text
  // hash plus every approved range on disk and in memory, plus the generated
  // __crprobe_slots section and the platform/load-command geometry.
  out->device_text_identity=true;
 }
 if(!whole_ok){out->reason=whole.reason;return false;}
 FILE* file=std::fopen(image.path,"rb");if(!file){out->reason="image-file-unreadable";return false;}
 std::uint8_t disk[128]={},loaded[128]={},approved[128]={};
 bool ranges_ok=true;
 for(std::size_t s=0;s<profile->disk_span_count&&ranges_ok;++s)for(std::size_t i=0;i<profile->disk_spans[s].count;++i){const auto& r=profile->disk_spans[s].ranges[i];
  std::memcpy(approved,r.after,r.size);
  // Zero exactly the signing-owned fields before comparing; every other byte
  // in the same window must still equal the pin. Profiles without a
  // normalized whole-image digest keep signature_field_count==0 and stay
  // byte-exact.
  auto mask_signature_fields=[&](std::uint8_t* bytes,std::uint64_t base){
   for(std::size_t f=0;f<signature_field_count;++f){const std::uint64_t start=signature_field_offsets[f],finish=start+8;
    if(finish<=base||start>=base+r.size)continue;
    const std::uint64_t begin=std::max(start,base),stop=std::min(finish,base+r.size);
    std::memset(bytes+begin-base,0,static_cast<std::size_t>(stop-begin));
    std::memset(approved+begin-base,0,static_cast<std::size_t>(stop-begin));}};
  bool disk_ok=read_file_at(file,r.file_offset,disk,r.size);
  if(disk_ok){mask_signature_fields(disk,r.file_offset);disk_ok=!std::memcmp(disk,approved,r.size);}
  bool memory_ok=read_bytes(image.base+r.rva,loaded,r.size);
  if(memory_ok){mask_signature_fields(loaded,r.rva);memory_ok=!std::memcmp(loaded,approved,r.size);}
  if(!disk_ok||!memory_ok){out->failed_range=static_cast<int>(out->matched_ranges);out->disk_ranges=disk_ok;out->loaded_ranges=memory_ok;ranges_ok=false;break;}++out->matched_ranges;
 }
 if(!ranges_ok){std::fclose(file);out->reason="approved-byte-range-mismatch";return false;}
 out->disk_ranges=out->loaded_ranges=true;
 // runtime-installed range(s): only the stock profile has them.  On disk they must
 // hold `before`; the loaded page may carry the ASLR absolute jump and is restored
 // to `before` before hashing.  The patched profile has none (disk patch persists).
 {bool runtime_ok=true;
  for(std::size_t s=0;s<profile->runtime_span_count&&runtime_ok;++s)for(std::size_t i=0;i<profile->runtime_spans[s].count;++i){const auto& r=profile->runtime_spans[s].ranges[i];
   const bool disk_ok=read_file_at(file,r.file_offset,disk,r.size)&&!std::memcmp(disk,r.before,r.size);
   if(!disk_ok){out->failed_runtime_range=static_cast<int>(out->matched_runtime_ranges);runtime_ok=false;break;}++out->matched_runtime_ranges;
  }
  if(!runtime_ok){std::fclose(file);out->reason="runtime-range-disk-mismatch";return false;}out->runtime_ranges=true;
 }
 // explicit cave/slot identity for the build-time patched copy: disk code+stamp and
 // the loaded page at the same offset must both match (no dynamic probing).
 if(profile->cave_slots){
  std::uint8_t cave[128]={},loaded_cave[128]={};
  const bool disk_cave=profile->cave_size<=sizeof(cave)&&read_file_at(file,profile->cave_offset,cave,profile->cave_size)&&cave_matches(cave,*profile);
  const bool memory_cave=profile->cave_size<=sizeof(loaded_cave)&&read_bytes(image.base+profile->cave_offset,loaded_cave,profile->cave_size)&&cave_matches(loaded_cave,*profile);
  out->cave_slots=disk_cave&&memory_cave;
  if(!out->cave_slots){std::fclose(file);out->reason="cave-slot-mismatch";return false;}
 }else out->cave_slots=true;
 if(std::fseek(file,static_cast<long>(profile->text_offset),SEEK_SET)){std::fclose(file);out->reason="text-seek-failed";return false;}
 CC_SHA256_CTX raw{},inverse{};CC_SHA256_Init(&raw);CC_SHA256_Init(&inverse);std::uint8_t block[32768]={};
 std::uint64_t done=0;
 while(done<profile->text_size){
  const auto n=static_cast<std::size_t>(std::min<std::uint64_t>(sizeof(block),profile->text_size-done));
  if(std::fread(block,1,n,file)!=n){std::fclose(file);out->reason="text-read-failed";return false;}
  CC_SHA256_Update(&raw,block,static_cast<CC_LONG>(n));
  const auto start=profile->text_offset+done,stop=start+n;
  restore_disk_ranges(block,start,stop,profile->disk_spans,profile->disk_span_count);
  restore_runtime_ranges(block,start,stop,profile->runtime_spans,profile->runtime_span_count);
  CC_SHA256_Update(&inverse,block,static_cast<CC_LONG>(n));done+=n;
 }
 std::fclose(file);
 unsigned char digest[CC_SHA256_DIGEST_LENGTH]={};
 CC_SHA256_Final(digest,&raw);hex_sha(digest,out->text_sha);
 CC_SHA256_Final(digest,&inverse);hex_sha(digest,out->inverse_sha);
 CC_SHA256_CTX loaded_hash{};CC_SHA256_Init(&loaded_hash);done=0;
 while(done<profile->text_size){
  const auto n=static_cast<std::size_t>(std::min<std::uint64_t>(sizeof(block),profile->text_size-done));
  if(!read_loaded_text(loaded_text_start+done,block,n)){out->reason="loaded-text-read-failed";return false;}
  restore_runtime_ranges(block,profile->text_offset+done,profile->text_offset+done+n,profile->runtime_spans,profile->runtime_span_count);
  CC_SHA256_Update(&loaded_hash,block,static_cast<CC_LONG>(n));done+=n;
 }
 CC_SHA256_Final(digest,&loaded_hash);hex_sha(digest,out->loaded_text_sha);
 out->loaded_text_hash=!std::strcmp(out->loaded_text_sha,profile->text_sha);
 out->text_hash=!std::strcmp(out->text_sha,profile->text_sha);
 out->inverse_text_hash=!std::strcmp(out->inverse_sha,profile->original_text_sha);
 // B24: a generated device profile may pin the signature-excluded whole-image
 // SHA-256 (the same definition the shipped runner identity uses). The main
 // executable is re-signed after this profile is written, so a whole-file SHA
 // has no fixed point; this digest omits exactly the signature blob and zeros
 // the fields that encode its size. It covers the Mach-O header, every load
 // command, __TEXT/__DATA/__LINKEDIT content and the slice-local symbol
 // tables, which is the iOS equivalent of Android's whole-libg SHA-256.
 const char* image_identity_sha=nullptr;
 if(profile==&b04_image_pin::kProfile) image_identity_sha=b04_image_pin::kImageIdentitySha;
 else if(profile==&joint_device_pin::kProfile) image_identity_sha=joint_device_pin::kImageIdentitySha;
 else if(profile==&joint_catalyst_pin::kProfile) image_identity_sha=joint_catalyst_pin::kImageIdentitySha;
 if(image_identity_sha!=nullptr){
  out->image_identity_required=true;
  MachOImageDigest image_digest{};
  if(!macho_image_digest(image.path,&image_digest)){out->reason=image_digest.reason;return false;}
  std::snprintf(out->image_identity_sha,sizeof(out->image_identity_sha),"%s",image_digest.normalized_sha256);
  out->image_identity=!std::strcmp(image_digest.normalized_sha256,image_identity_sha);
  if(!out->image_identity){out->reason="image-identity-hash-mismatch";return false;}
 }
 out->reason=out->ok()?((homebrew&&!catalyst)?"homebrew-candidate-byte-evidence-verified":"approved-image-byte-evidence-verified"):"text-hash-mismatch";return out->ok();
}
bool eta_image_verification_json(char* response,std::size_t capacity){
 EtaImageVerification v{};eta_verify_loaded_image(&v);std::size_t used=0;JsonWriter json(response,capacity,used);json.begin_object();json.field("ok",v.ok());json.field("schema","ios-native-image-byte-evidence.v1");json.field("diagnosticOnly",true);json.field("originalPlatformAttestation",false);json.field("aiInputAccepted",false);json.field("reason",v.reason);json.field("pinProfile",v.pin_profile);json.field("identityMatched",v.identity);json.field("uuid",v.uuid);json.field("platform",(v.device_text_identity&&!v.catalyst_text_identity)?"IOS(2)":"MACCATALYST");json.field("deviceTextIdentity",v.device_text_identity);json.field("imageIdentityRequired",v.image_identity_required);json.field("imageIdentitySha256",v.image_identity_sha);json.field("imageIdentityMatched",v.image_identity_required?v.image_identity:false);json.field("wholeImageGeometryChecked",!v.device_text_identity);json.field("normalizedDiskImageMatched",v.normalized_disk_image);json.field("signatureLayoutMatched",v.signature_layout);json.field("diskFileBytes",v.disk_file_bytes);json.field("rawDiskImageSha256",v.raw_disk_sha);json.field("normalizedDiskImageSha256",v.normalized_disk_sha);json.field("diskImageHashScope","entire disk Mach-O prefix before code-signature payload; only LC_CODE_SIGNATURE offset/size and LINKEDIT filesize normalized; signing independently verified, not production attestation");json.field("diskTextSha256",v.text_sha);json.field("loadedTextSha256",v.loaded_text_sha);json.field("loadedFullTextMatched",v.loaded_text_hash);json.field("loadedTextBytes",eta_image_pin::kTextSize);json.field("inverseOriginalTextSha256",v.inverse_sha);json.field("diskRangesMatched",v.disk_ranges);json.field("loadedRangesMatched",v.loaded_ranges);json.field("matchedRanges",v.matched_ranges);json.field("expectedRanges",v.expected_ranges);json.field("failedRange",v.failed_range);json.field("caveSlotsMatched",v.cave_slots);json.field("expectedRuntimeRanges",v.expected_runtime_ranges);json.field("runtimeRangesMatched",v.matched_runtime_ranges);json.field("failedRuntimeRange",v.failed_runtime_range);json.field("hashScope","entire on-disk AND loaded __text plus entry/cave ranges enumerated by expectedRanges, plus runtime-installed authority ranges enumerated by expectedRuntimeRanges (disk==before, loaded restored to before before hashing), plus loaded UUID/platform/layout, plus (patched profile only) the explicit __TEXT cave and __DATA,__crprobe_slots section, plus (when the generated profile pins it) the signature-excluded whole-image SHA-256 from probe_image_digest.h; the signature blob itself is owned by codesign and verified separately");json.end_object();return json.good();
}
}
