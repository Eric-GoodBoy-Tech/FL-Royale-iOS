#pragma once
#include <cstddef>
#include <cstdint>
namespace crprobe {
struct EtaImageVerification {
 bool normalized_disk_image=false,signature_layout=false;
 // Platform-2 device product: the whole main image is re-signed after the
 // profile is pinned. The generated profile may pin the signature-excluded
 // whole-image SHA-256 (probe_image_digest.h); when present it is required in
 // addition to the __text/ranges identity. Older profiles leave it null.
 bool device_text_identity=false;
 // Platform-6 macCatalyst product: same text/ranges/slot identity lane as the
 // platform-2 joint product, but the envelope must report its real platform.
 bool catalyst_text_identity=false;
 bool image_identity=false,image_identity_required=false;
 char image_identity_sha[65]={};
 std::uint64_t disk_file_bytes=0;char raw_disk_sha[65]={},normalized_disk_sha[65]={};
 bool loaded_text_hash=false;
 bool identity=false,text_hash=false,inverse_text_hash=false,loaded_ranges=false,disk_ranges=false,runtime_ranges=false,cave_slots=false;
 std::size_t matched_ranges=0,matched_runtime_ranges=0,expected_ranges=0,expected_runtime_ranges=0;int failed_range=-1,failed_runtime_range=-1;
 char uuid[33]={},text_sha[65]={},inverse_sha[65]={},loaded_text_sha[65]={};
 const char* pin_profile="unverified";
 const char* reason="unverified";
 bool ok()const{return identity&&text_hash&&inverse_text_hash&&loaded_ranges&&disk_ranges&&runtime_ranges&&loaded_text_hash&&(device_text_identity||(normalized_disk_image&&signature_layout))&&cave_slots&&(!image_identity_required||image_identity);}
};
bool eta_verify_loaded_image(EtaImageVerification*);
bool eta_image_verification_json(char*,std::size_t);
}
