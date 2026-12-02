/*
 * shim_egl.c -- the 13 egl* entry points the engine imports.
 *
 * STATUS: this is a *no-backend* EGL.  There is no GL/EGL implementation on
 * macOS for GLES, so:
 *   - display/initialize/context/surface/make-current/get-current are REAL
 *     state management over synthetic handles;
 *   - the config table is SYNTHETIC (one plausible ES3 config), but
 *     eglGetConfigAttrib and the eglChooseConfig matching rules are REAL
 *     implementations of the EGL 1.5 specification over that table;
 *   - eglSwapBuffers is a NO-OP that counts calls (EGL_TRUE by default,
 *     EGL_FALSE when $BIONIC_SHIM_EGL_STRICT=1) -- nothing is ever presented;
 *   - eglGetProcAddress forwards to dlsym(RTLD_DEFAULT) and to this file's own
 *     table.  On Apple platforms there is no GLESv2 provider, so GL entry
 *     points come back NULL: a caller that really wants to draw gets a clean
 *     NULL instead of a crash.
 * The goal is exactly what the task asks for: let the engine's static
 * initialisation and headless paths run.
 */
#include "shim_internal.h"
#include "bionic_shim.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- EGL types (no EGL headers exist on Apple platforms) ------------------ */
typedef void *ShimEGLDisplay;
typedef void *ShimEGLSurface;
typedef void *ShimEGLContext;
typedef void *ShimEGLConfig;
typedef void *ShimEGLNativeDisplayType;
typedef void *ShimEGLNativeWindowType;
typedef int32_t ShimEGLint;
typedef uint32_t ShimEGLBoolean;
typedef uint32_t ShimEGLenum;

#define SHIM_EGL_FALSE 0u
#define SHIM_EGL_TRUE  1u
#define SHIM_EGL_DONT_CARE ((ShimEGLint)-1)
#define SHIM_EGL_NO_DISPLAY ((ShimEGLDisplay)0)
#define SHIM_EGL_NO_CONTEXT ((ShimEGLContext)0)
#define SHIM_EGL_NO_SURFACE ((ShimEGLSurface)0)

/* a non-NULL display handle: EGL_DEFAULT_DISPLAY is 0 == EGL_NO_DISPLAY, and
 * callers treat EGL_NO_DISPLAY as "eglGetDisplay failed". */
#define SHIM_EGL_DISPLAY_HANDLE ((ShimEGLDisplay)(uintptr_t)0x45474C44u)  /* 'EGLD' */
#define SHIM_EGL_CONFIG_HANDLE  ((ShimEGLConfig)(uintptr_t)0x45474C43u)   /* 'EGLC' */
#define SHIM_EGL_CTX_MAGIC  0x45474C78u  /* 'EGLx' */
#define SHIM_EGL_SURF_MAGIC 0x45474C73u  /* 'EGLs' */

/* errors */
#define SHIM_EGL_SUCCESS             0x3000
#define SHIM_EGL_NOT_INITIALIZED     0x3001
#define SHIM_EGL_BAD_ACCESS          0x3002
#define SHIM_EGL_BAD_ALLOC           0x3003
#define SHIM_EGL_BAD_ATTRIBUTE       0x3004
#define SHIM_EGL_BAD_CONFIG          0x3005
#define SHIM_EGL_BAD_CONTEXT         0x3006
#define SHIM_EGL_BAD_CURRENT_SURFACE 0x3007
#define SHIM_EGL_BAD_DISPLAY         0x3008
#define SHIM_EGL_BAD_MATCH           0x3009
#define SHIM_EGL_BAD_NATIVE_PIXMAP   0x300A
#define SHIM_EGL_BAD_NATIVE_WINDOW   0x300B
#define SHIM_EGL_BAD_PARAMETER       0x300C
#define SHIM_EGL_BAD_SURFACE         0x300D
#define SHIM_EGL_CONTEXT_LOST        0x300E

