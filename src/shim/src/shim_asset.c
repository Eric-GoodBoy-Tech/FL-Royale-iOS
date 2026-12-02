/*
 * shim_asset.c -- AAsset* (android/asset_manager.h) over plain POSIX file I/O,
 *                 and the minimal ANativeWindow used by ANativeWindow_fromSurface.
 *
 * AAsset is REAL: a configurable root directory, path-traversal rejection, a
 * real fd, real read/seek/length/remaining semantics, and a real
 * AAsset_openFileDescriptor64.
 *
 * AAssetManager_fromJava is a PLACEHOLDER (returns a usable singleton bound to
 * the configured root; it does not inspect the Java AssetManager).
 * ANativeWindow_fromSurface is a PLACEHOLDER (there is no Java Surface); it
 * returns a tagged stub whose query/perform entry points fail fast.
 */
#include "shim_internal.h"
#include "bionic_shim.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* ---- asset root configuration -------------------------------------------- */
#define SHIM_ROOT_MAX 1024
static char g_root[SHIM_ROOT_MAX];
static pthread_mutex_t g_root_lock = PTHREAD_MUTEX_INITIALIZER;

SHIM_HIDDEN int shim_asset_root_copy(char *dst, size_t dstsz) {
    int ok = 0;
    pthread_mutex_lock(&g_root_lock);
    if (g_root[0]) { snprintf(dst, dstsz, "%s", g_root); ok = 1; }
    pthread_mutex_unlock(&g_root_lock);
    if (ok) return 0;
    {
        const char *env = getenv("BIONIC_SHIM_ASSET_ROOT");
        if (!env || !env[0]) env = getenv("CR_ASSET_ROOT");
        if (env && env[0]) { snprintf(dst, dstsz, "%s", env); return 0; }
    }
    snprintf(dst, dstsz, ".");
    return 0;
}

const char *bionic_shim_get_asset_root(void) {
    static char buf[SHIM_ROOT_MAX];
    shim_asset_root_copy(buf, sizeof(buf));
    return buf;
}

const char *bionic_shim_set_asset_root(const char *path) {
    static char prev[SHIM_ROOT_MAX];
    pthread_mutex_lock(&g_root_lock);
    snprintf(prev, sizeof(prev), "%s", g_root[0] ? g_root : "");
    if (path) snprintf(g_root, sizeof(g_root), "%s", path);
    else g_root[0] = '\0';
    pthread_mutex_unlock(&g_root_lock);
    return prev;
}

/* ---- types ---------------------------------------------------------------- */
#define SHIM_ASSET_MAGIC 0x41535354u     /* 'ASST' */
#define SHIM_MGR_MAGIC   0x4153534Du     /* 'ASSM'  */
#define SHIM_WIN_MAGIC   0x414E5754u     /* 'ANWT'  */

#define SHIM_AASSET_MODE_UNKNOWN   0
#define SHIM_AASSET_MODE_RANDOM    1
#define SHIM_AASSET_MODE_STREAMING 2
#define SHIM_AASSET_MODE_BUFFER    3

typedef struct {
    uint32_t magic;
    char *root;
} ShimAAssetManager;

typedef struct {
    uint32_t magic;
    int fd;
    int mode;
    int64_t length;
    int64_t position;
    char *name;
} ShimAAsset;

static ShimAAssetManager g_default_manager = { SHIM_MGR_MAGIC, NULL };
static pthread_mutex_t g_mgr_lock = PTHREAD_MUTEX_INITIALIZER;

static ShimAAssetManager *default_manager(void) {
    char root[SHIM_ROOT_MAX];
    shim_asset_root_copy(root, sizeof(root));
    pthread_mutex_lock(&g_mgr_lock);
    if (!g_default_manager.root || strcmp(g_default_manager.root, root)) {
        free(g_default_manager.root);
        g_default_manager.root = strdup(root);
    }
    pthread_mutex_unlock(&g_mgr_lock);
    return &g_default_manager;
}

/* Reject absolute paths, "..", and empty components: an AAsset path is always
 * relative to the asset root, exactly like Android's AssetManager. */
static int safe_relative(const char *name) {
    const char *p = name;
    if (!name || !name[0]) return 0;
    if (name[0] == '/') return 0;
    while (*p) {
        const char *slash = strchr(p, '/');
        size_t seg = slash ? (size_t)(slash - p) : strlen(p);
        if (seg == 0) return 0;
        if (seg == 1 && p[0] == '.') return 0;
        if (seg == 2 && p[0] == '.' && p[1] == '.') return 0;
        if (!slash) break;
        p = slash + 1;
    }
    return 1;
}

