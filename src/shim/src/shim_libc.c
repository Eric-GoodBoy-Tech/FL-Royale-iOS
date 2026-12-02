/*
 * shim_libc.c -- the bionic libc/libm symbols that have no Darwin equivalent.
 *
 * Everything here is a REAL implementation: no symbol is a "return 0" stub.
 * Where Darwin genuinely cannot express the bionic semantic the divergence is
 * called out in a comment and in porting/shim/README.md.
 */
#include "shim_internal.h"
#include "bionic_shim.h"

#include <errno.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* --------------------------------------------------------------------- errno */

/* bionic: `int* __errno(void)` returns a pointer to the calling thread's errno
 * slot.  Darwin keeps that slot behind __error().  Real, thread-correct. */
SHIM_EXPORT int *__errno(void) { return __error(); }

/* ----------------------------------------------------------------- getauxval */

/* bionic AT_* values (linux/auxvec.h as used by bionic). */
#define SHIM_AT_NULL         0
#define SHIM_AT_PAGESZ       6
#define SHIM_AT_BASE         7
#define SHIM_AT_ENTRY        9
#define SHIM_AT_UID         11
#define SHIM_AT_EUID        12
#define SHIM_AT_GID         13
#define SHIM_AT_EGID        14
#define SHIM_AT_PLATFORM    15
#define SHIM_AT_HWCAP       16
#define SHIM_AT_CLKTCK      17
#define SHIM_AT_SECURE      23
#define SHIM_AT_RANDOM      25
#define SHIM_AT_HWCAP2      26
#define SHIM_AT_EXECFN      31
#define SHIM_AT_SYSINFO_EHDR 33

/* arm64 HWCAP bits (asm/hwcap.h) */
#define SHIM_HWCAP_FP        (1u << 0)
#define SHIM_HWCAP_ASIMD     (1u << 1)
#define SHIM_HWCAP_EVTSTRM   (1u << 2)
#define SHIM_HWCAP_AES       (1u << 3)
#define SHIM_HWCAP_PMULL     (1u << 4)
#define SHIM_HWCAP_SHA1      (1u << 5)
#define SHIM_HWCAP_SHA2      (1u << 6)
#define SHIM_HWCAP_CRC32     (1u << 7)
#define SHIM_HWCAP_ATOMICS   (1u << 8)
#define SHIM_HWCAP_FPHP      (1u << 9)
#define SHIM_HWCAP_ASIMDHP   (1u << 10)
#define SHIM_HWCAP_ASIMDDP   (1u << 20)
#define SHIM_HWCAP_ASIMDFHM  (1u << 23)
/* HWCAP2 */
#define SHIM_HWCAP2_SHA512   (1u << 21)
#define SHIM_HWCAP2_SHA3     (1u << 17)

static int sysctl_flag(const char *name) {
    int v = 0;
    size_t sz = sizeof(v);
    if (sysctlbyname(name, &v, &sz, NULL, 0) != 0) return 0;
    return v != 0;
}

static unsigned long synth_hwcap(void) {
    unsigned long c = 0;
    if (sysctl_flag("hw.optional.floatingpoint")) c |= SHIM_HWCAP_FP;
    if (sysctl_flag("hw.optional.AdvSIMD"))      c |= SHIM_HWCAP_ASIMD;
    if (sysctl_flag("hw.optional.arm.FEAT_AES")) c |= SHIM_HWCAP_AES | SHIM_HWCAP_PMULL;
    if (sysctl_flag("hw.optional.arm.FEAT_SHA1")) c |= SHIM_HWCAP_SHA1;
    if (sysctl_flag("hw.optional.arm.FEAT_SHA256")) c |= SHIM_HWCAP_SHA2;
    if (sysctl_flag("hw.optional.armv8_crc32"))  c |= SHIM_HWCAP_CRC32;
    if (sysctl_flag("hw.optional.arm.FEAT_LSE")) c |= SHIM_HWCAP_ATOMICS;
    if (sysctl_flag("hw.optional.arm.FEAT_FP16")) c |= SHIM_HWCAP_FPHP | SHIM_HWCAP_ASIMDHP;
    if (sysctl_flag("hw.optional.arm.FEAT_DotProd")) c |= SHIM_HWCAP_ASIMDDP;
    if (sysctl_flag("hw.optional.arm.FEAT_FHM")) c |= SHIM_HWCAP_ASIMDFHM;
    return c;
}

