#include "probe_image_digest.h"

#include <CommonCrypto/CommonDigest.h>
#include <mach-o/loader.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace crprobe {
namespace {

constexpr std::uint64_t kMaxFileBytes = 1ull << 32;  // 4 GiB guard
constexpr std::uint32_t kMaxCommandBytes = 1u << 20;
constexpr std::uint32_t kMaxFatArch = 64;
constexpr std::size_t kChunkBytes = 1u << 20;

constexpr std::uint32_t kFatMagic = 0xcafebabe;
constexpr std::uint32_t kFatMagic64 = 0xcafebabf;
constexpr std::uint32_t kMachMagic64 = 0xfeedfacf;

struct Slice {
  std::uint64_t offset;
  std::uint64_t size;
};

// A byte range inside one slice: `zero` ranges are hashed as zeros, the rest
// (the code-signature blob) are omitted from the hash.
struct Special {
  std::uint64_t offset;
  std::uint64_t size;
  bool zero;
};

bool read_at(std::FILE *file, std::uint64_t offset, void *out, std::size_t size) {
  if (size == 0) return true;
  if (::fseeko(file, static_cast<off_t>(offset), SEEK_SET) != 0) return false;
  return std::fread(out, 1, size, file) == size;
}

std::uint32_t be32(const unsigned char *bytes) {
  return (static_cast<std::uint32_t>(bytes[0]) << 24) | (static_cast<std::uint32_t>(bytes[1]) << 16) |
         (static_cast<std::uint32_t>(bytes[2]) << 8) | static_cast<std::uint32_t>(bytes[3]);
}

std::uint32_t le32(const unsigned char *bytes) {
  return static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8) |
         (static_cast<std::uint32_t>(bytes[2]) << 16) | (static_cast<std::uint32_t>(bytes[3]) << 24);
}


void hex_digest(const unsigned char digest[CC_SHA256_DIGEST_LENGTH], char out[65]) {
  for (int index = 0; index < CC_SHA256_DIGEST_LENGTH; ++index) {
    std::snprintf(out + index * 2, 3, "%02x", digest[index]);
  }
  out[64] = '\0';
}

bool hash_copy(std::FILE *file, std::uint64_t offset, std::uint64_t size, CC_SHA256_CTX *context,
               std::vector<unsigned char> *chunk) {
  while (size > 0) {
    const std::size_t count = static_cast<std::size_t>(std::min<std::uint64_t>(size, chunk->size()));
    if (!read_at(file, offset, chunk->data(), count)) return false;
    CC_SHA256_Update(context, chunk->data(), static_cast<CC_LONG>(count));
    offset += count;
    size -= count;
  }
  return true;
}

void hash_zeros(std::uint64_t size, CC_SHA256_CTX *context) {
  static const unsigned char zeros[4096] = {};
  while (size > 0) {
    const std::size_t count = static_cast<std::size_t>(std::min<std::uint64_t>(size, sizeof(zeros)));
    CC_SHA256_Update(context, zeros, static_cast<CC_LONG>(count));
    size -= count;
  }
}