/* ---- AAssetManager -------------------------------------------------------- */

/* PLACEHOLDER: no Java VM exists in this port.  Returns the configured-root
 * singleton so that engines which only need "a manager that can open files"
 * keep working.  It does NOT read anything from the Java object. */
SHIM_EXPORT ShimAAssetManager *AAssetManager_fromJava(void *env, void *assetManager) {
    (void)env;
    (void)assetManager;
    shim_log_emitf(SHIM_LOG_WARN, "AAsset",
                   "AAssetManager_fromJava(): no Java VM; returning the shim "
                   "singleton bound to '%s'", bionic_shim_get_asset_root());
    return default_manager();
}

SHIM_EXPORT ShimAAsset *AAssetManager_open(ShimAAssetManager *mgr,
                                           const char *filename, int mode) {
    ShimAAssetManager *m = mgr;
    ShimAAsset *a;
    struct stat st;
    char path[SHIM_ROOT_MAX + 512];
    int fd;

    if (!m || m->magic != SHIM_MGR_MAGIC) m = default_manager();
    if (!filename) { errno = EINVAL; return NULL; }
    if (mode != SHIM_AASSET_MODE_UNKNOWN && mode != SHIM_AASSET_MODE_RANDOM &&
        mode != SHIM_AASSET_MODE_STREAMING && mode != SHIM_AASSET_MODE_BUFFER) {
        errno = EINVAL;
        return NULL;
    }
    if (!safe_relative(filename)) {
        shim_log_emitf(SHIM_LOG_ERROR, "AAsset",
                       "AAssetManager_open(\"%s\"): rejected (not a safe relative asset path)",
                       filename);
        errno = EACCES;
        return NULL;
    }

    snprintf(path, sizeof(path), "%s/%s", m->root ? m->root : ".", filename);
    fd = open(path, O_RDONLY);
    if (fd < 0) {
        shim_log_emitf(SHIM_LOG_INFO, "AAsset", "AAssetManager_open(\"%s\") -> %s",
                       filename, strerror(errno));
        return NULL;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        errno = EINVAL;
        return NULL;
    }

    a = (ShimAAsset *)calloc(1, sizeof(*a));
    if (!a) { close(fd); errno = ENOMEM; return NULL; }
    a->magic = SHIM_ASSET_MAGIC;
    a->fd = fd;
    a->mode = mode;
    a->length = (int64_t)st.st_size;
    a->position = 0;
    a->name = strdup(filename);
    return a;
}

/* ---- AAsset --------------------------------------------------------------- */

/* Returns a dup() of the asset fd plus the [start,length) window of the data.
 * For an uncompressed asset (all of ours) that is (0, file size), matching
 * Android.  The caller owns the returned fd. */
SHIM_EXPORT int AAsset_openFileDescriptor64(ShimAAsset *asset,
                                            int64_t *outStart, int64_t *outLength) {
    int fd;
    if (outStart) *outStart = 0;
    if (outLength) *outLength = 0;
    if (!asset || asset->magic != SHIM_ASSET_MAGIC) { errno = EBADF; return -1; }
    lseek(asset->fd, 0, SEEK_SET);          /* dup() shares the file offset */
    asset->position = 0;
    fd = dup(asset->fd);
    if (fd < 0) return -1;
    if (outStart) *outStart = 0;
    if (outLength) *outLength = asset->length;
    return fd;
}

/* bionic: returns the number of bytes read, 0 at end of asset, -1 on error. */
SHIM_EXPORT int AAsset_read(ShimAAsset *asset, void *buf, size_t count) {
    ssize_t n;
    int64_t remaining;
    if (!asset || asset->magic != SHIM_ASSET_MAGIC) { errno = EBADF; return -1; }
    if (!buf && count) { errno = EFAULT; return -1; }
    if (count == 0) return 0;
    remaining = asset->length - asset->position;
    if (remaining <= 0) return 0;
    if ((int64_t)count > remaining) count = (size_t)remaining;
    n = read(asset->fd, buf, count);
    if (n < 0) return -1;
    asset->position += (int64_t)n;
    return (int)n;
}

SHIM_EXPORT void AAsset_close(ShimAAsset *asset) {
    if (!asset || asset->magic != SHIM_ASSET_MAGIC) return;
    asset->magic = 0;
    if (asset->fd >= 0) close(asset->fd);
    free(asset->name);
    free(asset);
}