static unsigned long synth_hwcap2(void) {
    unsigned long c = 0;
    if (sysctl_flag("hw.optional.arm.FEAT_SHA512")) c |= SHIM_HWCAP2_SHA512;
    if (sysctl_flag("hw.optional.arm.FEAT_SHA3"))   c |= SHIM_HWCAP2_SHA3;
    return c;
}

/* REAL implementation, but the values are *synthesised*: Darwin has no
 * auxv.  HWCAP/HWCAP2 come from sysctl hw.optional.*, AT_PAGESZ/UID/... from
 * the POSIX calls, AT_PLATFORM is the literal "aarch64".  AT_SYSINFO_EHDR is 0
 * because there is no vDSO on Darwin -- bionic callers that use it to find the
 * vDSO get 0 and must fall back (documented, not silently wrong). */
SHIM_EXPORT unsigned long getauxval(unsigned long type) {
    static unsigned char random_bytes[16];
    static int random_ready = 0;
    static char exec_path[4096];
    static int exec_ready = 0;

    switch (type) {
    case SHIM_AT_PAGESZ:  return (unsigned long)getpagesize();
    case SHIM_AT_CLKTCK:  return 100UL;                       /* Linux USER_HZ */
    case SHIM_AT_UID:     return (unsigned long)getuid();
    case SHIM_AT_EUID:    return (unsigned long)geteuid();
    case SHIM_AT_GID:     return (unsigned long)getgid();
    case SHIM_AT_EGID:    return (unsigned long)getegid();
    case SHIM_AT_SECURE:  return 0UL;
    case SHIM_AT_HWCAP:   return synth_hwcap();
    case SHIM_AT_HWCAP2:  return synth_hwcap2();
    case SHIM_AT_SYSINFO_EHDR: return 0UL;                    /* no vDSO */
    case SHIM_AT_BASE:
    case SHIM_AT_ENTRY:   return 0UL;                         /* not meaningful */
    case SHIM_AT_PLATFORM: return (unsigned long)(uintptr_t)"aarch64";
    case SHIM_AT_RANDOM:
        if (!random_ready) { arc4random_buf(random_bytes, sizeof(random_bytes)); random_ready = 1; }
        return (unsigned long)(uintptr_t)random_bytes;
    case SHIM_AT_EXECFN:
        if (!exec_ready) {
            uint32_t sz = (uint32_t)sizeof(exec_path);
            if (_NSGetExecutablePath(exec_path, &sz) != 0) exec_path[0] = '\0';
            exec_ready = 1;
        }
        return (unsigned long)(uintptr_t)exec_path;
    case SHIM_AT_NULL:
        return 0UL;
    default:
        errno = ENOENT;                                        /* bionic behaviour */
        return 0UL;
    }
}

/* ------------------------------------------------------- pthread cond clock */

#define SHIM_CONDATTR_MAX 64
static struct { void *attr; int clock; } g_condattr[SHIM_CONDATTR_MAX];
static pthread_mutex_t g_condattr_lock = PTHREAD_MUTEX_INITIALIZER;

/* Darwin's pthread_cond_t has only one clock: CLOCK_REALTIME.  There is no
 * pthread_condattr_setclock() in libsystem_pthread (verified: only
 * _setpshared/_getpshared exist).  So: validate the request, record it (so the
 * host can introspect it) and accept it.  CLOCK_MONOTONIC is therefore a
 * documented SEMANTIC DOWNGRADE: the clock id is accepted and remembered but
 * Darwin will still time out against the wall clock. */