// Reads the fat_arch table (or the single thin slice) and returns the slices in
// table order.  The whole table is read as one bounded buffer.
bool parse_slices(std::FILE *file, std::uint64_t file_size, const char **reason,
                  std::vector<Slice> *slices) {
  unsigned char head[8] = {};
  if (!read_at(file, 0, head, sizeof(head))) {
    *reason = "image-header-unreadable";
    return false;
  }
  const std::uint32_t magic = be32(head);
  if (magic != kFatMagic && magic != kFatMagic64) {
    if (file_size < sizeof(struct mach_header_64)) {
      *reason = "image-too-small";
      return false;
    }
    unsigned char header[sizeof(struct mach_header_64)] = {};
    if (!read_at(file, 0, header, sizeof(header))) {
      *reason = "image-header-unreadable";
      return false;
    }
    if (le32(header) != kMachMagic64) {
      *reason = "not-a-64-bit-macho";
      return false;
    }
    slices->push_back(Slice{0, file_size});
    return true;
  }
  const std::uint32_t count = be32(head + 4);
  if (count == 0 || count > kMaxFatArch) {
    *reason = "fat-arch-count-invalid";
    return false;
  }
  const std::uint32_t entry_size = magic == kFatMagic ? 20u : 32u;
  const std::uint64_t table_bytes = 8ull + static_cast<std::uint64_t>(count) * entry_size;
  if (table_bytes > file_size || table_bytes > (1u << 16)) {
    *reason = "fat-header-truncated";
    return false;
  }
  std::vector<unsigned char> table(static_cast<std::size_t>(table_bytes));
  if (!read_at(file, 0, table.data(), table.size())) {
    *reason = "fat-header-unreadable";
    return false;
  }
  for (std::uint32_t index = 0; index < count; ++index) {
    const unsigned char *entry = table.data() + 8 + static_cast<std::size_t>(index) * entry_size;
    const std::uint64_t offset = be32(entry + 8);
    const std::uint64_t size = be32(entry + 12);
    if (size < sizeof(struct mach_header_64) || offset > file_size || size > file_size - offset) {
      *reason = "fat-slice-out-of-range";
      return false;
    }
    slices->push_back(Slice{offset, size});
  }
  return true;
}

// Reads one slice's load commands and records the signature blob (omitted) and
// the size fields that encode the signature length (hashed as zeros).
bool parse_slice(std::FILE *file, const Slice &slice, const char **reason,
                 std::vector<Special> *specials) {
  unsigned char header[sizeof(struct mach_header_64)] = {};
  if (!read_at(file, slice.offset, header, sizeof(header))) {
    *reason = "slice-header-unreadable";
    return false;
  }
  if (le32(header) != kMachMagic64) {
    *reason = "slice-not-a-64-bit-macho";
    return false;
  }
  const std::uint32_t ncmds = le32(header + 16);
  const std::uint32_t sizeofcmds = le32(header + 20);
  if (sizeofcmds > kMaxCommandBytes || sizeofcmds > slice.size - sizeof(header)) {
    *reason = "load-commands-out-of-range";
    return false;
  }
  std::vector<unsigned char> commands(sizeofcmds);
  if (sizeofcmds > 0 && !read_at(file, slice.offset + sizeof(header), commands.data(), sizeofcmds)) {
    *reason = "load-commands-unreadable";
    return false;
  }
  bool have_signature = false;
  bool have_linkedit = false;
  std::uint32_t cursor = 0;
  for (std::uint32_t index = 0; index < ncmds; ++index) {
    if (cursor > sizeofcmds || sizeofcmds - cursor < 8) {
      *reason = "load-command-truncated";
      return false;
    }
    const std::uint32_t command = le32(commands.data() + cursor);
    const std::uint32_t size = le32(commands.data() + cursor + 4);
    if (size < 8 || size > sizeofcmds - cursor) {
      *reason = "load-command-size-invalid";
      return false;
    }
    const std::uint64_t absolute = slice.offset + sizeof(header) + cursor;
    if (command == LC_CODE_SIGNATURE) {
      if (have_signature || size < sizeof(struct linkedit_data_command)) {
        *reason = "code-signature-command-invalid";
        return false;
      }
      have_signature = true;
      const std::uint32_t dataoff = le32(commands.data() + cursor + 8);
      const std::uint32_t datasize = le32(commands.data() + cursor + 12);
      if (dataoff > slice.size || datasize > slice.size - dataoff) {
        *reason = "code-signature-blob-out-of-range";
        return false;
      }
      if (datasize > 0) specials->push_back(Special{slice.offset + dataoff, datasize, false});
      specials->push_back(Special{absolute + 8, 8, true});
    } else if (command == LC_SEGMENT_64) {
      if (size < sizeof(struct segment_command_64)) {
        *reason = "segment-command-invalid";
        return false;
      }
      if (std::strncmp(reinterpret_cast<const char *>(commands.data() + cursor + 8), "__LINKEDIT",
                      10) == 0) {
        if (have_linkedit) {
          *reason = "duplicate-linkedit-segment";
          return false;
        }
        have_linkedit = true;
        specials->push_back(Special{absolute + 32, 8, true});  // vmsize
        specials->push_back(Special{absolute + 48, 8, true});  // filesize
      }
    }
    cursor += size;
  }
  return true;
}