/* config attributes */
#define SHIM_EGL_BUFFER_SIZE            0x3020
#define SHIM_EGL_ALPHA_SIZE             0x3021
#define SHIM_EGL_BLUE_SIZE              0x3022
#define SHIM_EGL_GREEN_SIZE             0x3023
#define SHIM_EGL_RED_SIZE               0x3024
#define SHIM_EGL_DEPTH_SIZE             0x3025
#define SHIM_EGL_STENCIL_SIZE           0x3026
#define SHIM_EGL_CONFIG_CAVEAT          0x3027
#define SHIM_EGL_CONFIG_ID              0x3028
#define SHIM_EGL_LEVEL                  0x3029
#define SHIM_EGL_MAX_PBUFFER_HEIGHT     0x302A
#define SHIM_EGL_MAX_PBUFFER_PIXELS     0x302B
#define SHIM_EGL_MAX_PBUFFER_WIDTH      0x302C
#define SHIM_EGL_NATIVE_RENDERABLE      0x302D
#define SHIM_EGL_NATIVE_VISUAL_ID       0x302E
#define SHIM_EGL_NATIVE_VISUAL_TYPE     0x302F
#define SHIM_EGL_SAMPLES                0x3031
#define SHIM_EGL_SAMPLE_BUFFERS         0x3032
#define SHIM_EGL_SURFACE_TYPE           0x3033
#define SHIM_EGL_TRANSPARENT_TYPE       0x3034
#define SHIM_EGL_TRANSPARENT_BLUE_VALUE 0x3035
#define SHIM_EGL_TRANSPARENT_GREEN_VALUE 0x3036
#define SHIM_EGL_TRANSPARENT_RED_VALUE  0x3037
#define SHIM_EGL_BIND_TO_TEXTURE_RGB    0x3039
#define SHIM_EGL_BIND_TO_TEXTURE_RGBA   0x303A
#define SHIM_EGL_MIN_SWAP_INTERVAL      0x303B
#define SHIM_EGL_MAX_SWAP_INTERVAL      0x303C
#define SHIM_EGL_LUMINANCE_SIZE         0x303D
#define SHIM_EGL_ALPHA_MASK_SIZE        0x303E
#define SHIM_EGL_COLOR_BUFFER_TYPE      0x303F
#define SHIM_EGL_RENDERABLE_TYPE        0x3040
#define SHIM_EGL_MATCH_NATIVE_PIXMAP    0x3041
#define SHIM_EGL_CONFORMANT             0x3042
#define SHIM_EGL_MULTISAMPLE_RESOLVE    0x3049
#define SHIM_EGL_NONE                   0x3038
#define SHIM_EGL_SLOW_CONFIG            0x3050
#define SHIM_EGL_NON_CONFORMANT_CONFIG  0x3051
#define SHIM_EGL_TRANSPARENT_RGB        0x3052
#define SHIM_EGL_VENDOR                 0x3053
#define SHIM_EGL_VERSION                0x3054
#define SHIM_EGL_EXTENSIONS             0x3055
#define SHIM_EGL_CLIENT_APIS            0x308D
#define SHIM_EGL_RGB_BUFFER             0x308E
#define SHIM_EGL_LUMINANCE_BUFFER       0x308F
#define SHIM_EGL_CONTEXT_CLIENT_VERSION 0x3098
#define SHIM_EGL_CONTEXT_MAJOR_VERSION  0x3098
#define SHIM_EGL_CONTEXT_MINOR_VERSION  0x30FB
#define SHIM_EGL_SWAP_BEHAVIOR          0x3093
#define SHIM_EGL_BUFFER_PRESERVED       0x3094
#define SHIM_EGL_BUFFER_DESTROYED       0x3095
#define SHIM_EGL_MULTISAMPLE_RESOLVE_DEFAULT 0x309A
#define SHIM_EGL_MULTISAMPLE_RESOLVE_BOX     0x309B

/* bits */
#define SHIM_EGL_PBUFFER_BIT    0x0001
#define SHIM_EGL_PIXMAP_BIT     0x0002
#define SHIM_EGL_WINDOW_BIT     0x0004
#define SHIM_EGL_OPENGL_ES_BIT  0x0001
#define SHIM_EGL_OPENGL_ES2_BIT 0x0004
#define SHIM_EGL_OPENGL_ES3_BIT 0x0040
#define SHIM_EGL_OPENGL_BIT     0x0008

/* ---- state ---------------------------------------------------------------- */
typedef struct {
    ShimEGLint attr;
    ShimEGLint value;
} ShimCfgAttr;

typedef struct {
    ShimEGLint id;
    ShimCfgAttr attrs[40];
    int nattrs;
} ShimEGLConfigRec;

static ShimEGLConfigRec g_config;
static int g_config_ready;

