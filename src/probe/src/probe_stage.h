#pragma once

// ============================================================================
// Durable stage markers + signal guards (task-59 / ipa-e2e3).
//
// Purpose: a silent death of the client (process disappears, no JSON reply, no
// crash report) must be localisable to a single engine call and, where possible,
// classified as a signal vs. a voluntary exit.
//
//   * stage_enter/stage_leave append one line per risky engine call to a file
//     that is fsync()ed before the call is made. Whatever the process does next
//     (return, crash, exit, hang), the file already says which call it entered.
//   * stage_install_signal_guards() installs SA_SIGINFO handlers for the fatal
//     signals; each handler appends a `signal` line (signal, si_addr, pc, lr)
//     and then restores SIG_DFL and re-raises, so the OS crash-report path is
//     unchanged. If no `signal` line exists and the process still vanished, the
//     death was NOT one of these signals.
//   * the handler pointer is read back before each call, so a handler the engine
//     replaced is reported instead of assumed.
//
// Nothing here changes engine behaviour: it writes files and installs handlers.
// Instrumentation failure is fail-open (the run continues) and is reported.
// ============================================================================

#include <cstddef>
#include <cstdint>

namespace crprobe {

// Path of the marker file (from CRPROBE_STAGE_FILE, else /tmp/crprobe-stage-<pid>.log).
const char *stage_path();
// Path of the signal log (stage_path() + ".signal" when CRPROBE_STAGE_SIGNAL_FILE is unset).
const char *stage_signal_path();
// True when the marker file could be opened for append (instrumentation live).
bool stage_enabled();

// One durable line, fsync()ed before returning. `call` and `note` must not
// contain a newline. Fail-open: returns false when the file cannot be written.
bool stage_line(const char *event, const char *step, const char *call, const char *note);
// Convenience: the enter/leave pair around one engine call.
void stage_enter(const char *step, const char *call, unsigned long long detail);
void stage_leave(const char *step, const char *call, bool ok, unsigned long long result);
// Note with no engine call: fence verdicts, main-thread waits, harness gaps.
void stage_note(const char *step, const char *what, const char *note);

struct StageSignalState {
  const char *name;
  int number;
  bool query_ok;          // sigaction() query succeeded
  bool handler_is_ours;   // the installed handler is still the one we installed
};

// Installs the fatal-signal guards (idempotent). Called from a constructor.
void stage_install_signal_guards();
// Re-installs them if another component (an app crash reporter, for example) has
// taken the signals over. Returns the number of signals re-armed. The caller
// decides; nothing re-arms automatically during an experiment.
std::size_t stage_rearm_signal_guards();
// Reads back the currently installed handler for every guarded signal.
std::size_t stage_signal_states(StageSignalState *out, std::size_t capacity);
// Number of guarded signals.
std::size_t stage_signal_count();

}  // namespace crprobe