SHIM_EXPORT int pthread_condattr_setclock(pthread_condattr_t *attr, int clock_id) {
    size_t i, free_slot = SHIM_CONDATTR_MAX;
    if (!attr) return EINVAL;
    if (clock_id != CLOCK_REALTIME && clock_id != CLOCK_MONOTONIC) return EINVAL;
    pthread_mutex_lock(&g_condattr_lock);
    for (i = 0; i < SHIM_CONDATTR_MAX; i++) {
        if (g_condattr[i].attr == (void *)attr) { g_condattr[i].clock = clock_id; goto done; }
        if (free_slot == SHIM_CONDATTR_MAX && g_condattr[i].attr == NULL) free_slot = i;
    }
    if (free_slot == SHIM_CONDATTR_MAX) { pthread_mutex_unlock(&g_condattr_lock); return ENOMEM; }
    g_condattr[free_slot].attr = (void *)attr;
    g_condattr[free_slot].clock = clock_id;
done:
    pthread_mutex_unlock(&g_condattr_lock);
    return 0;
}

int bionic_shim_condattr_clock(void *attr) {
    size_t i;
    int r = -1;
    pthread_mutex_lock(&g_condattr_lock);
    for (i = 0; i < SHIM_CONDATTR_MAX; i++)
        if (g_condattr[i].attr == attr) { r = g_condattr[i].clock; break; }
    pthread_mutex_unlock(&g_condattr_lock);
    return r;
}

/* -------------------------------------------------------------------- libm */

/* Darwin has no sincosf() and no sincos() symbol at all (verified with
 * dlsym: both NULL); it has the __header_always_inline __sincos()/__sincosf()
 * pair from <math.h>, which is the same single-pass primitive.  We compute in
 * double precision with __sincos() and narrow once, so the result is at least
 * as accurate as bionic's float-only version.  Real implementation. */
SHIM_EXPORT void sincosf(float x, float *sin_out, float *cos_out) {
    double s = 0.0, c = 0.0;
    if (!sin_out || !cos_out) return;   /* bionic would crash; we no-op safely */
    __sincos((double)x, &s, &c);
    *sin_out = (float)s;
    *cos_out = (float)c;
}

/* --------------------------------------------------------------- file/socket */

/* off64_t lseek64(int fd, off64_t offset, int whence) */
SHIM_EXPORT int64_t lseek64(int fd, int64_t offset, int whence) {
    return (int64_t)lseek(fd, (off_t)offset, whence);
}

/* bionic __open_2(): open() without O_CREAT (fortify variant used when the
 * compiler cannot prove the mode argument is present).  Real. */
SHIM_EXPORT int __open_2(const char *pathname, int flags) {
    if (!pathname) { errno = EFAULT; return -1; }
#ifdef O_TMPFILE
    if (flags & (O_CREAT | O_TMPFILE)) { errno = EINVAL; return -1; }
#else
    if (flags & O_CREAT) { errno = EINVAL; return -1; }
#endif
    return open(pathname, flags);
}

/* ------------------------------------------------------------ fortify (_chk) */

SHIM_EXPORT ssize_t __read_chk(int fd, void *buf, size_t count, size_t buf_size) {
    if (count > buf_size)
        shim_fortify_fail("read: prevented write past end of buffer");
    return read(fd, buf, count);
}

/* bionic's exact algorithms (bionic/libc/bionic/__strchr_chk.cpp etc.), so the
 * fortify failure behaviour matches bionic byte for byte. */
SHIM_EXPORT char *__strchr_chk(const char *p, int ch, size_t s_len) {
    for (;; ++p, --s_len) {
        if (s_len == 0) shim_fortify_fail("strchr: prevented read past end of buffer");
        if (*p == (char)ch) return (char *)(uintptr_t)p;
        if (*p == '\0') return NULL;
    }
}

SHIM_EXPORT char *__strrchr_chk(const char *p, int ch, size_t s_len) {
    const char *save = NULL;
    for (;; ++p, --s_len) {
        if (s_len == 0) shim_fortify_fail("strrchr: prevented read past end of buffer");
        if (*p == (char)ch) save = p;
        if (*p == '\0') return (char *)(uintptr_t)save;
    }
}

