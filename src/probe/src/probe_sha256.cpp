#include "probe_sha256.h"

#include <CommonCrypto/CommonDigest.h>
#include <dlfcn.h>

#include <cstdio>
#include <cstring>

namespace crprobe {
namespace {

constexpr char kHexDigits[] = "0123456789abcdef";
constexpr std::size_t kReadChunk = 128 * 1024;

void finish_digest(const unsigned char digest[CC_SHA256_DIGEST_LENGTH], char out_hex[65]) {
  for (std::size_t index = 0; index < CC_SHA256_DIGEST_LENGTH; ++index) {
    out_hex[index * 2] = kHexDigits[digest[index] >> 4];
    out_hex[index * 2 + 1] = kHexDigits[digest[index] & 0xF];
  }
  out_hex[64] = '\0';
}

void fail(char out_hex[65]) { out_hex[0] = '\0'; }

}  // namespace

bool is_lower_hex(const char *value, std::size_t length) {
  if (value == nullptr) return false;
  for (std::size_t index = 0; index < length; ++index) {
    const char character = value[index];
    const bool hex = (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f');
    if (!hex) return false;
  }
  return value[length] == '\0';
}

bool sha256_bytes(const void *data, std::size_t size, char out_hex[65]) {
  if (data == nullptr && size != 0) {
    fail(out_hex);
    return false;
  }
  unsigned char digest[CC_SHA256_DIGEST_LENGTH] = {};
  if (CC_SHA256(data, static_cast<CC_LONG>(size), digest) == nullptr) {
    fail(out_hex);
    return false;
  }
  finish_digest(digest, out_hex);
  return true;
}

bool sha256_file(const char *path, char out_hex[65]) {
  if (path == nullptr || *path == '\0') {
    fail(out_hex);
    return false;
  }
  FILE *file = std::fopen(path, "rb");
  if (file == nullptr) {
    fail(out_hex);
    return false;
  }
  CC_SHA256_CTX context;
  CC_SHA256_Init(&context);
  unsigned char buffer[kReadChunk];
  for (;;) {
    const std::size_t read = std::fread(buffer, 1, sizeof(buffer), file);
    if (read > 0) CC_SHA256_Update(&context, buffer, static_cast<CC_LONG>(read));
    if (read < sizeof(buffer)) {
      const bool finished = std::feof(file) != 0 && std::ferror(file) == 0;
      std::fclose(file);
      if (!finished) {
        fail(out_hex);
        return false;
      }
      break;
    }
  }
  unsigned char digest[CC_SHA256_DIGEST_LENGTH] = {};
  CC_SHA256_Final(digest, &context);
  finish_digest(digest, out_hex);
  return true;
}

bool self_image_path(char *out, std::size_t capacity) {
  if (out == nullptr || capacity == 0) return false;
  out[0] = '\0';
  Dl_info info = {};
  if (dladdr(reinterpret_cast<const void *>(&self_image_path), &info) == 0 || info.dli_fname == nullptr) {
    return false;
  }
  const std::size_t length = std::strlen(info.dli_fname);
  if (length + 1 > capacity) return false;
  std::memcpy(out, info.dli_fname, length + 1);
  return true;
}

}  // namespace crprobe
