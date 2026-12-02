/*
 * shim_log.c -- android/log.h -> os_log, plus an in-memory ring buffer.
 *
 * REAL implementation: the message really is delivered to the unified logging
 * system (visible via `log stream --predicate 'subsystem ==
 * "firstlight.bionic-shim"'`), and really is retained for dump().
 */
#include "shim_internal.h"
#include "bionic_shim.h"

#include <os/log.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define RING_LINES 256
#define RING_COLS 640

static os_log_t g_log;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_ring[RING_LINES][RING_COLS];
static unsigned g_ring_next;
static size_t g_ring_total;
static int g_min_prio = SHIM_LOG_VERBOSE;
static int g_to_stderr = -1;

static void log_init(void) {
    if (g_log) return;
    g_log = os_log_create("firstlight.bionic-shim", "engine");
}

SHIM_HIDDEN int shim_env_bool(const char *name, int def) {
    const char *v = getenv(name);
    if (!v || !v[0]) return def;
    if (!strcmp(v, "0") || !strcmp(v, "no") || !strcmp(v, "false")) return 0;
    return 1;
}

static const char *prio_name(int p) {
    switch (p) {
    case SHIM_LOG_VERBOSE: return "V";
    case SHIM_LOG_DEBUG:   return "D";
    case SHIM_LOG_INFO:    return "I";
    case SHIM_LOG_WARN:    return "W";
    case SHIM_LOG_ERROR:   return "E";
    case SHIM_LOG_FATAL:   return "F";
    default:               return "?";
    }
}

static os_log_type_t prio_type(int p) {
    if (p >= SHIM_LOG_FATAL) return OS_LOG_TYPE_FAULT;
    if (p >= SHIM_LOG_ERROR) return OS_LOG_TYPE_ERROR;
    if (p >= SHIM_LOG_WARN) return OS_LOG_TYPE_DEFAULT;
    if (p >= SHIM_LOG_INFO) return OS_LOG_TYPE_INFO;
    return OS_LOG_TYPE_DEBUG;
}

SHIM_HIDDEN void shim_log_emit(int prio, const char *tag, const char *msg) {
    char line[RING_COLS];
    int mirror;

    if (prio == SHIM_LOG_SILENT) return;
    if (g_to_stderr < 0) g_to_stderr = shim_env_bool("BIONIC_SHIM_LOG_STDERR", 0);

    snprintf(line, sizeof(line), "%s %s: %s", prio_name(prio), tag ? tag : "-",
             msg ? msg : "(null)");

    log_init();
    os_log_with_type(g_log, prio_type(prio), "%{public}s", line);

    if (prio < g_min_prio) return;
    mirror = g_to_stderr;
    if (mirror) fprintf(stderr, "[bionic-shim] %s\n", line);

    pthread_mutex_lock(&g_lock);
    snprintf(g_ring[g_ring_next], RING_COLS, "%s", line);
    g_ring_next = (g_ring_next + 1) % RING_LINES;
    g_ring_total++;
    pthread_mutex_unlock(&g_lock);
}

SHIM_HIDDEN void shim_log_emitf(int prio, const char *tag, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    shim_log_emit(prio, tag, buf);
}

SHIM_HIDDEN void shim_fortify_fail(const char *what) {
    shim_log_emitf(SHIM_LOG_FATAL, "FORTIFY", "FORTIFY: %s", what ? what : "?");
    fprintf(stderr, "FORTIFY: %s\n", what ? what : "?");
    fflush(stderr);
    abort();
    __builtin_unreachable();
}

void bionic_shim_set_log_min_priority(int prio) { g_min_prio = prio; }
int bionic_shim_get_log_min_priority(void) { return g_min_prio; }

size_t bionic_shim_log_count(void) { return g_ring_total; }

void bionic_shim_log_dump(void) {
    unsigned i, start, n;
    pthread_mutex_lock(&g_lock);
    n = (unsigned)(g_ring_total < RING_LINES ? g_ring_total : RING_LINES);
    start = (g_ring_total < RING_LINES) ? 0 : g_ring_next;
    fprintf(stderr, "== bionic-shim log ring: %zu total, showing last %u ==\n",
            g_ring_total, n);
    for (i = 0; i < n; i++) fprintf(stderr, "  %s\n", g_ring[(start + i) % RING_LINES]);
    pthread_mutex_unlock(&g_lock);
    fflush(stderr);
}

/* ------------------------------------------------------------------ exports */

SHIM_EXPORT int __android_log_print(int prio, const char *tag, const char *fmt, ...) {
    char buf[1024];
    va_list ap;
    int n;
    if (!fmt) return -1;
    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    shim_log_emit(prio, tag, buf);
    return n < 0 ? -1 : n;
}

SHIM_EXPORT int __android_log_write(int prio, const char *tag, const char *text) {
    if (!text) return -1;
    shim_log_emit(prio, tag, text);
    return (int)strlen(text);
}

/* EXTRA, beyond the 46: libc++_shared.so imports this (it is what libc++abi's
 * abort_message() calls), so any process that keeps Android libc++_shared in it
 * needs the symbol.  Android's contract is "record this message so the crash
 * report shows it"; on Darwin the equivalent sink is os_log at FAULT level plus
 * the shim's ring buffer, which the crash handler / test harness can dump. */
static char g_abort_message[512];

SHIM_EXPORT void android_set_abort_message(const char *msg) {
    if (!msg) return;
    snprintf(g_abort_message, sizeof(g_abort_message), "%s", msg);
    shim_log_emit(SHIM_LOG_FATAL, "libc++abi", msg);
}

SHIM_EXPORT const char *bionic_shim_last_abort_message(void) { return g_abort_message; }
