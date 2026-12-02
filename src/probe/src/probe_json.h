// Based on FirstLight CR and FL Royale (Apache-2.0).
// Modified for the FL Royale iOS port and source distribution.

#pragma once

// Bounded JSON writer for the crprobe-ios control protocol.
//
// This keeps the construction habits of the Android probe's probe_json.h
// (one bounded destination buffer, sticky failure, explicit field order,
// ASCII escaping for `"` `\` and C0 controls) without any of its Android
// dependencies. Raw fragments retain the caller's explicit precision.

#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <type_traits>

namespace crprobe {

class JsonWriter {
 public:
  struct NamedInt {
    const char *name;
    std::int32_t value;
  };
  JsonWriter(char *buffer, std::size_t capacity, std::size_t &offset)
      : buffer_(buffer), capacity_(capacity), offset_(&offset) {}
  // Android probe_json.h:22-23: encoders receive the offset as a pointer.
  JsonWriter(char *buffer, std::size_t capacity, std::size_t *offset)
      : buffer_(buffer), capacity_(capacity), offset_(offset) {}

  bool good() const { return good_; }

  explicit operator bool() const { return good_; }

  // Direct-span writers (the players array is produced by the bridge into the
  // same destination, mirroring the Android json.write into the outer buffer).
  std::size_t used() const { return offset_ != nullptr ? *offset_ : 0; }
  std::size_t capacity() const { return capacity_; }
  char *data() { return buffer_; }
  bool advance(std::size_t count) {
    if (!good_ || !buffer_ || !offset_ || count >= capacity_ - *offset_) return good_ = false;
    *offset_ += count;
    buffer_[*offset_] = '\0';
    return true;
  }

  bool append(const char *format, ...) __attribute__((format(printf, 2, 3))) {
    if (!good_ || !buffer_ || !offset_ || !format || *offset_ >= capacity_) {
      return good_ = false;
    }
    va_list arguments;
    va_start(arguments, format);
    const int written = std::vsnprintf(buffer_ + *offset_, capacity_ - *offset_, format, arguments);
    va_end(arguments);
    if (written < 0 || static_cast<std::size_t>(written) >= capacity_ - *offset_) {
      return good_ = false;
    }
    *offset_ += static_cast<std::size_t>(written);
    return true;
  }

  bool begin_object() { return bytes("{", 1); }
  bool begin_object(const char *name) { return key(name) && begin_object(); }
  bool begin_array() { return bytes("[", 1); }
  bool begin_array(const char *name) { return key(name) && begin_array(); }
  // Objects/arrays as *elements* of an enclosing array need the separator that
  // a bare begin_object()/begin_array() does not emit.
  bool element_object() { return separator() && begin_object(); }
  bool element_array() { return separator() && begin_array(); }
  // Android probe_json.h:45: object as the next element of an array/object.
  bool object_element() { return separator() && begin_object(); }
  bool end_object() { return bytes("}", 1); }
  bool end_array() { return bytes("]", 1); }
  bool raw(const char *name, const char *encoded) { return key(name) && append("%s", encoded); }
  bool element(const char *value) { return separator() && string(value); }
  bool element(char *value) { return separator() && string(value); }
  template <typename T> bool element(T value) { return separator() && scalar(value); }
  bool field(const char *name, const char *value) { return key(name) && scalar(value); }
  bool field(const char *name, char *value) { return key(name) && string(value); }
  bool field(const char *name, std::nullptr_t) { return key(name) && bytes("null", 4); }
  // Explicit precision for the only float in the observe contract (elixir).
  bool field_double(const char *name, double value) { return key(name) && append("%.10g", value); }
  // Android build_observation_json prints elixir with "%.4f".
  bool field_fixed4(const char *name, double value) { return key(name) && append("%.4f", value); }
  // Android append_native_entity_resource_json (cr_replay_probe.cpp:4544) writes
  // the extra-spawn ratio with "%.9g", not the elixir precision.
  bool field_double9(const char *name, double value) { return key(name) && append("%.9g", value); }

  template <typename T> bool field(const char *name, T value) { return key(name) && scalar(value); }

  template <typename T> bool nullable(const char *name, T value, bool valid) {
    return key(name) && (valid ? scalar(value) : append("null"));
  }

  bool nullable_ints(std::initializer_list<NamedInt> fields, std::int32_t unset) {
    for (const auto &field : fields) {
      if (!nullable(field.name, field.value, field.value != unset)) return false;
    }
    return good();
  }

  // Existing record encoders share the same bounded destination and offset.
  template <typename Encoder, typename... Args> bool write(Encoder encoder, const Args &...args) {
    return good_ = good_ && encoder(buffer_, capacity_, offset_, args...);
  }

  template <typename Encoder, typename... Args>
  bool optional(const char *name, bool valid, Encoder encoder, const Args &...args) {
    return key(name) && (valid ? write(encoder, args...) : append("null"));
  }

  template <typename Encoder, typename... Args>
  bool record(const char *name, Encoder encoder, const Args &...args) {
    return key(name) && write(encoder, args...);
  }

  // Strings crossing this writer are escaped for `"`, `\` and every C0 control
  // byte; they are not UTF-8 validated (the server only echoes protocol tokens
  // and its own compile-time identifiers).
  bool string(const char *value) {
    if (!value) return bytes("null", 4);
    if (!bytes("\"", 1)) return false;
    const char *span = value;
    for (const unsigned char *cursor = reinterpret_cast<const unsigned char *>(value); *cursor; ++cursor) {
      if (*cursor == '"' || *cursor == '\\' || *cursor < 0x20) {
        const char *current = reinterpret_cast<const char *>(cursor);
        if (!bytes(span, static_cast<std::size_t>(current - span))) return false;
        if (*cursor < 0x20) {
          if (!append("\\u%04x", static_cast<unsigned>(*cursor))) return false;
        } else {
          const char escaped[] = {'\\', static_cast<char>(*cursor)};
          if (!bytes(escaped, sizeof(escaped))) return false;
        }
        span = current + 1;
      }
    }
    return bytes(span, std::strlen(span)) && bytes("\"", 1);
  }

 private:
  bool bytes(const char *value, std::size_t size) {
    if (!good_ || !buffer_ || !offset_ || *offset_ >= capacity_ || size >= capacity_ - *offset_) {
      return good_ = false;
    }
    std::memcpy(buffer_ + *offset_, value, size);
    *offset_ += size;
    buffer_[*offset_] = '\0';
    return true;
  }
  bool separator() {
    if (!good_ || !buffer_ || !offset_) return good_ = false;
    const char previous = *offset_ ? buffer_[*offset_ - 1] : '\0';
    return previous == '{' || previous == '[' || previous == ',' || previous == '\0' || bytes(",", 1);
  }
  bool key(const char *name) { return separator() && string(name) && bytes(":", 1); }
  bool scalar(bool value) { return append("%s", value ? "true" : "false"); }
  bool scalar(const char *value) { return string(value); }
  // iOS-only disambiguation: a char* argument would otherwise select the
  // integral template below and trip its static_assert.
  bool scalar(char *value) { return string(value); }
  template <typename T> bool scalar(T value) {
    static_assert(std::is_integral<T>::value, "explicit precision required for floats");
    if constexpr (std::is_signed<T>::value) {
      return append("%lld", static_cast<long long>(value));
    } else {
      return append("%llu", static_cast<unsigned long long>(value));
    }
  }

  char *buffer_;
  std::size_t capacity_;
  std::size_t *offset_;
  bool good_ = true;
};

}  // namespace crprobe
