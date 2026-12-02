#pragma once

#include <cstddef>

namespace crprobe {

// The shipped engine-image identity digest.
//
// The original contract (FL-Royale/baseline/native_runner/probe/
// cold_clone_adapter.inc:210-226) pins three fixed expectations and compares
// them against the live runner identity: the engine module, res/fingerprint.json
// and res/assets.scdb.  On Android the engine module is libg.so, whose bytes are
// never touched after the APK is built.  On iOS the engine is the app's main
// executable and the finished product is re-signed after it is linked: the
// bundle seal rewrites the main image's embedded code signature (the
// CodeDirectory carries the hash of CodeResources as a special slot), so the
// whole-file SHA-256 of the main image changes on every seal that changes a
// sealed resource.  A record that lives inside the sealed bundle and contains
// the main image's whole-file SHA-256 would have to be written after the file
// it describes, and writing it changes that file again; measured on the real
// product, six sign/update iterations produced six different whole-file hashes.
// There is no fixed point.
//
// The equivalent identity excludes exactly the bytes code signing rewrites:
//
//   image_identity_sha256 = SHA-256 over, for every architecture slice in the
//   Mach-O's own slice-table order, the slice's bytes from its start to its
//   end, with
//     - the LC_CODE_SIGNATURE blob [dataoff, dataoff + datasize) omitted from
//       the hash entirely (not zeroed: its length may change with the signing
//       configuration),
//     - the LC_CODE_SIGNATURE command's dataoff and datasize fields hashed as
//       zero,
//     - the __LINKEDIT segment command's vmsize and filesize fields hashed as
//       zero.
//
// A thin Mach-O is one slice covering the whole file; the fat header
// (fat_arch table and inter-slice padding) is not hashed, so a slice-layout
// shift caused only by a signature-size change is not an identity change.
// Everything else is covered, including the Mach-O header, all load commands,
// __TEXT/__DATA/__LINKEDIT content and the slice-local symbol tables; a byte
// change anywhere else changes the digest.
//
// The producer (src/probe/tools/gen_runner_identity.py) and this consumer

// the two implementations agree on signed thin and fat fixtures.  The expected
// value is fixed at product-build time inside the shipped
// firstlight/runner_identity.json, never derived from the admission
// observation it verifies.  Failure is closed: an unparsable image yields no
// digest and the admission stays false.
struct MachOImageDigest {
  char raw_sha256[65];         // whole-file SHA-256 (diagnostic/evidence only)
  char normalized_sha256[65];  // the shipped engine-image identity
  bool ok;
  const char *reason;
};

// Computes both digests of `path`.  `ok` is true only when the Mach-O parsed
// and every signature blob/segment range was inside its slice; on failure
// `reason` names the exact check and both hashes are empty.
bool macho_image_digest(const char *path, MachOImageDigest *out);

}  // namespace crprobe