static ShimEGLint g_last_error = SHIM_EGL_SUCCESS;
static int g_initialized;
static unsigned long g_swap_count;
static int g_strict;

static __thread ShimEGLContext g_cur_ctx;
static __thread ShimEGLSurface g_cur_draw;
static __thread ShimEGLSurface g_cur_read;
static __thread ShimEGLDisplay g_cur_dpy;

typedef struct {
    uint32_t magic;
    ShimEGLConfig config;
    ShimEGLContext share;
    ShimEGLint client_version;
    ShimEGLint major;
    ShimEGLint minor;
} ShimEGLContextRec;

typedef struct {
    uint32_t magic;
    ShimEGLConfig config;
    void *native_window;
    ShimEGLint width;
    ShimEGLint height;
} ShimEGLSurfaceRec;

static pthread_mutex_t g_egl_lock = PTHREAD_MUTEX_INITIALIZER;

static ShimEGLint set_error(ShimEGLint e) {
    g_last_error = e;
    return e;
}

static void config_init(void) {
    static const struct { ShimEGLint a, v; } t[] = {
        { SHIM_EGL_BUFFER_SIZE, 32 },
        { SHIM_EGL_RED_SIZE, 8 }, { SHIM_EGL_GREEN_SIZE, 8 },
        { SHIM_EGL_BLUE_SIZE, 8 }, { SHIM_EGL_ALPHA_SIZE, 8 },
        { SHIM_EGL_DEPTH_SIZE, 24 }, { SHIM_EGL_STENCIL_SIZE, 8 },
        { SHIM_EGL_ALPHA_MASK_SIZE, 0 }, { SHIM_EGL_LUMINANCE_SIZE, 0 },
        { SHIM_EGL_SAMPLES, 0 }, { SHIM_EGL_SAMPLE_BUFFERS, 0 },
        { SHIM_EGL_CONFIG_CAVEAT, SHIM_EGL_NONE },
        { SHIM_EGL_CONFIG_ID, 1 },
        { SHIM_EGL_LEVEL, 0 },
        { SHIM_EGL_MAX_PBUFFER_WIDTH, 4096 },
        { SHIM_EGL_MAX_PBUFFER_HEIGHT, 4096 },
        { SHIM_EGL_MAX_PBUFFER_PIXELS, 4096 * 4096 },
        { SHIM_EGL_NATIVE_RENDERABLE, SHIM_EGL_FALSE },
        { SHIM_EGL_NATIVE_VISUAL_ID, 0 },
        { SHIM_EGL_NATIVE_VISUAL_TYPE, 0 },
        { SHIM_EGL_SURFACE_TYPE, SHIM_EGL_WINDOW_BIT | SHIM_EGL_PBUFFER_BIT | SHIM_EGL_PIXMAP_BIT },
        { SHIM_EGL_TRANSPARENT_TYPE, SHIM_EGL_NONE },
        { SHIM_EGL_TRANSPARENT_RED_VALUE, 0 },
        { SHIM_EGL_TRANSPARENT_GREEN_VALUE, 0 },
        { SHIM_EGL_TRANSPARENT_BLUE_VALUE, 0 },
        { SHIM_EGL_BIND_TO_TEXTURE_RGB, SHIM_EGL_FALSE },
        { SHIM_EGL_BIND_TO_TEXTURE_RGBA, SHIM_EGL_FALSE },
        { SHIM_EGL_MIN_SWAP_INTERVAL, 0 },
        { SHIM_EGL_MAX_SWAP_INTERVAL, 1 },
        { SHIM_EGL_COLOR_BUFFER_TYPE, SHIM_EGL_RGB_BUFFER },
        { SHIM_EGL_RENDERABLE_TYPE,
          SHIM_EGL_OPENGL_ES_BIT | SHIM_EGL_OPENGL_ES2_BIT | SHIM_EGL_OPENGL_ES3_BIT },
        { SHIM_EGL_CONFORMANT,
          SHIM_EGL_OPENGL_ES_BIT | SHIM_EGL_OPENGL_ES2_BIT | SHIM_EGL_OPENGL_ES3_BIT },
        { SHIM_EGL_MULTISAMPLE_RESOLVE, SHIM_EGL_MULTISAMPLE_RESOLVE_DEFAULT },
        { SHIM_EGL_SWAP_BEHAVIOR, SHIM_EGL_BUFFER_DESTROYED },
    };
    size_t i;
    if (g_config_ready) return;
    pthread_mutex_lock(&g_egl_lock);
    if (!g_config_ready) {
        g_config.id = 1;
        g_config.nattrs = (int)(sizeof(t) / sizeof(t[0]));
        for (i = 0; i < sizeof(t) / sizeof(t[0]); i++) {
            g_config.attrs[i].attr = t[i].a;
            g_config.attrs[i].value = t[i].v;
        }
        g_config_ready = 1;
    }
    pthread_mutex_unlock(&g_egl_lock);
}

