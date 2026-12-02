#pragma once

// C19-B: the approved artifact identity is the pair
//   (build_uuid, image_sha256)
// where `build_uuid` is the main image's LC_UUID rendered as 32 lowercase hex
// (read_uuid, probe_engine_bridge.cpp) and `image_sha256` is the whole-file
// SHA-256 of that same engine image (sha256_file, probe_sha256.h).
//
// The expected value is a compiled-in SET of measured pairs, never a single
// constant: the measured artifacts share one LC_UUID while their whole-file
// SHAs differ, and an approved variant with a different LC_UUID is another
// declared pair rather than a rejection.
//
// Measurement gate: only pairs that were actually measured may be seeded. The
// four approved product variants (stock / device / p7-v1 / final patched) were
// NOT measured in the C19 pass and are deliberately absent; adding one needs
// the D-2 measurements first. An empty table is a compile error, so the
// verifier can never pass by having nothing to compare.

#include <cstddef>
#include <cstdio>
#include <cstring>

#include "probe_engine_bridge.h"
#include "probe_eta_image_verify.h"
#include "probe_sha256.h"

namespace crprobe {

struct ProbeApprovedImage {
  const char *build_uuid;
  const char *image_sha256;
  const char *label;
};

struct ProbeImageIdentity {
  char build_uuid[33];
  char image_sha256[65];
  bool valid;
};

// The three measured work/preimage copies from C19 verification.log §2.
// They prove the mechanism; they are not the four approved product variants.
// Do not add a row without recording `shasum -a 256` and the LC_UUID for the
// exact artifact (C19-D2).
// The three measured work/preimage copies from C19 verification.log §2, plus
// the measured B04 B03+B04 device candidate.  They prove the mechanism; they
// are not the four approved product variants.  Do not add a row without
// recording `shasum -a 256` and the LC_UUID for the exact artifact (C19-D2).
static const ProbeApprovedImage kProbeApprovedImages[] = {
    {"106634aaa96e4e05946af30a92b1ef84",
     "efc0701b1d727f1e95136a39b2ade4831aeaae9a97a87e98c14cf3e1d452ccf9",
     "b15ipa-pristine-device"},
    {"106634aaa96e4e05946af30a92b1ef84",
     "1fcdf4a0ef52cd94cbfcd0e8f65974fbd0f149f2022cbb763eca6577826e4553",
     "g15-device-app-copy"},
    {"106634aaa96e4e05946af30a92b1ef84",
     "3df9d74d0dfcbeade51b9527371e1d79f98b7c92ede3cef182a6aead3d016d43",
     "rt-02-work-app"},
    // B04 branch candidate, measured from the actual B03+B04 device build
    // (build/oc/B04/continuation-2).  Same LC_UUID as the stock family; the
    // whole-file SHA is the branch identity.
    {"106634aaa96e4e05946af30a92b1ef84",
     "04337353edee4874618070fafae9976ebd54ac09b8edaba96ef52737571c709b",
     "b04-b03-b04-candidate"},
};
static constexpr std::size_t kProbeApprovedImageCount =
    sizeof(kProbeApprovedImages) / sizeof(kProbeApprovedImages[0]);
static_assert(kProbeApprovedImageCount >= 1,
              "C19-B: the approved image table must not be empty (fail closed)");

namespace probe_image_identity_detail {

// Local lowercase-hex check so this header stays usable from a host test that
// does not link probe_sha256.cpp. Length is the exact number of hex digits.
inline bool is_hex(const char *value, std::size_t length) {
  if (value == nullptr) return false;
  for (std::size_t index = 0; index < length; ++index) {
    const char character = value[index];
    const bool digit = character >= '0' && character <= '9';
    const bool lower = character >= 'a' && character <= 'f';
    if (!digit && !lower) return false;
  }
  return value[length] == '\0';
}

}  // namespace probe_image_identity_detail

// Reads the identity the probe already holds. The SHA half reuses the
// EngineIdentity cache when it is populated (the same value /attest reports);
// otherwise it hashes the same image path. The UUID half is EngineImage.uuid.
inline bool probe_image_identity(ProbeImageIdentity *out) {
  if (out == nullptr) return false;
  *out = ProbeImageIdentity{};
  EngineImage image{};
  engine_image(&image);
  if (!image.located || image.uuid[0] == '\0' || image.path[0] == '\0') return false;
  std::snprintf(out->build_uuid, sizeof(out->build_uuid), "%s", image.uuid);

  EngineIdentity identity{};
  engine_identity(&identity);
  if (identity.libg_sha256[0] != '\0') {
    std::snprintf(out->image_sha256, sizeof(out->image_sha256), "%s", identity.libg_sha256);
  } else if (!sha256_file(image.path, out->image_sha256)) {
    return false;
  }
  out->valid = true;
  return true;
}

// True only when the exact pair is in the compiled-in measured set. `label`
// (optional) receives the matching row's label.
inline bool probe_image_identity_is_approved(const ProbeImageIdentity &identity, const char **label) {
  if (label != nullptr) *label = nullptr;
  if (!identity.valid) return false;
  if (!probe_image_identity_detail::is_hex(identity.build_uuid, 32) ||
      !probe_image_identity_detail::is_hex(identity.image_sha256, 64)) {
    return false;
  }
  for (std::size_t index = 0; index < kProbeApprovedImageCount; ++index) {
    const ProbeApprovedImage &approved = kProbeApprovedImages[index];
    if (std::strcmp(approved.build_uuid, identity.build_uuid) == 0 &&
        std::strcmp(approved.image_sha256, identity.image_sha256) == 0) {
      if (label != nullptr) *label = approved.label;
      return true;
    }
  }
  return false;
}

// The B04 branch candidate and the joint B03+B04+B06 product are built and
// re-signed after their profile is pinned, so the whole-file SHA changes with
// the signature/load-command wrapper while __text and the range/cave profile
// stay exact.  The equivalent identity is the already verified profile:
// geometry + CRB04CAR stamp selects the carrier profile, and
// eta_verify_loaded_image() checks text, inverse text, ranges, runtime ranges
// and cave slots against the actual loaded bytes.  This is not a weaker
// UUID-only gate: a byte change in any profiled range fails closed.
//
// `profiled_name` (optional) receives the verified carrier profile name so
// per-pair byte tables can select their contract by the exact profile instead
// of a stale whole-file SHA.
inline bool probe_image_identity_is_carrier_profile_name(const char *name) {
  return name != nullptr &&
         (std::strcmp(name, "b04-native-carrier") == 0 ||
          std::strcmp(name, "joint-b03-b04-b06-001") == 0 ||
          std::strcmp(name, "joint-catalyst-b03-b04-b06-001") == 0);
}

inline bool probe_image_identity_is_approved_or_b04_profile(const ProbeImageIdentity &identity,
                                                            const char **label,
                                                            const char **profiled_name = nullptr) {
  if (profiled_name != nullptr) *profiled_name = nullptr;
  const char *approved_label = nullptr;
  if (probe_image_identity_is_approved(identity, &approved_label)) {
    if (label != nullptr) *label = approved_label;
    // The exact measured B04 branch candidate keeps the same B04 entry+4
    // contract as the profile lanes; its whole-file SHA is a legitimate
    // measured pair, and the verifier still compares the real entry bytes.
    if (approved_label != nullptr &&
        std::strcmp(approved_label, "b04-b03-b04-candidate") == 0 && profiled_name != nullptr) {
      *profiled_name = "b04-native-carrier";
    }
    return true;
  }
  EtaImageVerification verification{};
  if (!eta_verify_loaded_image(&verification)) return false;
  if (verification.pin_profile == nullptr ||
      !probe_image_identity_is_carrier_profile_name(verification.pin_profile)) {
    return false;
  }
  if (!verification.ok()) return false;
  if (profiled_name != nullptr) *profiled_name = verification.pin_profile;
  if (label != nullptr) *label = "b04-profile-identity";
  return true;
}

}  // namespace crprobe