SHIM_EXPORT size_t __strlen_chk(const char *s, size_t s_len) {
    size_t ret = strlen(s);
    if (ret >= s_len) shim_fortify_fail("strlen: prevented read past end of buffer");
    return ret;
}

SHIM_EXPORT char *__strncpy_chk2(char *dest, const char *src, size_t n,
                                 size_t dest_len, size_t src_len) {
    if (n > dest_len)
        shim_fortify_fail("strncpy: prevented write past end of buffer");
    if (src_len != (size_t)-1 && n > src_len)
        shim_fortify_fail("strncpy: prevented read past end of buffer");
    return strncpy(dest, src, n);
}

/* ------------------------------------------------------------------- gettid */

/* bionic gettid() returns the kernel thread id (pid_t).  Darwin's analogue is
 * the 64-bit thread id from pthread_threadid_np; it is truncated to int exactly
 * like a Linux pid_t would be.  Real. */
SHIM_EXPORT int gettid(void) {
    uint64_t tid = 0;
    if (pthread_threadid_np(NULL, &tid) != 0) return (int)getpid();
    return (int)tid;
}

/* ------------------------------------------------- __system_property_get */

typedef struct { const char *name; const char *value; } PropDef;

/* Values a bionic process would see on a 64-bit ARM Android device.  These are
 * *defaults*: an environment variable of the same name wins, and
 * $BIONIC_SHIM_PROP_FILE (KEY=VALUE per line) is consulted after that. */
static const PropDef g_props[] = {
    { "ro.product.cpu.abi",        "arm64-v8a" },
    { "ro.product.cpu.abilist",    "arm64-v8a,armeabi-v7a,armeabi" },
    { "ro.product.cpu.abilist64",  "arm64-v8a" },
    { "ro.product.cpu.abilist32",  "armeabi-v7a,armeabi" },
    { "ro.product.cpu.abi2",       "armeabi" },
    { "ro.product.manufacturer",   "Apple" },
    { "ro.product.brand",          "Apple" },
    { "ro.product.model",          "macOS-arm64" },
    { "ro.product.name",           "cr-shim" },
    { "ro.product.device",         "cr-shim" },
    { "ro.product.board",          "apple" },
    { "ro.hardware",               "arm64" },
    { "ro.board.platform",         "apple" },
    { "ro.build.version.sdk",      "34" },
    { "ro.build.version.release",  "14" },
    { "ro.build.version.codename", "REL" },
    { "ro.build.version.incremental", "0" },
    { "ro.build.version.security_patch", "2024-01-01" },
    { "ro.build.type",             "user" },
    { "ro.build.tags",             "release-keys" },
    { "ro.build.fingerprint",      "Apple/cr-shim/cr-shim:14/UP1A/0:user/release-keys" },
    { "ro.debuggable",             "0" },
    { "ro.secure",                 "1" },
    { "ro.kernel.qemu",            "0" },
    { "ro.kernel.qemu.gles",       "0" },
    { "ro.opengles.version",       "196610" },   /* 0x00030002: GLES 3.2 */
    { "ro.sf.lcd_density",         "240" },
    { "ro.serialno",               "unknown" },
    { "sys.usb.state",             "none" },
    { "init.svc.debuggerd",        "stopped" },
    { "dalvik.vm.heapgrowthlimit", "192m" },
    { "dalvik.vm.heapsize",        "512m" },
    { "media.aac_51_output_enabled", "true" },
};

