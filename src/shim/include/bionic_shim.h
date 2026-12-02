/*
 * bionic_shim.h -- public configuration surface of the bionic/Android shim layer.
 *
 * The 46 exported bionic/Android symbols are the ABI surface consumed by the
 * ported engine.  Everything in THIS header is *extra* API that only the host
 * application (or a test harness) is expected to call, so that the shim can be
 * pointed at real data instead of hard-coded paths.
 *
 * Build products (see build.sh):
 *   libbionic_shim.dylib / .a       -- the 46 symbols, nothing else
 *   libbionic_cxa_guard_shim.dylib/.a -- OPT-IN, 3 symbols (see README)
 */
#ifndef BIONIC_SHIM_H
#define BIONIC_SHIM_H

#include <stddef.h>
#include <stdint.h>

#ifndef BIONIC_SHIM_API
#define BIONIC_SHIM_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---- AAsset path resolution -------------------------------------------------
 * AAssetManager_open() resolves "<root>/<filename>".  Resolution order:
 *   1. bionic_shim_set_asset_root() value, if set;
 *   2. $BIONIC_SHIM_ASSET_ROOT, if set;
 *   3. $CR_ASSET_ROOT, if set;
 *   4. the process working directory.
 * Returns the previous root (never NULL).  The string is copied.
 */
BIONIC_SHIM_API const char *bionic_shim_set_asset_root(const char *path);
BIONIC_SHIM_API const char *bionic_shim_get_asset_root(void);

/* ---- android log sink -------------------------------------------------------
 * Additionally they are kept in a 256-line in-memory ring buffer that
 * bionic_shim_log_dump() prints to stderr, and mirrored to stderr immediately
 * when $BIONIC_SHIM_LOG_STDERR=1.
 * bionic_shim_set_log_min_priority() filters both sinks (default 2 = VERBOSE).
 */
BIONIC_SHIM_API void bionic_shim_set_log_min_priority(int prio);
BIONIC_SHIM_API int  bionic_shim_get_log_min_priority(void);
BIONIC_SHIM_API void bionic_shim_log_dump(void);              /* print ring buffer to stderr */
BIONIC_SHIM_API size_t bionic_shim_log_count(void);           /* total lines emitted */

/* ---- dl_iterate_phdr: ELF objects that dyld does not know about ------------
 * elf_load_macos maps ELF PT_LOADs with anonymous mmap(), so those objects are
 * invisible to _dyld_image_count().  Register them here to make them show up in
 * dl_iterate_phdr().  phdrs may be NULL (then one synthetic PT_LOAD covering
 * [base, base+memsz) is reported).  Returns 0 on success, -1 when the table is
 * full.  $BIONIC_SHIM_ELF_MODULES="name=base,size;name=base,size" is parsed
 * lazily on first use as an alternative to calling this function.
 */
BIONIC_SHIM_API int bionic_shim_register_elf_module(uintptr_t base, const char *name,
                                    const void *phdrs, int phnum, uint64_t memsz);

/* ---- EGL observation -------------------------------------------------------- */
BIONIC_SHIM_API unsigned long bionic_shim_egl_swap_count(void);
BIONIC_SHIM_API const char   *bionic_shim_egl_last_error_string(void);
/* Swap is a no-op by design (no GL backend).  Setting the env
 * $BIONIC_SHIM_EGL_STRICT=1 makes eglSwapBuffers() return EGL_FALSE so that a
 * caller cannot silently believe frames are being presented. */
BIONIC_SHIM_API int bionic_shim_egl_backend_present(void);    /* always 0: no GL/EGL backend */

/* ---- misc introspection ----------------------------------------------------- */
BIONIC_SHIM_API int bionic_shim_condattr_clock(void *attr);   /* recorded clock, -1 if unknown */
/* the last message passed to android_set_abort_message() ("" if none) */
BIONIC_SHIM_API const char *bionic_shim_last_abort_message(void);

#ifdef __cplusplus
}
#endif
#endif /* BIONIC_SHIM_H */
