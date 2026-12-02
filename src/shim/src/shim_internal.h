/* shim_internal.h -- shared internals.  Not installed. */
#ifndef BIONIC_SHIM_INTERNAL_H
#define BIONIC_SHIM_INTERNAL_H

#if !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include <stddef.h>
#include <stdint.h>

#if defined(__GNUC__) || defined(__clang__)
#define SHIM_EXPORT __attribute__((visibility("default")))
#define SHIM_HIDDEN __attribute__((visibility("hidden")))
#define SHIM_NORETURN __attribute__((noreturn))
#define SHIM_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define SHIM_EXPORT
#define SHIM_HIDDEN
#define SHIM_NORETURN
#define SHIM_PRINTF(a, b)
#endif

/* android/log.h priorities */
#define SHIM_LOG_UNKNOWN 0
#define SHIM_LOG_DEFAULT 1
#define SHIM_LOG_VERBOSE 2
#define SHIM_LOG_DEBUG 3
#define SHIM_LOG_INFO 4
#define SHIM_LOG_WARN 5
#define SHIM_LOG_ERROR 6
#define SHIM_LOG_FATAL 7
#define SHIM_LOG_SILENT 8

SHIM_HIDDEN void shim_log_emit(int prio, const char *tag, const char *msg);
SHIM_HIDDEN void shim_log_emitf(int prio, const char *tag, const char *fmt, ...) SHIM_PRINTF(3, 4);
/* bionic __fortify_fail(): log loudly, then abort.  Never returns. */
SHIM_HIDDEN void shim_fortify_fail(const char *what) SHIM_NORETURN;
/* read $NAME as a boolean; def is returned when unset */
SHIM_HIDDEN int shim_env_bool(const char *name, int def);

/* asset manager internals shared with ANativeWindow/EGL code */
SHIM_HIDDEN int shim_asset_root_copy(char *dst, size_t dstsz);

#endif /* BIONIC_SHIM_INTERNAL_H */