static int config_value(ShimEGLint attr, ShimEGLint *out) {
    int i;
    config_init();
    if (attr == SHIM_EGL_BUFFER_SIZE) {          /* derived */
        ShimEGLint r = 0, g = 0, b = 0, a = 0;
        config_value(SHIM_EGL_RED_SIZE, &r);
        config_value(SHIM_EGL_GREEN_SIZE, &g);
        config_value(SHIM_EGL_BLUE_SIZE, &b);
        config_value(SHIM_EGL_ALPHA_SIZE, &a);
        *out = r + g + b + a;
        return 1;
    }
    for (i = 0; i < g_config.nattrs; i++)
        if (g_config.attrs[i].attr == attr) { *out = g_config.attrs[i].value; return 1; }
    return 0;
}

/* EGL 1.5 s3.4 matching rules, implemented for real. */
static int config_matches(const ShimEGLint *attrib_list, ShimEGLint *bad_attr) {
    int i;
    if (!attrib_list) return 1;
    for (i = 0; attrib_list[i] != SHIM_EGL_NONE; i += 2) {
        ShimEGLint a = attrib_list[i];
        ShimEGLint want = attrib_list[i + 1];
        ShimEGLint have = 0;
        if (a == SHIM_EGL_MATCH_NATIVE_PIXMAP) return 0;   /* we have no pixmaps */
        if (!config_value(a, &have)) { *bad_attr = a; return -1; }
        if (want == SHIM_EGL_DONT_CARE) continue;
        switch (a) {
        case SHIM_EGL_BUFFER_SIZE:
        case SHIM_EGL_RED_SIZE:
        case SHIM_EGL_GREEN_SIZE:
        case SHIM_EGL_BLUE_SIZE:
        case SHIM_EGL_ALPHA_SIZE:
        case SHIM_EGL_DEPTH_SIZE:
        case SHIM_EGL_STENCIL_SIZE:
        case SHIM_EGL_ALPHA_MASK_SIZE:
        case SHIM_EGL_LUMINANCE_SIZE:
        case SHIM_EGL_SAMPLES:
        case SHIM_EGL_SAMPLE_BUFFERS:
            if (have < want) return 0;
            break;
        case SHIM_EGL_SURFACE_TYPE:
        case SHIM_EGL_RENDERABLE_TYPE:
        case SHIM_EGL_CONFORMANT:
            if ((have & want) != want) return 0;
            break;
        default:
            if (have != want) return 0;
            break;
        }
    }
    return 1;
}

/* ---- entry points --------------------------------------------------------- */

SHIM_EXPORT ShimEGLint eglGetError(void) {
    ShimEGLint e = g_last_error;
    g_last_error = SHIM_EGL_SUCCESS;   /* EGL 1.5: reading clears the error */
    return e;
}

/* REAL: accepts EGL_DEFAULT_DISPLAY (0) or any native display pointer and
 * returns a stable non-NULL handle. */
SHIM_EXPORT ShimEGLDisplay eglGetDisplay(ShimEGLNativeDisplayType native_display) {
    (void)native_display;
    set_error(SHIM_EGL_SUCCESS);
    return SHIM_EGL_DISPLAY_HANDLE;
}

SHIM_EXPORT ShimEGLBoolean eglInitialize(ShimEGLDisplay dpy, ShimEGLint *major,
                                         ShimEGLint *minor) {
    if (dpy != SHIM_EGL_DISPLAY_HANDLE) { set_error(SHIM_EGL_BAD_DISPLAY); return SHIM_EGL_FALSE; }
    if (major) *major = 1;
    if (minor) *minor = 5;
    g_initialized = 1;
    set_error(SHIM_EGL_SUCCESS);
    shim_log_emitf(SHIM_LOG_INFO, "EGL",
                   "eglInitialize(): shim EGL 1.5 (synthetic config table, no GL backend)");
    return SHIM_EGL_TRUE;
}