/* bionic: returns the new offset, or -1 if the resulting offset is out of
 * range (an offset exactly at EOF is allowed). */
SHIM_EXPORT int64_t AAsset_seek64(ShimAAsset *asset, int64_t offset, int whence) {
    int64_t target;
    off_t r;
    if (!asset || asset->magic != SHIM_ASSET_MAGIC) { errno = EBADF; return -1; }
    switch (whence) {
    case SEEK_SET: target = offset; break;
    case SEEK_CUR: target = asset->position + offset; break;
    case SEEK_END: target = asset->length + offset; break;
    default: errno = EINVAL; return -1;
    }
    if (target < 0 || target > asset->length) { errno = EINVAL; return -1; }
    r = lseek(asset->fd, (off_t)target, SEEK_SET);
    if (r < 0) return -1;
    asset->position = target;
    return target;
}

/* On arm64 Android off_t is 64-bit, so AAsset_getLength == getLength64. */
SHIM_EXPORT int64_t AAsset_getLength(ShimAAsset *asset) {
    if (!asset || asset->magic != SHIM_ASSET_MAGIC) { errno = EBADF; return -1; }
    return asset->length;
}

SHIM_EXPORT int64_t AAsset_getLength64(ShimAAsset *asset) {
    if (!asset || asset->magic != SHIM_ASSET_MAGIC) { errno = EBADF; return -1; }
    return asset->length;
}

SHIM_EXPORT int64_t AAsset_getRemainingLength64(ShimAAsset *asset) {
    if (!asset || asset->magic != SHIM_ASSET_MAGIC) { errno = EBADF; return -1; }
    return asset->length - asset->position;
}

/* ---- ANativeWindow -------------------------------------------------------- */

typedef struct ShimANativeWindow {
    uint32_t magic;
    int32_t refcount;
    int32_t width;
    int32_t height;
    int32_t format;
    int32_t transform;
    void *native_surface;              /* always NULL: no Java Surface */
    int32_t (*query)(struct ShimANativeWindow *, int, int *);
    int32_t (*perform)(struct ShimANativeWindow *, int, ...);
} ShimANativeWindow;

static int32_t win_fail_query(struct ShimANativeWindow *w, int what, int *value) {
    (void)w; (void)what; (void)value;
    shim_fortify_fail("ANativeWindow_query: no ANativeWindow backend in the shim "
                      "(no Java Surface / no CAMetalLayer is bound)");
}

static int32_t win_fail_perform(struct ShimANativeWindow *w, int op, ...) {
    (void)w; (void)op;
    shim_fortify_fail("ANativeWindow_perform: no ANativeWindow backend in the shim "
                      "(no Java Surface / no CAMetalLayer is bound)");
}

static ShimANativeWindow g_stub_window = {
    SHIM_WIN_MAGIC, 1, 0, 0, 1 /* WINDOW_FORMAT_RGBA_8888 */, 0, NULL,
    win_fail_query, win_fail_perform
};

/* PLACEHOLDER: there is no Java android.view.Surface here.  Returning NULL
 * would make every caller take its "no window" path silently, so instead we
 * hand back a tagged stub that ANativeWindow_release() and the EGL shim accept,
 * and whose query/perform entry points abort loudly if anything really tries to
 * use it as a surface. */
SHIM_EXPORT ShimANativeWindow *ANativeWindow_fromSurface(void *env, void *surface) {
    (void)env; (void)surface;
    shim_log_emitf(SHIM_LOG_WARN, "ANativeWindow",
                   "ANativeWindow_fromSurface(): no Java Surface available; returning a "
                   "stub window (query/perform will fail fast)");
    __sync_add_and_fetch(&g_stub_window.refcount, 1);
    return &g_stub_window;
}

SHIM_EXPORT void ANativeWindow_release(ShimANativeWindow *window) {
    if (!window || window->magic != SHIM_WIN_MAGIC) {
        shim_log_emitf(SHIM_LOG_ERROR, "ANativeWindow",
                       "ANativeWindow_release(%p): not a shim window", (void *)window);
        return;
    }
    if (__sync_sub_and_fetch(&window->refcount, 1) <= 0) {
        window->refcount = 0;
        shim_log_emitf(SHIM_LOG_INFO, "ANativeWindow",
                       "ANativeWindow_release(): stub window refcount reached 0 "
                       "(stub is a static object, nothing is freed)");
    }
}