bool hash_slice(std::FILE *file, const Slice &slice, const std::vector<Special> &specials,
                CC_SHA256_CTX *context, std::vector<unsigned char> *chunk, const char **reason) {
  std::uint64_t cursor = slice.offset;
  const std::uint64_t end = slice.offset + slice.size;
  for (const Special &special : specials) {
    if (special.offset < slice.offset || special.offset > end || special.size > end - special.offset) {
      *reason = "special-range-outside-slice";
      return false;
    }
    if (special.offset < cursor) {
      *reason = "special-ranges-overlap";
      return false;
    }
    if (!hash_copy(file, cursor, special.offset - cursor, context, chunk)) {
      *reason = "image-read-failed";
      return false;
    }
    if (special.zero) hash_zeros(special.size, context);
    cursor = special.offset + special.size;
  }
  if (!hash_copy(file, cursor, end - cursor, context, chunk)) {
    *reason = "image-read-failed";
    return false;
  }
  return true;
}

}  // namespace

bool macho_image_digest(const char *path, MachOImageDigest *out) {
  if (out == nullptr) return false;
  *out = MachOImageDigest{};
  out->reason = "not-checked";
  if (path == nullptr || path[0] == '\0') {
    out->reason = "image-path-empty";
    return false;
  }
  std::FILE *file = std::fopen(path, "rb");
  if (file == nullptr) {
    out->reason = "image-open-failed";
    return false;
  }
  if (::fseeko(file, 0, SEEK_END) != 0) {
    std::fclose(file);
    out->reason = "image-size-unavailable";
    return false;
  }
  const off_t end = ::ftello(file);
  if (end <= 0 || static_cast<std::uint64_t>(end) > kMaxFileBytes) {
    std::fclose(file);
    out->reason = end == 0 ? "image-empty" : "image-too-large";
    return false;
  }
  const std::uint64_t file_size = static_cast<std::uint64_t>(end);

  std::vector<Slice> slices;
  const char *reason = "ok";
  if (!parse_slices(file, file_size, &reason, &slices)) {
    std::fclose(file);
    out->reason = reason;
    return false;
  }
  std::vector<Special> specials;
  for (const Slice &slice : slices) {
    if (!parse_slice(file, slice, &reason, &specials)) {
      std::fclose(file);
      out->reason = reason;
      return false;
    }
  }
  std::sort(specials.begin(), specials.end(), [](const Special &left, const Special &right) {
    return left.offset < right.offset || (left.offset == right.offset && left.size < right.size);
  });

  std::vector<unsigned char> chunk(kChunkBytes);
  CC_SHA256_CTX raw{};
  CC_SHA256_Init(&raw);
  if (!hash_copy(file, 0, file_size, &raw, &chunk)) {
    std::fclose(file);
    out->reason = "image-read-failed";
    return false;
  }
  unsigned char raw_digest[CC_SHA256_DIGEST_LENGTH] = {};
  CC_SHA256_Final(raw_digest, &raw);
  hex_digest(raw_digest, out->raw_sha256);

  CC_SHA256_CTX normalized{};
  CC_SHA256_Init(&normalized);
  std::size_t index = 0;
  for (const Slice &slice : slices) {
    const std::uint64_t end_of_slice = slice.offset + slice.size;
    std::vector<Special> inside;
    while (index < specials.size() && specials[index].offset < end_of_slice) {
      inside.push_back(specials[index]);
      ++index;
    }
    if (!hash_slice(file, slice, inside, &normalized, &chunk, &reason)) {
      std::fclose(file);
      out->reason = reason;
      return false;
    }
  }
  unsigned char normalized_digest[CC_SHA256_DIGEST_LENGTH] = {};
  CC_SHA256_Final(normalized_digest, &normalized);
  hex_digest(normalized_digest, out->normalized_sha256);
  std::fclose(file);
  out->ok = true;
  out->reason = "ok";
  return true;
}

}  // namespace crprobe
