#pragma once

// Shared 3-word state envelope for the engine persistence bodies
// (local_deck_storage.inc:6-58 / local_cosmetics.inc:36-83) and the probe text
// model. Kept header-only so the real helper can be exercised by the offline
// body regression without linking the whole local-state TU.
//
// Original contract:
//   {magic, size, FNV-1a64(payload)} + payload + EOF check on read;
//   write-on-change; temp file + fsync + rename on commit.
// The temp file is the final name with the `.bin` suffix replaced by `.tmp`
// (local_deck_storage.inc:46 `firstlight-decks-v1.tmp`,
//  local_cosmetics.inc:75 `firstlight-cosmetics-v1.tmp`). A failed write leaves
// that exact temp name behind, like the original (no unlink on failure).

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include <unistd.h>

namespace crprobe {
namespace localstate {

inline std::uint64_t state_envelope_digest(const std::uint8_t *data, std::size_t size) {
  std::uint64_t value = 1469598103934665603ull;
  for (std::size_t index = 0; index < size; ++index) {
    value ^= data[index];
    value *= 1099511628211ull;
  }
  return value;
}

inline std::string state_envelope_temporary_path(const std::string &path) {
  constexpr const char *kBin = ".bin";
  constexpr std::size_t kBinLength = 4;
  if (path.size() >= kBinLength &&
      path.compare(path.size() - kBinLength, kBinLength, kBin) == 0) {
    return path.substr(0, path.size() - kBinLength) + ".tmp";
  }
  return path + ".tmp";
}

inline bool state_envelope_read(const std::string &path, std::uint64_t magic,
                                std::uint64_t minimum, std::uint64_t maximum,
                                std::string *payload, std::uint64_t *digest,
                                std::string *error) {
  std::FILE *file = std::fopen(path.c_str(), "rb");
  if (file == nullptr) {
    *error = "open-failed";
    return false;
  }
  std::uint64_t header[3] = {};
  if (std::fread(header, 1, sizeof(header), file) != sizeof(header) || header[0] != magic ||
      header[1] < minimum || header[1] > maximum) {
    std::fclose(file);
    *error = "invalid-header";
    return false;
  }
  std::vector<std::uint8_t> data(static_cast<std::size_t>(header[1]));
  const bool valid = std::fread(data.data(), 1, data.size(), file) == data.size() &&
                     std::fgetc(file) == EOF &&
                     state_envelope_digest(data.data(), data.size()) == header[2];
  std::fclose(file);
  if (!valid) {
    *error = "invalid-checksum";
    return false;
  }
  payload->assign(reinterpret_cast<const char *>(data.data()), data.size());
  if (digest != nullptr) *digest = header[2];
  return true;
}

inline bool state_envelope_write(const std::string &path, std::uint64_t magic,
                                 const std::string &payload, std::uint64_t *digest_io,
                                 bool *changed, std::string *error) {
  const auto *bytes = reinterpret_cast<const std::uint8_t *>(payload.data());
  const std::uint64_t digest = state_envelope_digest(bytes, payload.size());
  if (digest == *digest_io) {
    *changed = false;
    return true;
  }
  const std::string temporary = state_envelope_temporary_path(path);
  std::FILE *file = std::fopen(temporary.c_str(), "wb");
  const std::uint64_t header[3] = {magic, static_cast<std::uint64_t>(payload.size()), digest};
  bool ok = file != nullptr && std::fwrite(header, 1, sizeof(header), file) == sizeof(header) &&
            std::fwrite(bytes, 1, payload.size(), file) == payload.size() && std::fflush(file) == 0 &&
            fsync(fileno(file)) == 0;
  if (file != nullptr) ok = std::fclose(file) == 0 && ok;
  if (ok) ok = std::rename(temporary.c_str(), path.c_str()) == 0;
  if (!ok) {
    *error = "write-failed";
    return false;
  }
  *digest_io = digest;
  *changed = true;
  return true;
}

}  // namespace localstate
}  // namespace crprobe
