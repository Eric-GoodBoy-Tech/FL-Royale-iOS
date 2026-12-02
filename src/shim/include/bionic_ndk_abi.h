/*
 * bionic_ndk_abi.h -- the 46 symbols exactly as the Android NDK declares them.
 *
 * This header is documentation + a compile-time ABI check: the self-test
 * includes it so that a signature drift between this shim and the NDK headers
 * fails the build instead of corrupting the engine at run time.
 *
 * Sources: bionic's <android/log.h>, <android/asset_manager.h>,
 * <android/native_window.h>, <EGL/egl.h>, <dlfcn.h>, <errno.h>, <fcntl.h>,
 * <unistd.h>, <sys/mman.h>, <sys/epoll.h>, <sys/eventfd.h>,
 * <sys/system_properties.h>, <pthread.h>, <math.h>.
 */
#ifndef BIONIC_NDK_ABI_H
#define BIONIC_NDK_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- EGL (EGL/egl.h) ---------------- */
typedef void *EGLDisplay;
typedef void *EGLSurface;
typedef void *EGLContext;
typedef void *EGLConfig;
typedef void *EGLNativeDisplayType;
typedef void *EGLNativeWindowType;
typedef int32_t EGLint;
typedef uint32_t EGLBoolean;
typedef uint32_t EGLenum;

EGLDisplay eglGetDisplay(EGLNativeDisplayType display_id);
EGLBoolean eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor);
EGLBoolean eglGetConfigs(EGLDisplay dpy, EGLConfig *configs, EGLint config_size, EGLint *num_config);
EGLBoolean eglChooseConfig(EGLDisplay dpy, const EGLint *attrib_list, EGLConfig *configs,
                           EGLint config_size, EGLint *num_config);
EGLBoolean eglGetConfigAttrib(EGLDisplay dpy, EGLConfig config, EGLint attribute, EGLint *value);
EGLContext eglCreateContext(EGLDisplay dpy, EGLConfig config, EGLContext share_context,
                            const EGLint *attrib_list);
EGLSurface eglCreateWindowSurface(EGLDisplay dpy, EGLConfig config, EGLNativeWindowType win,
                                  const EGLint *attrib_list);
EGLBoolean eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx);
EGLContext eglGetCurrentContext(void);
EGLBoolean eglSwapBuffers(EGLDisplay dpy, EGLSurface surface);
EGLBoolean eglDestroySurface(EGLDisplay dpy, EGLSurface surface);
EGLint eglGetError(void);
void *eglGetProcAddress(const char *procname);

/* ---------------- AAsset (android/asset_manager.h) ---------------- */
typedef struct AAssetManager AAssetManager;
typedef struct AAsset AAsset;

#define AASSET_MODE_UNKNOWN   0
#define AASSET_MODE_RANDOM    1
#define AASSET_MODE_STREAMING 2
#define AASSET_MODE_BUFFER    3

AAssetManager *AAssetManager_fromJava(void *env, void *assetManager);
AAsset *AAssetManager_open(AAssetManager *mgr, const char *filename, int mode);
int AAsset_openFileDescriptor64(AAsset *asset, int64_t *outStart, int64_t *outLength);
int AAsset_read(AAsset *asset, void *buf, size_t count);
void AAsset_close(AAsset *asset);
int64_t AAsset_seek64(AAsset *asset, int64_t offset, int whence);
int64_t AAsset_getLength(AAsset *asset);           /* off_t == 64-bit on arm64 */
int64_t AAsset_getLength64(AAsset *asset);
int64_t AAsset_getRemainingLength64(AAsset *asset);

/* ---------------- ANativeWindow (android/native_window.h) ---------------- */
typedef struct ANativeWindow ANativeWindow;
ANativeWindow *ANativeWindow_fromSurface(void *env, void *surface);
void ANativeWindow_release(ANativeWindow *window);

/* ---------------- android/log.h ---------------- */
int __android_log_print(int prio, const char *tag, const char *fmt, ...);
int __android_log_write(int prio, const char *tag, const char *text);

/* ---------------- bionic libc/libm extras ---------------- */
int *__errno(void);
unsigned long getauxval(unsigned long type);
int dl_iterate_phdr(int (*callback)(void *info, size_t size, void *data), void *data);
int pthread_condattr_setclock(void *attr, int clock_id);
void sincosf(float x, float *sin_out, float *cos_out);
int64_t lseek64(int fd, int64_t offset, int whence);
int __open_2(const char *pathname, int flags);
int64_t __read_chk(int fd, void *buf, size_t count, size_t buf_size);
char *__strchr_chk(const char *s, int c, size_t n);
char *__strrchr_chk(const char *s, int c, size_t n);
size_t __strlen_chk(const char *s, size_t n);
char *__strncpy_chk2(char *dest, const char *src, size_t n, size_t dest_len, size_t src_len);
int gettid(void);
int __system_property_get(const char *name, char *value);
void *mremap(void *old_address, size_t old_size, size_t new_size, int flags, ...);
int epoll_create(int size);
int epoll_create1(int flags);
int epoll_ctl(int epfd, int op, int fd, void *event);
int epoll_wait(int epfd, void *events, int maxevents, int timeout);
int eventfd(unsigned int initval, int flags);

#ifdef __cplusplus
}
#endif
#endif /* BIONIC_NDK_ABI_H */