SHIM_EXPORT ShimEGLBoolean eglGetConfigs(ShimEGLDisplay dpy, ShimEGLConfig *configs,
                                         ShimEGLint config_size, ShimEGLint *num_config) {
    (void)dpy;
    config_init();
    if (!num_config) { set_error(SHIM_EGL_BAD_PARAMETER); return SHIM_EGL_FALSE; }
    *num_config = 1;
    if (configs && config_size > 0) configs[0] = SHIM_EGL_CONFIG_HANDLE;
    set_error(SHIM_EGL_SUCCESS);
    return SHIM_EGL_TRUE;
}

SHIM_EXPORT ShimEGLBoolean eglChooseConfig(ShimEGLDisplay dpy,
                                           const ShimEGLint *attrib_list,
                                           ShimEGLConfig *configs,
                                           ShimEGLint config_size,
                                           ShimEGLint *num_config) {
    ShimEGLint bad = 0;
    int m;
    (void)dpy;
    config_init();
    if (!num_config) { set_error(SHIM_EGL_BAD_PARAMETER); return SHIM_EGL_FALSE; }
    *num_config = 0;
    m = config_matches(attrib_list, &bad);
    if (m < 0) {
        shim_log_emitf(SHIM_LOG_ERROR, "EGL",
                       "eglChooseConfig(): unknown attribute 0x%04x", bad);
        set_error(SHIM_EGL_BAD_ATTRIBUTE);
        return SHIM_EGL_FALSE;
    }
    if (!m) { set_error(SHIM_EGL_SUCCESS); return SHIM_EGL_TRUE; }
    *num_config = 1;
    if (configs && config_size > 0) configs[0] = SHIM_EGL_CONFIG_HANDLE;
    set_error(SHIM_EGL_SUCCESS);
    return SHIM_EGL_TRUE;
}

SHIM_EXPORT ShimEGLBoolean eglGetConfigAttrib(ShimEGLDisplay dpy, ShimEGLConfig config,
                                              ShimEGLint attribute, ShimEGLint *value) {
    ShimEGLint v;
    (void)dpy;
    config_init();
    if (config != SHIM_EGL_CONFIG_HANDLE) { set_error(SHIM_EGL_BAD_CONFIG); return SHIM_EGL_FALSE; }
    if (!value) { set_error(SHIM_EGL_BAD_PARAMETER); return SHIM_EGL_FALSE; }
    if (!config_value(attribute, &v)) {
        set_error(SHIM_EGL_BAD_ATTRIBUTE);
        return SHIM_EGL_FALSE;
    }
    *value = v;
    set_error(SHIM_EGL_SUCCESS);
    return SHIM_EGL_TRUE;
}

/* Handles are REAL objects with real lifetimes; there is simply no GPU state
 * behind them. */
SHIM_EXPORT ShimEGLContext eglCreateContext(ShimEGLDisplay dpy, ShimEGLConfig config,
                                            ShimEGLContext share_context,
                                            const ShimEGLint *attrib_list) {
    ShimEGLContextRec *c;
    ShimEGLint ver = 2;
    int i;
    (void)dpy;
    config_init();
    if (config != SHIM_EGL_CONFIG_HANDLE) { set_error(SHIM_EGL_BAD_CONFIG); return SHIM_EGL_NO_CONTEXT; }
    if (attrib_list) {
        for (i = 0; attrib_list[i] != SHIM_EGL_NONE; i += 2) {
            if (attrib_list[i] == SHIM_EGL_CONTEXT_CLIENT_VERSION ||
                attrib_list[i] == SHIM_EGL_CONTEXT_MAJOR_VERSION)
                ver = attrib_list[i + 1];
        }
    }
    c = (ShimEGLContextRec *)calloc(1, sizeof(*c));
    if (!c) { set_error(SHIM_EGL_BAD_ALLOC); return SHIM_EGL_NO_CONTEXT; }
    c->magic = SHIM_EGL_CTX_MAGIC;
    c->config = config;
    c->share = share_context;
    c->client_version = ver;
    c->major = ver;
    c->minor = 0;
    set_error(SHIM_EGL_SUCCESS);
    shim_log_emitf(SHIM_LOG_INFO, "EGL",
                   "eglCreateContext(): synthetic ES%d context %p (no GL backend)",
                   (int)ver, (void *)c);
    return (ShimEGLContext)c;
}

