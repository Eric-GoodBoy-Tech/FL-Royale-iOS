#pragma once

#include <cstddef>
#include <cstdint>

namespace crprobe {

// Lowercase hex SHA-256 of a byte span. Output is a 65-byte buffer; on failure
// it is set to the empty string and false is returned.
bool sha256_bytes(const void *data, std::size_t size, char out_hex[65]);

// Lowercase hex SHA-256 of a file's bytes, streamed in bounded chunks. Used to
// self-attest the dylib image that is actually running.
bool sha256_file(const char *path, char out_hex[65]);

// Absolute path of the loaded image containing this translation unit, via
// dladdr. Returns false and sets an empty string when the path is unknown.
bool self_image_path(char *out, std::size_t capacity);

// True when value is exactly `length` lowercase hex characters.
bool is_lower_hex(const char *value, std::size_t length);

}  // namespace crprobe