static int prop_from_file(const char *name, char *value, size_t value_len) {
    const char *path = getenv("BIONIC_SHIM_PROP_FILE");
    FILE *f;
    char line[512];
    size_t nlen;
    if (!path || !path[0]) return 0;
    f = fopen(path, "r");
    if (!f) return 0;
    nlen = strlen(name);
    while (fgets(line, sizeof(line), f)) {
        size_t l = strlen(line);
        while (l && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
        if (!l || line[0] == '#') continue;
        if (!strncmp(line, name, nlen) && line[nlen] == '=') {
            snprintf(value, value_len, "%s", line + nlen + 1);
            fclose(f);
            return 1;
        }
    }
    fclose(f);
    return 0;
}

/* bionic semantics: copy the value, return its length, or 0 when the property
 * does not exist.  Real implementation over env -> file -> builtin defaults. */
SHIM_EXPORT int __system_property_get(const char *name, char *value) {
    size_t i;
    const char *env;
    if (!name || !name[0]) return 0;
    if (!value) { errno = EFAULT; return 0; }

    env = getenv(name);                       /* exact-name env override */
    if (env) { strcpy(value, env); return (int)strlen(value); }
    if (prop_from_file(name, value, 92)) return (int)strlen(value);
    for (i = 0; i < sizeof(g_props) / sizeof(g_props[0]); i++) {
        if (!strcmp(g_props[i].name, name)) {
            strncpy(value, g_props[i].value, 91);
            value[91] = '\0';
            return (int)strlen(value);
        }
    }
    value[0] = '\0';
    return 0;
}

/* ------------------------------------------------------------------ mremap */

#define SHIM_MREMAP_MAYMOVE   1
#define SHIM_MREMAP_FIXED     2
#define SHIM_MREMAP_DONTUNMAP 4

/* bionic: void* mremap(void* old, size_t old_size, size_t new_size, int flags,
 *                      ... [void* new_addr])
 *
 * Darwin has no mremap, so this is a REAL but copy-based implementation:
 *   - shrink            -> succeed in place, return the same address;
 *   - grow, !MAYMOVE    -> try to extend with an anonymous MAP_FIXED mapping;
 *   - grow, MAYMOVE     -> mmap a fresh anonymous region, memcpy, munmap old;
 *   - MREMAP_FIXED      -> place the new region at the caller-chosen address.
 * Limitation (documented): the result is anonymous RW memory, so any file
 * backing or PROT_NONE sub-range of the original mapping is not preserved. */
SHIM_EXPORT void *mremap(void *old_address, size_t old_size, size_t new_size,
                         int flags, ...) {
    void *new_address = NULL;
    void *result;
    size_t copy;
    long ps = sysconf(_SC_PAGESIZE);

    if (flags & SHIM_MREMAP_FIXED) {
        va_list ap;
        va_start(ap, flags);
        new_address = va_arg(ap, void *);
        va_end(ap);
    }

    if (!old_address || old_size == 0 || new_size == 0) { errno = EINVAL; return MAP_FAILED; }
    if (flags & SHIM_MREMAP_DONTUNMAP) { errno = ENOTSUP; return MAP_FAILED; }

    if (new_size <= old_size && !(flags & SHIM_MREMAP_FIXED))
        return old_address;                       /* shrink in place, Linux-compatible */

    copy = old_size < new_size ? old_size : new_size;

    if (!(flags & SHIM_MREMAP_FIXED) && !(flags & SHIM_MREMAP_MAYMOVE) && new_size > old_size) {
        void *want = (char *)old_address + old_size;
        result = mmap(want, new_size - old_size, PROT_READ | PROT_WRITE,
                      MAP_FIXED | MAP_ANON | MAP_PRIVATE, -1, 0);
        if (result == MAP_FAILED) { errno = ENOMEM; return MAP_FAILED; }
        return old_address;                       /* extended in place */
    }

    {
        int mflags = MAP_ANON | MAP_PRIVATE;
        void *want = NULL;
        if (flags & SHIM_MREMAP_FIXED) {
            if (((uintptr_t)new_address & (uintptr_t)(ps - 1)) != 0) { errno = EINVAL; return MAP_FAILED; }
            mflags |= MAP_FIXED;
            want = new_address;
        }
        result = mmap(want, new_size, PROT_READ | PROT_WRITE, mflags, -1, 0);
        if (result == MAP_FAILED) { errno = ENOMEM; return MAP_FAILED; }
    }
    memcpy(result, old_address, copy);
    munmap(old_address, old_size);
    return result;
}
