#include "probe_log.h"

#include <os/log.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>

namespace crprobe {
namespace {

constexpr std::size_t kLineBytes = 2048;

pthread_mutex_t g_log_mutex = PTHREAD_MUTEX_INITIALIZER;
os_log_t g_os_log = nullptr;

os_log_t channel() {
  pthread_mutex_lock(&g_log_mutex);
  if (g_os_log == nullptr) {
    g_os_log = os_log_create("firstlight.probe", "probe");
  }
  os_log_t result = g_os_log;
  pthread_mutex_unlock(&g_log_mutex);
  return result;
}

}  // namespace

void log_line(const char *level, const char *format, ...) {
  char message[kLineBytes] = {};
  va_list arguments;
  va_start(arguments, format);
  const int written = std::vsnprintf(message, sizeof(message), format, arguments);
  va_end(arguments);
  if (written < 0) return;
  message[sizeof(message) - 1] = '\0';

  // os_log is the Darwin-native channel. Info-level os_log entries live only
  // in memory, so this uses the default (persisted) type for info lines and
  // os_log_error for failures; `log show --predicate 'subsystem ==
  // "firstlight.probe"'` can then verify emission. The raw
  // verification run additionally mirrors every line to stderr and, when
  // CRPROBE_IOS_LOG_FILE is set, to that file.
  if (std::strcmp(level, "error") == 0) {
    os_log_error(channel(), "[crprobe-ios] %{public}s", message);
  } else {
    os_log(channel(), "[crprobe-ios] %{public}s", message);
  }
  std::fprintf(stderr, "[crprobe-ios] %s\n", message);

  const char *path = std::getenv("CRPROBE_IOS_LOG_FILE");
  if (path == nullptr || *path == '\0') return;
  pthread_mutex_lock(&g_log_mutex);
  if (FILE *file = std::fopen(path, "a")) {
    std::fprintf(file, "[crprobe-ios] %s\n", message);
    std::fclose(file);
  }
  pthread_mutex_unlock(&g_log_mutex);
}

}  // namespace crprobe
