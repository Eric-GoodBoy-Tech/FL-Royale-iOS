/*
 * shim_cxa_guard.c -- OPT-IN, NOT part of the 46-symbol lib.
 *
 * Why this is a separate library
 * ------------------------------
 * elf_load_macos §7 established that the Android libc++_shared.so carries
 * bionic-pthread-initialised guard mutexes, which Darwin rejects with EINVAL
 * ("failed to acquire mutex").  Two routes exist and the choice belongs to the
 * Lead, not to this shim, so BOTH are provided here and neither is linked into
 * libbionic_shim.dylib:
 *
 *   A) FORWARD  (default, -DBIONIC_SHIM_CXA_GUARD_FORWARD=1)
 *      __cxa_guard_* are forwarded to Darwin's libc++abi (resolved with
 *      RTLD_NEXT, so we never recurse into ourselves).  This is the right
 *      choice if the engine is to bind to APPLE's libc++ ("libg.so 直接绑定
 *      Apple libc++" route): every guard in the process then uses Darwin's
 *      mutex implementation.
 *
 *   B) SELF     (-DBIONIC_SHIM_CXA_GUARD_FORWARD=0)
 *      A standalone Itanium-ABI guard implementation using Darwin atomics
 *      (byte0 = initialised, byte1 = in progress).  Needed only if Android
 *      libc++_shared is kept in the process AND its own guard symbols must be
 *      overridden by interposition.
 *
 * Neither route can be demonstrated by elf_load_macos today: the tool's
 * registry only contains --chain objects and its own built-in shims, and a
 * DYLD_INSERT_LIBRARIES image is not in that registry, so --interpose cannot
 * route libc++_shared's internal guard calls here.  See
 */
#include "shim_internal.h"

#include <dlfcn.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef BIONIC_SHIM_CXA_GUARD_FORWARD
#define BIONIC_SHIM_CXA_GUARD_FORWARD 1
#endif

#if BIONIC_SHIM_CXA_GUARD_FORWARD

typedef int (*GuardAcquireFn)(uint64_t *);
typedef void (*GuardReleaseFn)(uint64_t *);

static GuardAcquireFn resolve_acquire(void) {
    static GuardAcquireFn fn;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    if (!fn) {
        pthread_mutex_lock(&lock);
        if (!fn) {
            fn = (GuardAcquireFn)dlsym(RTLD_NEXT, "__cxa_guard_acquire");
            if (!fn) {
                void *h = dlopen("/usr/lib/libc++abi.dylib", RTLD_NOW | RTLD_LOCAL);
                if (h) fn = (GuardAcquireFn)dlsym(h, "__cxa_guard_acquire");
            }
        }
        pthread_mutex_unlock(&lock);
    }
    return fn;
}

static GuardReleaseFn resolve_release(const char *name) {
    static GuardReleaseFn rel, abt;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    GuardReleaseFn *slot = strcmp(name + 12, "release") == 0 ? &rel : &abt;
    if (!*slot) {
        pthread_mutex_lock(&lock);
        if (!*slot) {
            *slot = (GuardReleaseFn)dlsym(RTLD_NEXT, name);
            if (!*slot) {
                void *h = dlopen("/usr/lib/libc++abi.dylib", RTLD_NOW | RTLD_LOCAL);
                if (h) *slot = (GuardReleaseFn)dlsym(h, name);
            }
        }
        pthread_mutex_unlock(&lock);
    }
    return *slot;
}

SHIM_EXPORT int __cxa_guard_acquire(uint64_t *guard_object) {
    GuardAcquireFn fn = resolve_acquire();
    if (fn) return fn(guard_object);
    /* Darwin libc++abi unreachable: fall back to the self implementation */
    {
        unsigned char *g = (unsigned char *)guard_object;
        if (!g) return 1;
        if (g[0]) return 0;
        while (__sync_lock_test_and_set(&g[1], 1)) sched_yield();
        if (g[0]) { g[1] = 0; return 0; }
        return 1;
    }
}

SHIM_EXPORT void __cxa_guard_release(uint64_t *guard_object) {
    GuardReleaseFn fn = resolve_release("__cxa_guard_release");
    if (fn) { fn(guard_object); return; }
    {
        unsigned char *g = (unsigned char *)guard_object;
        if (!g) return;
        g[0] = 1;
        __sync_synchronize();
        g[1] = 0;
    }
}

SHIM_EXPORT void __cxa_guard_abort(uint64_t *guard_object) {
    GuardReleaseFn fn = resolve_release("__cxa_guard_abort");
    if (fn) { fn(guard_object); return; }
    if (guard_object) ((unsigned char *)guard_object)[1] = 0;
}

#else /* BIONIC_SHIM_CXA_GUARD_FORWARD == 0 */

/* Itanium C++ ABI guard layout: byte0 = object initialised, byte1 = in
 * progress.  Implemented on Darwin atomics; real, but it does not implement
 * futex-style parking (a waiter spins). */
SHIM_EXPORT int __cxa_guard_acquire(uint64_t *guard_object) {
    unsigned char *g = (unsigned char *)guard_object;
    if (!g) return 1;
    if (g[0]) return 0;
    while (__sync_lock_test_and_set(&g[1], 1)) sched_yield();
    if (g[0]) { g[1] = 0; return 0; }
    return 1;
}

SHIM_EXPORT void __cxa_guard_release(uint64_t *guard_object) {
    unsigned char *g = (unsigned char *)guard_object;
    if (!g) return;
    g[0] = 1;
    __sync_synchronize();
    g[1] = 0;
}

SHIM_EXPORT void __cxa_guard_abort(uint64_t *guard_object) {
    if (guard_object) ((unsigned char *)guard_object)[1] = 0;
}

#endif