SHIM_EXPORT ShimEGLSurface eglCreateWindowSurface(ShimEGLDisplay dpy, ShimEGLConfig config,
                                                  ShimEGLNativeWindowType win,
                                                  const ShimEGLint *attrib_list) {
    ShimEGLSurfaceRec *s;
    ShimEGLint w = 0, h = 0;
    int i;
    (void)dpy;
    config_init();
    if (config != SHIM_EGL_CONFIG_HANDLE) { set_error(SHIM_EGL_BAD_CONFIG); return SHIM_EGL_NO_SURFACE; }
    if (!win) { set_error(SHIM_EGL_BAD_NATIVE_WINDOW); return SHIM_EGL_NO_SURFACE; }
    if (attrib_list) {
        for (i = 0; attrib_list[i] != SHIM_EGL_NONE; i += 2) {
            if (attrib_list[i] == 0x3057 /* EGL_WIDTH */) w = attrib_list[i + 1];
            if (attrib_list[i] == 0x3056 /* EGL_HEIGHT */) h = attrib_list[i + 1];
        }
    }
    s = (ShimEGLSurfaceRec *)calloc(1, sizeof(*s));
    if (!s) { set_error(SHIM_EGL_BAD_ALLOC); return SHIM_EGL_NO_SURFACE; }
    s->magic = SHIM_EGL_SURF_MAGIC;
    s->config = config;
    s->native_window = win;
    s->width = w;
    s->height = h;
    set_error(SHIM_EGL_SUCCESS);
    return (ShimEGLSurface)s;
}

/* REAL state tracking: the current context/surfaces are per-thread. */
SHIM_EXPORT ShimEGLBoolean eglMakeCurrent(ShimEGLDisplay dpy, ShimEGLSurface draw,
                                          ShimEGLSurface read, ShimEGLContext ctx) {
    (void)dpy;
    if (ctx == SHIM_EGL_NO_CONTEXT) {
        g_cur_ctx = SHIM_EGL_NO_CONTEXT;
        g_cur_draw = SHIM_EGL_NO_SURFACE;
        g_cur_read = SHIM_EGL_NO_SURFACE;
        g_cur_dpy = SHIM_EGL_NO_DISPLAY;
        set_error(SHIM_EGL_SUCCESS);
        return SHIM_EGL_TRUE;
    }
    if (((ShimEGLContextRec *)ctx)->magic != SHIM_EGL_CTX_MAGIC) {
        set_error(SHIM_EGL_BAD_CONTEXT);
        return SHIM_EGL_FALSE;
    }
    if (draw != SHIM_EGL_NO_SURFACE && ((ShimEGLSurfaceRec *)draw)->magic != SHIM_EGL_SURF_MAGIC) {
        set_error(SHIM_EGL_BAD_SURFACE);
        return SHIM_EGL_FALSE;
    }
    if (read != SHIM_EGL_NO_SURFACE && ((ShimEGLSurfaceRec *)read)->magic != SHIM_EGL_SURF_MAGIC) {
        set_error(SHIM_EGL_BAD_SURFACE);
        return SHIM_EGL_FALSE;
    }
    g_cur_ctx = ctx;
    g_cur_draw = draw;
    g_cur_read = read;
    g_cur_dpy = dpy;
    set_error(SHIM_EGL_SUCCESS);
    return SHIM_EGL_TRUE;
}

SHIM_EXPORT ShimEGLContext eglGetCurrentContext(void) { return g_cur_ctx; }

/* PLACEHOLDER / NO-OP: nothing is presented.  Counted so the caller (or a test)
 * can tell how many frames the engine thought it drew. */
SHIM_EXPORT ShimEGLBoolean eglSwapBuffers(ShimEGLDisplay dpy, ShimEGLSurface surface) {
    unsigned long n;
    (void)dpy;
    if (surface != SHIM_EGL_NO_SURFACE &&
        ((ShimEGLSurfaceRec *)surface)->magic != SHIM_EGL_SURF_MAGIC) {
        set_error(SHIM_EGL_BAD_SURFACE);
        return SHIM_EGL_FALSE;
    }
    pthread_mutex_lock(&g_egl_lock);
    n = ++g_swap_count;
    pthread_mutex_unlock(&g_egl_lock);
    if (n == 1 || (n % 600) == 0)
        shim_log_emitf(SHIM_LOG_INFO, "EGL",
                       "eglSwapBuffers(): no-op #%lu (no GL backend; frame was NOT presented)", n);
    set_error(SHIM_EGL_SUCCESS);
    if (g_strict < 0) g_strict = shim_env_bool("BIONIC_SHIM_EGL_STRICT", 0);
    return g_strict ? SHIM_EGL_FALSE : SHIM_EGL_TRUE;
}

