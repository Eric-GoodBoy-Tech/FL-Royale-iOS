#ifndef CRPROBE_EFFECT_NAME_READER_H
#define CRPROBE_EFFECT_NAME_READER_H
#include <cstddef>
#include <cstdint>
#include <cstring>
namespace crprobe {
using ReadEffectBytes = bool (*)(std::uint64_t, void *, std::size_t);
// Original FL-Royale cr_replay_probe.cpp2405-2451, unchanged algorithm.
inline bool effect_name_valid_utf8_bytes(const char *text, std::size_t size) {
  if (text == nullptr) {
    return false;
  }
  const auto *bytes = reinterpret_cast<const std::uint8_t *>(text);
  std::size_t index = 0;
  while (index < size) {
    const std::uint8_t lead = bytes[index];
    if (lead <= 0x7f) {
      ++index;
      continue;
    }
    if (lead >= 0xc2 && lead <= 0xdf) {
      if (index + 1 >= size || (bytes[index + 1] & 0xc0) != 0x80) {
        return false;
      }
      index += 2;
      continue;
    }
    if (lead >= 0xe0 && lead <= 0xef) {
      if (index + 2 >= size || (bytes[index + 2] & 0xc0) != 0x80) {
        return false;
      }
      const std::uint8_t second = bytes[index + 1];
      if ((lead == 0xe0 && (second < 0xa0 || second > 0xbf)) || (lead == 0xed && (second < 0x80 || second > 0x9f)) ||
          (lead != 0xe0 && lead != 0xed && (second & 0xc0) != 0x80)) {
        return false;
      }
      index += 3;
      continue;
    }
    if (lead >= 0xf0 && lead <= 0xf4) {
      if (index + 3 >= size || (bytes[index + 2] & 0xc0) != 0x80 || (bytes[index + 3] & 0xc0) != 0x80) {
        return false;
      }
      const std::uint8_t second = bytes[index + 1];
      if ((lead == 0xf0 && (second < 0x90 || second > 0xbf)) || (lead == 0xf4 && (second < 0x80 || second > 0x8f)) ||
          (lead != 0xf0 && lead != 0xf4 && (second & 0xc0) != 0x80)) {
        return false;
      }
      index += 4;
      continue;
    }
    return false;
  }
  return true;
}
// Original LibgString1558-1565 and bounded reader2492-2517.
inline bool read_bounded_effect_name_utf8(std::uint64_t address, ReadEffectBytes read,
                                        char *out, std::size_t capacity,
                                        std::int32_t *length_out) {
  if (address == 0 || read == nullptr || out == nullptr || capacity < 2 || length_out == nullptr) return false;
  unsigned char object[16] = {};
  if (!read(address, object, sizeof(object))) return false;
  std::int32_t byte_length = 0;
  std::memcpy(&byte_length, object + 4, sizeof(byte_length));
  if (byte_length <= 0 || byte_length > 128 || static_cast<std::size_t>(byte_length) >= capacity) return false;
  char bytes[128] = {};
  if (byte_length < 8) {
    std::memcpy(bytes, object + 8, static_cast<std::size_t>(byte_length));
  } else {
    std::uint64_t data = 0;
    std::memcpy(&data, object + 8, sizeof(data));
    if (!read(data, bytes, static_cast<std::size_t>(byte_length))) return false;
  }
  const std::size_t size = static_cast<std::size_t>(byte_length);
  if (!effect_name_valid_utf8_bytes(bytes, size)) return false;
  std::memcpy(out, bytes, size);
  out[size] = '\0';
  *length_out = byte_length;
  return true;
}
}
#endif
