#include "probe_stage.h"

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <sys/ucontext.h>
#endif

#include <cstdio>
#include <cstdlib>

namespace crprobe {
namespace {

constexpr std::size_t kPathCapacity = 512;
constexpr int kGuardedSignals[] = {SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE};
constexpr std::size_t kGuardedSignalCount = sizeof(kGuardedSignals) / sizeof(kGuardedSignals[0]);

int g_fd = -1;
int g_signal_fd = -1;
bool g_open_attempted = false;
char g_path[kPathCapacity] = {};
char g_signal_path[kPathCapacity] = {};
pthread_once_t g_signal_once = PTHREAD_ONCE_INIT;
struct sigaction g_previous[kGuardedSignalCount];
bool g_installed[kGuardedSignalCount] = {};

void copy_text(char *out, std::size_t capacity, const char *text) {
  if (capacity == 0) return;
  std::snprintf(out, capacity, "%s", text != nullptr ? text : "");
}

const char *env_text(const char *name) {
  const char *value = std::getenv(name);
  return (value != nullptr && *value != '\0') ? value : nullptr;
}

std::uint64_t mono_ms() {
  struct timespec value = {};
  clock_gettime(CLOCK_MONOTONIC, &value);
  return static_cast<std::uint64_t>(value.tv_sec) * 1000ull + static_cast<std::uint64_t>(value.tv_nsec) / 1000000ull;
}

void build_signal_path() {
  const char *override_path = env_text("CRPROBE_STAGE_SIGNAL_FILE");
  if (override_path != nullptr) {
    copy_text(g_signal_path, sizeof(g_signal_path), override_path);
    return;
  }
  std::snprintf(g_signal_path, sizeof(g_signal_path), "%s.signal", g_path);
}

void open_once() {
  if (g_open_attempted) return;
  g_open_attempted = true;
  const char *override_path = env_text("CRPROBE_STAGE_FILE");
  if (override_path != nullptr) {
    copy_text(g_path, sizeof(g_path), override_path);
  } else {
    std::snprintf(g_path, sizeof(g_path), "/tmp/crprobe-stage-%d.log", static_cast<int>(::getpid()));
  }
  build_signal_path();
  g_fd = ::open(g_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
}

void open_signal_once() {
  open_once();
  if (g_signal_fd >= 0 || g_signal_path[0] == '\0') return;
  g_signal_fd = ::open(g_signal_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
}

// Async-signal-safe append: one write() to an already-open descriptor, plus the
// trailing newline in the same buffer.
void signal_write(const char *text, std::size_t length) {
  if (g_signal_fd < 0) return;
  char buffer[320];
  const std::size_t copy = length < sizeof(buffer) - 2 ? length : sizeof(buffer) - 2;
  for (std::size_t index = 0; index < copy; ++index) buffer[index] = text[index];
  buffer[copy] = '\n';
  ssize_t ignored = ::write(g_signal_fd, buffer, copy + 1);
  (void)ignored;
  ignored = ::fsync(g_signal_fd);
  (void)ignored;
}

// Minimal unsigned hex formatter (no snprintf in the signal path).
std::size_t append_hex(char *out, std::uint64_t value) {
  static const char digits[] = "0123456789abcdef";
  char temporary[16];
  std::size_t used = 0;
  if (value == 0) temporary[used++] = '0';
  while (value != 0 && used < sizeof(temporary)) {
    temporary[used++] = digits[value & 0xF];
    value >>= 4;
  }
  std::size_t written = 0;
  out[written++] = '0';
  out[written++] = 'x';
  while (used > 0) out[written++] = temporary[--used];
  return written;
}

std::size_t append_signed(char *out, long long value) {
  char temporary[24];
  std::size_t used = 0;
  const bool negative = value < 0;
  unsigned long long magnitude = negative ? static_cast<unsigned long long>(-value) : static_cast<unsigned long long>(value);
  if (magnitude == 0) temporary[used++] = '0';
  while (magnitude != 0 && used < sizeof(temporary)) {
    temporary[used++] = static_cast<char>('0' + (magnitude % 10));
    magnitude /= 10;
  }
  std::size_t written = 0;
  if (negative) out[written++] = '-';
  while (used > 0) out[written++] = temporary[--used];
  return written;
}

const char *signal_name(int number) {
  switch (number) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGABRT: return "SIGABRT";
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
    default: return "SIG?";
  }
}

void fatal_signal_handler(int number, siginfo_t *info, void *context) {
  char buffer[256];
  std::size_t used = 0;
  const char *prefix = "EVENT=signal sig=";
  while (*prefix != '\0' && used < sizeof(buffer)) buffer[used++] = *prefix++;
  used += append_signed(buffer + used, number);
  const char *name_text = signal_name(number);
  while (*name_text != '\0' && used < sizeof(buffer)) buffer[used++] = *name_text++;
  const char *time_text = " t=";
  while (*time_text != '\0' && used < sizeof(buffer)) buffer[used++] = *time_text++;
  used += append_signed(buffer + used, static_cast<long long>(::time(nullptr)));
  const char *address_text = " addr=";
  while (*address_text != '\0' && used < sizeof(buffer)) buffer[used++] = *address_text++;
  used += append_hex(buffer + used, reinterpret_cast<std::uint64_t>(info != nullptr ? info->si_addr : nullptr));
#if defined(__arm64__) && defined(__APPLE__)
  if (context != nullptr) {
    const ucontext_t *ucontext = static_cast<const ucontext_t *>(context);
    std::uint64_t pc = 0;
    std::uint64_t lr = 0;
    if (ucontext->uc_mcontext != nullptr) {
      pc = static_cast<std::uint64_t>(ucontext->uc_mcontext->__ss.__pc);
      lr = static_cast<std::uint64_t>(ucontext->uc_mcontext->__ss.__lr);
    }
    const char *pc_text = " pc=";
    while (*pc_text != '\0' && used < sizeof(buffer)) buffer[used++] = *pc_text++;
    used += append_hex(buffer + used, pc);
    const char *lr_text = " lr=";
    while (*lr_text != '\0' && used < sizeof(buffer)) buffer[used++] = *lr_text++;
    used += append_hex(buffer + used, lr);
  }
#else
  (void)context;
#endif
  signal_write(buffer, used);
  // Restore the default action, UNBLOCK the signal (it is blocked while this
  // handler runs) and re-raise. Without the unblock, raise() only leaves it
  // pending and the _exit() below would turn a real crash into a voluntary exit
  // -- which is exactly the "silent disappearance, no crash report" signature
  // the OS crash reporter needs to see.
  sigset_t unblock;
  sigemptyset(&unblock);
  sigaddset(&unblock, number);
  pthread_sigmask(SIG_UNBLOCK, &unblock, nullptr);
  struct sigaction default_action;
  memset(&default_action, 0, sizeof(default_action));
  default_action.sa_handler = SIG_DFL;
  sigemptyset(&default_action.sa_mask);
  sigaction(number, &default_action, nullptr);
  raise(number);
  // Only reachable if the re-raise was still suppressed.
  _exit(128 + number);
}

void install_guards_once() {
  for (std::size_t index = 0; index < kGuardedSignalCount; ++index) {
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = &fatal_signal_handler;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    struct sigaction previous;
    memset(&previous, 0, sizeof(previous));
    if (sigaction(kGuardedSignals[index], &action, &previous) == 0) {
      g_previous[index] = previous;
      g_installed[index] = true;
    }
  }
}

}  // namespace

const char *stage_path() {
  open_once();
  return g_path;
}

const char *stage_signal_path() {
  open_signal_once();
  return g_signal_path;
}

bool stage_enabled() {
  open_once();
  return g_fd >= 0;
}

bool stage_line(const char *event, const char *step, const char *call, const char *note) {
  open_once();
  if (g_fd < 0) return false;
  char thread_name[32] = {};
  if (pthread_getname_np(pthread_self(), thread_name, sizeof(thread_name)) != 0) {
    copy_text(thread_name, sizeof(thread_name), "?");
  }
  char buffer[768];
  const int written = std::snprintf(buffer, sizeof(buffer),
                                    "pid=%d mono_ms=%llu t_mono=%llu event=%s step=%s call=%s thread=%s main=%d note=%s\n",
                                    static_cast<int>(::getpid()), static_cast<unsigned long long>(mono_ms()),
                                    static_cast<unsigned long long>(mono_ms()), event != nullptr ? event : "?",
                                    step != nullptr ? step : "?", call != nullptr ? call : "?", thread_name,
                                    pthread_main_np() == 1 ? 1 : 0, note != nullptr ? note : "");
  if (written <= 0) return false;
  const std::size_t length = static_cast<std::size_t>(written) < sizeof(buffer) ? static_cast<std::size_t>(written)
                                                                               : sizeof(buffer) - 1;
  const ssize_t stored = ::write(g_fd, buffer, length);
  if (stored != static_cast<ssize_t>(length)) return false;
  return ::fsync(g_fd) == 0;
}

void stage_enter(const char *step, const char *call, unsigned long long detail) {
  char note[64];
  std::snprintf(note, sizeof(note), "phase=enter detail=%llu", detail);
  stage_line("enter", step, call, note);
}

void stage_leave(const char *step, const char *call, bool ok, unsigned long long result) {
  char note[96];
  std::snprintf(note, sizeof(note), "phase=leave ok=%d result=0x%llx", ok ? 1 : 0, result);
  stage_line("leave", step, call, note);
}

void stage_note(const char *step, const char *what, const char *note) {
  char combined[256];
  std::snprintf(combined, sizeof(combined), "%s", note != nullptr ? note : "");
  stage_line("note", step, what, combined);
}

void stage_install_signal_guards() {
  open_signal_once();
  pthread_once(&g_signal_once, &install_guards_once);
}

std::size_t stage_signal_count() { return kGuardedSignalCount; }

std::size_t stage_rearm_signal_guards() {
  open_signal_once();
  std::size_t rearmed = 0;
  for (std::size_t index = 0; index < kGuardedSignalCount; ++index) {
    struct sigaction current;
    memset(&current, 0, sizeof(current));
    if (sigaction(kGuardedSignals[index], nullptr, &current) == 0 && g_installed[index] &&
        current.sa_sigaction == &fatal_signal_handler) {
      continue;  // already ours
    }
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = &fatal_signal_handler;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    struct sigaction previous;
    memset(&previous, 0, sizeof(previous));
    if (sigaction(kGuardedSignals[index], &action, &previous) == 0) {
      g_previous[index] = previous;
      g_installed[index] = true;
      ++rearmed;
    }
  }
  if (rearmed > 0) {
    char note[64];
    std::snprintf(note, sizeof(note), "rearmed=%zu", rearmed);
    stage_line("note", "signal", "rearm", note);
  }
  return rearmed;
}

std::size_t stage_signal_states(StageSignalState *out, std::size_t capacity) {
  stage_install_signal_guards();
  std::size_t written = 0;
  for (std::size_t index = 0; index < kGuardedSignalCount && written < capacity; ++index) {
    struct sigaction current;
    memset(&current, 0, sizeof(current));
    const bool query_ok = sigaction(kGuardedSignals[index], nullptr, &current) == 0;
    out[written].name = signal_name(kGuardedSignals[index]);
    out[written].number = kGuardedSignals[index];
    out[written].query_ok = query_ok;
    const bool ours = query_ok && g_installed[index] && current.sa_sigaction == &fatal_signal_handler;
    out[written].handler_is_ours = ours;
    if (query_ok && !ours) {
      // Record the takeover once, so the marker file names it even when the
      // process dies before the next JSON reply.
      static bool reported[kGuardedSignalCount] = {};
      if (!reported[index]) {
        reported[index] = true;
        stage_line("note", "signal", signal_name(kGuardedSignals[index]), "handler_replaced_by_engine_or_other");
      }
    }
    ++written;
  }
  return written;
}

}  // namespace crprobe

__attribute__((constructor)) static void crprobe_stage_auto_install() {
  crprobe::stage_install_signal_guards();
}