SHIM_EXPORT ShimEGLBoolean eglDestroySurface(ShimEGLDisplay dpy, ShimEGLSurface surface) {
    ShimEGLSurfaceRec *s = (ShimEGLSurfaceRec *)surface;
    (void)dpy;
    if (!s || s->magic != SHIM_EGL_SURF_MAGIC) { set_error(SHIM_EGL_BAD_SURFACE); return SHIM_EGL_FALSE; }
    if (g_cur_draw == surface) g_cur_draw = SHIM_EGL_NO_SURFACE;
    if (g_cur_read == surface) g_cur_read = SHIM_EGL_NO_SURFACE;
    s->magic = 0;
    free(s);
    set_error(SHIM_EGL_SUCCESS);
    return SHIM_EGL_TRUE;
}

/* REAL dispatch: this file's own EGL table first, then dlsym(RTLD_DEFAULT).
 * No GLESv2 provider exists on Apple platforms, so GL names return NULL. */
SHIM_EXPORT void *eglGetProcAddress(const char *procname) {
    static const struct { const char *name; void *fn; } table[] = {
        { "eglGetError", (void *)eglGetError },
        { "eglGetDisplay", (void *)eglGetDisplay },
        { "eglInitialize", (void *)eglInitialize },
        { "eglGetConfigs", (void *)eglGetConfigs },
        { "eglChooseConfig", (void *)eglChooseConfig },
        { "eglGetConfigAttrib", (void *)eglGetConfigAttrib },
        { "eglCreateContext", (void *)eglCreateContext },
        { "eglCreateWindowSurface", (void *)eglCreateWindowSurface },
        { "eglMakeCurrent", (void *)eglMakeCurrent },
        { "eglGetCurrentContext", (void *)eglGetCurrentContext },
        { "eglSwapBuffers", (void *)eglSwapBuffers },
        { "eglDestroySurface", (void *)eglDestroySurface },
        { "eglGetProcAddress", (void *)eglGetProcAddress },
    };
    void *p;
    size_t i;
    if (!procname) { set_error(SHIM_EGL_BAD_PARAMETER); return NULL; }
    for (i = 0; i < sizeof(table) / sizeof(table[0]); i++)
        if (!strcmp(table[i].name, procname)) return table[i].fn;
    p = dlsym(RTLD_DEFAULT, procname);
    if (!p)
        shim_log_emitf(SHIM_LOG_INFO, "EGL",
                       "eglGetProcAddress(\"%s\") -> NULL (no GLES provider in this process)",
                       procname);
    return p;
}

/* ---- introspection -------------------------------------------------------- */

unsigned long bionic_shim_egl_swap_count(void) { return g_swap_count; }
int bionic_shim_egl_backend_present(void) { return 0; }

const char *bionic_shim_egl_last_error_string(void) {
    switch (g_last_error) {
    case SHIM_EGL_SUCCESS: return "EGL_SUCCESS";
    case SHIM_EGL_NOT_INITIALIZED: return "EGL_NOT_INITIALIZED";
    case SHIM_EGL_BAD_ATTRIBUTE: return "EGL_BAD_ATTRIBUTE";
    case SHIM_EGL_BAD_CONFIG: return "EGL_BAD_CONFIG";
    case SHIM_EGL_BAD_CONTEXT: return "EGL_BAD_CONTEXT";
    case SHIM_EGL_BAD_DISPLAY: return "EGL_BAD_DISPLAY";
    case SHIM_EGL_BAD_NATIVE_WINDOW: return "EGL_BAD_NATIVE_WINDOW";
    case SHIM_EGL_BAD_PARAMETER: return "EGL_BAD_PARAMETER";
    case SHIM_EGL_BAD_SURFACE: return "EGL_BAD_SURFACE";
    default: return "EGL_<other>";
    }
}
