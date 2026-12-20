// flai_boot.m — G7 DEVICE host-bootstrap injection dylib (`libflai_boot.dylib`).
//
// WHY THIS EXISTS
// ---------------
// On the macCatalyst candidate the AI stack is booted by a *self-made host*
// (artifacts/g7-maccatalyst-001/src/nr_host.m: its `main()` dlopens the probe,
// registers the builtin modules, initialises CPython and runs `g7_boot`).  On the
// DEVICE the main executable is the *original client* `Nulls Royale`, which cannot
// be recompiled and has no AI init path (docs/campaign/g7-device-runbook.md §7.2).  This
// dylib is therefore the "host bootstrap injection": the client loads it through
// its OWN LC_LOAD_DYLIB (@loader_path/Frameworks/libflai_boot.dylib) and a Darwin
// library constructor runs the same boot sequence nr_host.m runs from main(),
// aligned with the probe's engine-attach timing.
//
// CONSTRUCTOR SEQUENCE (each step cites the proven implementation it mirrors)
// -------------------------------------------------------------------------
//   0. probe control surface: dlsym `crprobe_ios_bootstrap` / `_server_port` /
//      `_engine_attached` / `_protocol_version` and observe them
//      (nr_host.m:69-97; probe_bootstrap.cpp:108-132).  Idempotent (pthread_once).
//   1. FLHostRegisterBuiltinModules() BEFORE any Py init
//      (flai_host_bootstrap.m:37; docs/campaign/g7-platform-runtime-plan.md §5.2 #1-2)
//      -> registers `_flort` (libflai_ios.dylib) and `_flai_runtime`
//      (lib_flai_runtime.dylib) via PyImport_AppendInittab.
//   2. CPython init, isolated config, home = <bundle>/python
//      (nr_host.m:105-138).
//   3. site.addsitedir(<bundle>/app_packages); sys.path.insert(0, <bundle>/app);
//      chdir(<bundle>/app)                                            (nr_host.m:140-171)
//   4. construct + inject `runtime` / `log`
//      (flai_host_bootstrap.m:72/91 FLHostCreateRuntime/FLHostCreateLog).
//      control_protocol=1 + port = crprobe_ios_server_port() so the runner talks
//      to the in-process probe control server (FLPlatformRuntime.mm:487).
//   5. import `_flort` and preload `general` with its staged schema and binding.
//   6. emit `G7_BOOT_JSON {…}` + `G7_READY` / `G7_NOT_READY` after checking
//      the Python stack and the pinned model inventory for this build.
//   7. deferred, attach-aligned: when `crprobe_ios_engine_attached()==1` (or within
//      G7_BOOT_ATTACH_TIMEOUT_MS) and the caller opted in with G7_BOOT_RUN_MATCH=1,
//      call FLHostRunDeviceMatch (flai_host_bootstrap.m:98) and emit
//      `G7_BOOT_MATCH {…}` + `G7_MATCH_READY` / `G7_MATCH_NOT_READY`.
//
// FAIL-CLOSED (never fabricates engine data)
// ------------------------------------------
// Every missing prerequisite (probe absent, builtin registration fails, CPython
// init fails, ORT model missing, runtime/log nil) is recorded in the JSON `errors`
// map and the boot stops at the matching step; `G7_READY` is emitted only when the
// full stack is present. The diagnostic match path runs only on an
// explicit opt-in AND a real attached engine; otherwise it reports NOT_READY with
// the reason — it never returns a synthetic frame/decision.
//
// Boundary: this file writes NOTHING outside the process; no sudo, no downloads,
// no signing, no network.

#import <Foundation/Foundation.h>

#import <dispatch/dispatch.h>
#include <Python.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
#include <mach-o/dyld.h>
#include <sys/stat.h>

#include "model_identity_generated.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

// ---- lib_flai_host.dylib (host scaffold; C linkage) -----------------------
extern int FLHostRegisterBuiltinModules(void);
extern int FLHostLoadOrt(const char *modelPath, const char *schemaJSON, const char *bindingJSON);
extern int FLHostLoadOrtFromFile(const char *modelPath, const char *schemaJSON,
                                 const char *bindingJSON, const char *aiID);
extern int FLHostSessionBindHost(PyObject *runtime, PyObject *log, const char *appDir);
extern int FLHostSessionBindRunnerPins(const char *appDir);
extern PyObject *FLHostCreateRuntime(const char *bindingJSON, int useControlProtocol, unsigned short port);
extern PyObject *FLHostCreateLog(void);
extern char *FLHostRunDeviceMatch(long long generation, const char *schemaJSON, const char *matchJSON,
                                  PyObject *runtime, PyObject *log);
extern void FLHostSessionStageBootFixture(PyObject *runtime, void (^completion)(int));

// ---- libcrprobe_ios.dylib exported control surface (probe_bootstrap.h) -----
typedef int (*CRProbeBootstrapFn)(void);
typedef int (*CRProbeServerPortFn)(void);
typedef int (*CRProbeEngineAttachedFn)(void);
typedef const char *(*CRProbeProtocolVersionFn)(void);

// ---------------------------------------------------------------------------
// Facts observed at boot, and the one-shot state.
// ---------------------------------------------------------------------------
typedef struct {
    int probe_loaded;
    int probe_rc;
    int probe_port;
    int probe_attached;
    const char *probe_protocol;   // points at the probe's static string (no free)
    int builtin_rc;
    int runtime_ok;
    int log_ok;
    int ort_loaded;
    const char *ort_version;      // strdup'd (never freed; single boot)
    int boot_fixture_rc;          // CU-000244: real boot fixture staged (0=ok, <0=fail-closed)
    int runner_pins_rc;           // CU-000226 parent input: runner identity pins bound (0=ok)
} boot_facts;

static boot_facts g_facts;

static PyObject *g_runtime = NULL;
static PyObject *g_log = NULL;
static char *g_schema_json = NULL;
static char *g_binding_json = NULL;
static char *g_match_json = NULL;
static long long g_generation = 1;
static int g_attached_seen = 0;
static int g_ready = 0;

static char g_app_dir[PATH_MAX];
static char g_frameworks_dir[PATH_MAX];
static char g_status_json[8192];

// ---------------------------------------------------------------------------
// Tiny append-only string buffer (manual JSON; no Python needed on the failure
// path, so a G7_BOOT_JSON line is always produced).
// ---------------------------------------------------------------------------
typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} sbuf;

static void sb_init(sbuf *sb, size_t cap) {
    sb->buf = (char *)malloc(cap);
    sb->cap = cap;
    sb->len = 0;
    if (sb->buf) sb->buf[0] = '\0';
}

static void sb_puts(sbuf *sb, const char *s) {
    if (sb->buf == NULL || s == NULL) return;
    size_t n = strlen(s);
    if (sb->len + n + 1 > sb->cap) return;   // truncate; never overflow
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
}

static void sb_printf(sbuf *sb, const char *fmt, ...) {
    if (sb->buf == NULL) return;
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    sb_puts(sb, tmp);
}

static void sb_field_str(sbuf *sb, const char *key, const char *val, int *first) {
    sb_puts(sb, *first ? "" : ", ");
    sb_printf(sb, "\"%s\": ", key);
    if (val == NULL) { sb_puts(sb, "null"); }
    else { sb_puts(sb, "\""); sb_puts(sb, val); sb_puts(sb, "\""); }
    *first = 0;
}

static void sb_field_int(sbuf *sb, const char *key, long long val, int *first) {
    sb_puts(sb, *first ? "" : ", ");
    sb_printf(sb, "\"%s\": %lld", key, val);
    *first = 0;
}

static void sb_field_bool(sbuf *sb, const char *key, int val, int *first) {
    sb_puts(sb, *first ? "" : ", ");
    sb_printf(sb, "\"%s\": %s", key, val ? "true" : "false");
    *first = 0;
}

// ---- fd 2 line writer (mirrors g7_boot.py's os.write(2, …)) ----------------
static void write_fd2(const char *line) {
    if (line == NULL) return;
    ssize_t ignored = write(2, line, strlen(line));
    (void)ignored;
}

static void emit_json_line(const char *prefix, const char *json) {
    char line[8700];
    snprintf(line, sizeof(line), "%s %s\n", prefix, json);
    write_fd2(line);
    fprintf(stderr, "%s %s\n", prefix, json);
}

static void emit_marker(const char *marker) {
    char line[64];
    snprintf(line, sizeof(line), "%s\n", marker);
    write_fd2(line);
    fprintf(stderr, "%s\n", marker);
}

// ---------------------------------------------------------------------------
// Small helpers.
// ---------------------------------------------------------------------------
static int file_exists(const char *path) {
    return path != NULL && access(path, F_OK) == 0;
}

static char *read_file(const char *path) {
    if (path == NULL) return NULL;
    FILE *fh = fopen(path, "rb");
    if (fh == NULL) return NULL;
    if (fseek(fh, 0, SEEK_END) != 0) { fclose(fh); return NULL; }
    long size = ftell(fh);
    if (size < 0) { fclose(fh); return NULL; }
    rewind(fh);
    char *text = (char *)malloc((size_t)size + 1);
    if (text == NULL) { fclose(fh); return NULL; }
    size_t got = fread(text, 1, (size_t)size, fh);
    fclose(fh);
    text[got] = '\0';
    return text;
}

static int path_join(char *out, size_t cap, const char *dir, const char *leaf) {
    int wrote = snprintf(out, cap, "%s/%s", dir, leaf);
    return wrote > 0 && (size_t)wrote < cap;
}

// Resolve <NR.app> and <NR.app/Frameworks> from the main executable path.
static void resolve_paths(void) {
    char exe[PATH_MAX];
    uint32_t size = (uint32_t)sizeof(exe);
    g_app_dir[0] = '\0';
    g_frameworks_dir[0] = '\0';
    if (_NSGetExecutablePath(exe, &size) != 0) return;
    char resolved[PATH_MAX];
    if (realpath(exe, resolved) == NULL) {
        snprintf(resolved, sizeof(resolved), "%s", exe);
    }
    char *slash = strrchr(resolved, '/');
    if (slash == NULL) return;
    *slash = '\0';
    snprintf(g_app_dir, sizeof(g_app_dir), "%s", resolved);
    path_join(g_frameworks_dir, sizeof(g_frameworks_dir), g_app_dir, "Frameworks");
}

// ---------------------------------------------------------------------------
// Step 0 — probe control surface (idempotent; observe, do not require).
// ---------------------------------------------------------------------------
static void observe_probe(void) {
    g_facts.runner_pins_rc = -2;   // not bound yet
    g_facts.probe_loaded = 0;
    g_facts.probe_rc = -1;
    g_facts.probe_port = -1;
    g_facts.probe_attached = -1;
    g_facts.probe_protocol = "";

    // RTLD_DEFAULT sees the probe because the client loads it via LC_LOAD_DYLIB
    // (runbook §4 ⑧); fall back to an explicit dlopen of the bundle sibling.
    CRProbeBootstrapFn boot = (CRProbeBootstrapFn)dlsym(RTLD_DEFAULT, "crprobe_ios_bootstrap");
    if (boot == NULL) {
        char p[PATH_MAX];
        if (path_join(p, sizeof(p), g_frameworks_dir, "libcrprobe_ios.dylib")) {
            void *handle = dlopen(p, RTLD_NOW | RTLD_LOCAL);
            if (handle != NULL) {
                boot = (CRProbeBootstrapFn)dlsym(handle, "crprobe_ios_bootstrap");
            }
        }
    }
    if (boot == NULL) return;   // probe not present -> fail-closed later

    g_facts.probe_loaded = 1;
    g_facts.probe_rc = boot();   // pthread_once inside the probe: safe to call again

    CRProbeServerPortFn portf = (CRProbeServerPortFn)dlsym(RTLD_DEFAULT, "crprobe_ios_server_port");
    CRProbeEngineAttachedFn attf = (CRProbeEngineAttachedFn)dlsym(RTLD_DEFAULT, "crprobe_ios_engine_attached");
    CRProbeProtocolVersionFn pvf = (CRProbeProtocolVersionFn)dlsym(RTLD_DEFAULT, "crprobe_ios_protocol_version");
    if (portf != NULL) g_facts.probe_port = portf();
    if (attf != NULL) g_facts.probe_attached = attf();
    if (pvf != NULL && pvf() != NULL) g_facts.probe_protocol = pvf();
    g_attached_seen = (g_facts.probe_attached == 1);
}

static int probe_engine_attached(void) {
    CRProbeEngineAttachedFn attf = (CRProbeEngineAttachedFn)dlsym(RTLD_DEFAULT, "crprobe_ios_engine_attached");
    if (attf == NULL) return 0;
    return attf() ? 1 : 0;
}

// ---------------------------------------------------------------------------
// Step 3 — site.addsitedir(app_packages) + sys.path.insert(0, app) + chdir(app).
// ---------------------------------------------------------------------------
static void configure_sys_path(void) {
    char app_packages[PATH_MAX];
    char app[PATH_MAX];
    path_join(app_packages, sizeof(app_packages), g_app_dir, "app_packages");
    path_join(app, sizeof(app), g_app_dir, "app");

    PyObject *site = PyImport_ImportModule("site");
    if (site != NULL) {
        PyObject *addsitedir = PyObject_GetAttrString(site, "addsitedir");
        if (addsitedir != NULL && PyCallable_Check(addsitedir)) {
            PyObject *args = Py_BuildValue("(s)", app_packages);
            PyObject *r = PyObject_CallObject(addsitedir, args);
            Py_XDECREF(r);
            Py_XDECREF(args);
        }
        Py_XDECREF(addsitedir);
        Py_DECREF(site);
    } else {
        PyErr_Clear();
    }
    PyObject *sys = PyImport_ImportModule("sys");
    if (sys != NULL) {
        PyObject *path = PyObject_GetAttrString(sys, "path");
        if (path != NULL) {
            PyObject *p = PyUnicode_FromString(app);
            PyList_Insert(path, 0, p);
            Py_XDECREF(p);
        }
        Py_XDECREF(path);
        Py_DECREF(sys);
    } else {
        PyErr_Clear();
    }
    if (chdir(app) != 0) {
        fprintf(stderr, "[flai-boot] WARNING: chdir(%s) failed\n", app);
    }
}

// ---------------------------------------------------------------------------
// Steps 4/5 — construct runtime/log and load the ORT session.
// ---------------------------------------------------------------------------
static void construct_runtime_and_log(void) {
    unsigned short port = 0;
    if (g_facts.probe_port > 0 && g_facts.probe_port < 65536) {
        port = (unsigned short)g_facts.probe_port;
    }
    // control_protocol=1 + the probe's bound port: the runner speaks
    // cr-native-control.v1 to the in-process probe control server
    // (flai_runtime_module.m:90; FLPlatformRuntime.mm:487).  With no probe the
    // runtime still constructs, but its runner fails closed (stub).
    g_runtime = FLHostCreateRuntime(g_binding_json, g_facts.probe_loaded ? 1 : 0, port);
    g_log = FLHostCreateLog();
    g_facts.runtime_ok = (g_runtime != NULL);
    g_facts.log_ok = (g_log != NULL);
}

static void load_ort_session(void) {
    char model[PATH_MAX], schema_path[PATH_MAX], binding_path[PATH_MAX];
    path_join(model, sizeof(model), g_app_dir,
              "firstlight/v4_general_fullshape_uint8_embedded.onnx");
    path_join(schema_path, sizeof(schema_path), g_app_dir,
              "firstlight/production_tensor_schema_uint8.json");
    path_join(binding_path, sizeof(binding_path), g_app_dir,
              "firstlight/binding_fullshape_uint8.json");
    if (!file_exists(model) || !file_exists(schema_path) || !file_exists(binding_path)) return;

    g_schema_json = read_file(schema_path);
    g_binding_json = read_file(binding_path);
    if (g_schema_json == NULL || g_binding_json == NULL) return;

    PyObject *flort = PyImport_ImportModule("_flort");
    if (flort == NULL) { PyErr_Print(); return; }
    PyObject *version = PyObject_GetAttrString(flort, "version");
    if (version != NULL && PyUnicode_Check(version)) {
        const char *utf8 = PyUnicode_AsUTF8(version);
        if (utf8 != NULL) g_facts.ort_version = strdup(utf8);
    }
    Py_XDECREF(version);
    Py_DECREF(flort);

    // GameOrtBootstrap.start(context) -> setModel(context, "general",
    // ModelSpec.general()): the product preloads the general policy under its
    // ai id. The battle picker loads each selected policy with its catalog ABI.
    if (FLHostLoadOrtFromFile(model, g_schema_json, g_binding_json, "general") == 0) {
        g_facts.ort_loaded = 1;
    }
}

// ---------------------------------------------------------------------------
// Device readiness uses the model pins carried by this build.
// ---------------------------------------------------------------------------
static int staged_models_ready(const char *directory) {
    char path[PATH_MAX];
    for (size_t index = 0; index < kFLAIModelIdentityCount; ++index) {
        struct stat info;
        const char *artifact = kFLAIModelIdentities[index].artifact;
        if (!path_join(path, sizeof(path), directory, artifact) ||
            stat(path, &info) != 0 || !S_ISREG(info.st_mode)) return 0;
    }
    return 1;
}

static int stack_ready(void) {
    char stdlib[PATH_MAX], payload[PATH_MAX], framework[PATH_MAX], firstlight[PATH_MAX];
    path_join(framework, sizeof(framework), g_frameworks_dir, "Python.framework/Python");
    path_join(stdlib, sizeof(stdlib), g_app_dir, "python/lib/python3.12");
    path_join(payload, sizeof(payload), g_app_dir, "app/mobile_fair_app.py");
    path_join(firstlight, sizeof(firstlight), g_app_dir, "firstlight");

    int framework_ok = file_exists(framework);
    int stdlib_ok = (access(stdlib, F_OK) == 0);
    int payload_ok = file_exists(payload);
    int numpy_ok = 0;

    PyObject *numpy = PyImport_ImportModule("numpy");
    if (numpy != NULL) { numpy_ok = 1; Py_DECREF(numpy); }
    else { PyErr_Clear(); }

    return framework_ok && stdlib_ok && numpy_ok && payload_ok && staged_models_ready(firstlight) &&
           g_facts.ort_loaded && (g_runtime != NULL && g_log != NULL);
}

static void build_status_json(char *out, size_t cap, int ready) {
    sbuf sb;
    sb_init(&sb, cap);
    int first = 1;
    sb_puts(&sb, "{");
    sb_field_str(&sb, "boot", "libflai_boot", &first);
    sb_field_str(&sb, "app", g_app_dir, &first);
    sb_field_str(&sb, "frameworks", g_frameworks_dir, &first);
    sb_field_str(&sb, "python", Py_IsInitialized() ? Py_GetVersion() : NULL, &first);
    sb_field_bool(&sb, "py_initialized", Py_IsInitialized(), &first);
    sb_field_int(&sb, "builtin_rc", g_facts.builtin_rc, &first);
    sb_field_bool(&sb, "runtime", g_facts.runtime_ok, &first);
    sb_field_bool(&sb, "log", g_facts.log_ok, &first);
    sb_field_bool(&sb, "ort_loaded", g_facts.ort_loaded, &first);
    sb_field_str(&sb, "ort_version", g_facts.ort_version, &first);
    sb_field_int(&sb, "boot_fixture_rc", g_facts.boot_fixture_rc, &first);
    sb_field_int(&sb, "runner_pins_rc", g_facts.runner_pins_rc, &first);
    sb_field_bool(&sb, "ok", ready, &first);
    sb_puts(&sb, ", \"probe\": {");
    int pf = 1;
    sb_field_bool(&sb, "loaded", g_facts.probe_loaded, &pf);
    sb_field_int(&sb, "rc", g_facts.probe_rc, &pf);
    sb_field_int(&sb, "port", g_facts.probe_port, &pf);
    sb_field_int(&sb, "engine_attached", g_facts.probe_attached, &pf);
    sb_field_str(&sb, "protocol", g_facts.probe_protocol, &pf);
    sb_puts(&sb, "}");
    sb_puts(&sb, "}");
    if (sb.buf != NULL) {
        snprintf(out, cap, "%s", sb.buf);
        free(sb.buf);
    } else {
        snprintf(out, cap, "{\"boot\": \"libflai_boot\", \"ok\": false}");
    }
}

// ---------------------------------------------------------------------------
// Step 7 — attach-aligned device match (opt-in, fail-closed).
// ---------------------------------------------------------------------------
static void run_device_match_once(void) {
    if (g_match_json == NULL) {
        emit_json_line("G7_BOOT_MATCH", "{\"ok\": false, \"reason\": \"G7_BOOT_MATCH_JSON not provided\"}");
        emit_marker("G7_MATCH_NOT_READY");
        return;
    }
    if (g_runtime == NULL || g_log == NULL) {
        emit_json_line("G7_BOOT_MATCH", "{\"ok\": false, \"reason\": \"runtime/log unavailable\"}");
        emit_marker("G7_MATCH_NOT_READY");
        return;
    }
    PyGILState_STATE gil = PyGILState_Ensure();
    char *result = FLHostRunDeviceMatch(g_generation, g_schema_json, g_match_json, g_runtime, g_log);
    PyGILState_Release(gil);
    if (result != NULL) {
        emit_json_line("G7_BOOT_MATCH", result);
        emit_marker("G7_MATCH_READY");
        free(result);
    } else {
        emit_json_line("G7_BOOT_MATCH",
                       "{\"ok\": false, \"reason\": \"run_device_match returned NULL (fail-closed)\"}");
        emit_marker("G7_MATCH_NOT_READY");
    }
}

static void *match_thread_main(void *arg) {
    (void)arg;
    long timeout_ms = 60000;
    const char *env = getenv("G7_BOOT_ATTACH_TIMEOUT_MS");
    if (env != NULL && *env != '\0') {
        long parsed = strtol(env, NULL, 10);
        if (parsed >= 0 && parsed <= 600000) timeout_ms = parsed;
    }
    const long step_ms = 250;
    long waited = 0;
    @autoreleasepool {
        while (waited <= timeout_ms) {
            if (probe_engine_attached()) { g_attached_seen = 1; break; }
            usleep((useconds_t)(step_ms * 1000));
            waited += step_ms;
        }
    }
    if (g_attached_seen) {
        run_device_match_once();
    } else {
        emit_json_line("G7_BOOT_MATCH",
                       "{\"ok\": false, \"reason\": \"engine not attached before timeout\"}");
        emit_marker("G7_MATCH_NOT_READY");
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// Exported control hooks (for a harness / the probe control protocol).
// ---------------------------------------------------------------------------
__attribute__((visibility("default"))) int flai_boot_ready(void);
__attribute__((visibility("default"))) const char *flai_boot_status_json(void);
__attribute__((visibility("default"))) int flai_boot_run_match_now(long long generation);

int flai_boot_ready(void) {
    return g_ready ? 1 : 0;
}

const char *flai_boot_status_json(void) {
    return g_status_json[0] != '\0' ? g_status_json : "{\"boot\": \"libflai_boot\", \"ok\": false}";
}

int flai_boot_run_match_now(long long generation) {
    if (!probe_engine_attached()) {
        emit_marker("G7_MATCH_NOT_READY");
        return -1;
    }
    g_generation = generation > 0 ? generation : g_generation;
    g_attached_seen = 1;
    run_device_match_once();   // acquires/releases the GIL internally
    return 0;
}

// ---------------------------------------------------------------------------
// GIL ownership period.
//
// The constructor holds the initialising thread's GIL through CPython init and
// the whole construction phase (every Python C-API call above needs it) and
// releases it exactly once on every normal exit after initialisation.  The
// release is idempotent so a re-entered constructor cannot release twice.  A
// failure before CPython init returns without touching the GIL: that thread
// never held it in this run.  Deferred users are different threads or turns:
// the main-queue boot fixture and the opt-in watcher acquire with
// PyGILState_Ensure and release symmetrically.
// ---------------------------------------------------------------------------
static int g_gil_released = 0;

static void boot_release_gil(void) {
    if (g_gil_released || !Py_IsInitialized()) return;
    g_gil_released = 1;
    PyEval_SaveThread();
}

// ---------------------------------------------------------------------------
// Constructor — the whole boot.
// ---------------------------------------------------------------------------
__attribute__((constructor)) static void flai_boot_constructor(void) {
    @autoreleasepool {
        memset(&g_facts, 0, sizeof(g_facts));
        resolve_paths();
        fprintf(stderr, "[flai-boot] app=%s frameworks=%s\n", g_app_dir, g_frameworks_dir);

        // 0. probe control surface (observe + ensure idempotent bootstrap)
        observe_probe();
        fprintf(stderr, "[flai-boot] probe loaded=%d rc=%d port=%d attached=%d protocol=%s\n",
                g_facts.probe_loaded, g_facts.probe_rc, g_facts.probe_port, g_facts.probe_attached,
                g_facts.probe_protocol[0] ? g_facts.probe_protocol : "(none)");

        // 1. register builtin modules BEFORE Py init
        if (Py_IsInitialized()) {
            g_facts.builtin_rc = -2;   // inittab already missed its window
            fprintf(stderr, "[flai-boot] WARNING: CPython already initialised; inittab window missed\n");
        } else {
            g_facts.builtin_rc = FLHostRegisterBuiltinModules();
        }
        if (g_facts.builtin_rc != 0) {
            snprintf(g_status_json, sizeof(g_status_json),
                     "{\"boot\": \"libflai_boot\", \"ok\": false, \"builtin_rc\": %d}", g_facts.builtin_rc);
            emit_json_line("G7_BOOT_JSON", g_status_json);
            emit_marker("G7_NOT_READY");
            return;
        }

        // 2. CPython init (isolated; home = <bundle>/python)
        char home[PATH_MAX];
        path_join(home, sizeof(home), g_app_dir, "python");
        PyStatus status;
        PyPreConfig preconfig;
        PyConfig config;
        PyPreConfig_InitIsolatedConfig(&preconfig);
        PyConfig_InitIsolatedConfig(&config);
        preconfig.utf8_mode = 1;
        config.buffered_stdio = 0;
        config.write_bytecode = 0;          // the bundle is signed; do not write bytecode
        config.install_signal_handlers = 0; // the client owns signal handling

        status = Py_PreInitialize(&preconfig);
        if (PyStatus_Exception(status)) {
            fprintf(stderr, "[flai-boot] pre-init failed: %s\n", status.err_msg ? status.err_msg : "(no message)");
            emit_marker("G7_NOT_READY");
            return;
        }
        wchar_t *whome = Py_DecodeLocale(home, NULL);
        status = PyConfig_SetString(&config, &config.home, whome);
        PyMem_RawFree(whome);
        if (PyStatus_Exception(status)) {
            fprintf(stderr, "[flai-boot] set home failed: %s\n", status.err_msg ? status.err_msg : "(no message)");
            emit_marker("G7_NOT_READY");
            return;
        }
        status = PyConfig_Read(&config);
        if (PyStatus_Exception(status)) {
            fprintf(stderr, "[flai-boot] config read failed: %s\n", status.err_msg ? status.err_msg : "(no message)");
            emit_marker("G7_NOT_READY");
            return;
        }
        status = Py_InitializeFromConfig(&config);
        if (PyStatus_Exception(status)) {
            fprintf(stderr, "[flai-boot] initialize failed: %s\n", status.err_msg ? status.err_msg : "(no message)");
            emit_marker("G7_NOT_READY");
            return;
        }

        // 3. sys.path + chdir
        configure_sys_path();

        // 4. runtime / log  (construct + inject)
        construct_runtime_and_log();

        // 5. ORT session
        load_ort_session();

        // 5a. Host wiring before the first frame (LocalBattleRuntime.start's
        // worker/policy setup): the battle worker gets the injected runtime/log
        // and the bundle directory, and the cold-clone admission gets the
        // product's pinned runner identity. Both are fail-closed: a missing pin
        // record leaves the admission blocked, and the worker reports through
        // the observer if a match ever arrives unconfigured.
        if (g_runtime != NULL) {
            FLHostSessionBindHost(g_runtime, g_log, g_app_dir);
            g_facts.runner_pins_rc = FLHostSessionBindRunnerPins(g_app_dir);
        }

        // 5b. CU-000244: the host worker delivers the generated Home fixture.
        //
        // Deferred to the first main-queue turn: this dylib is loaded through
        // DYLD_INSERT_LIBRARIES, so its constructor runs before the probe
        // image's C++ static initializers. Staging synchronously here would
        // write g_session before LocalSession is constructed (the initializer
        // would then reset it). The main queue starts after dyld has run every
        // image initializer, so the real transition lands on a constructed
        // session. -2 in G7_BOOT_JSON means the worker has not yet completed;
        // G7_BOOT_SESSION reports the result after fixture preparation.
        g_facts.boot_fixture_rc = -2;
        if (g_runtime != NULL) {
            dispatch_async(dispatch_get_main_queue(), ^{
                // Resolve the Python runtime object under the GIL before
                // handing fixture preparation to the host worker.
                PyGILState_STATE gil = PyGILState_Ensure();
                FLHostSessionStageBootFixture(g_runtime, ^(int rc) {
                    dispatch_async(dispatch_get_main_queue(), ^{
                        g_facts.boot_fixture_rc = rc;
                        char line[512];
                        snprintf(line, sizeof(line),
                                 "{\"ok\":%s,\"rc\":%d,\"fixture\":\"mobile_fair_app.create_match\",\"app\":\"%s\"}",
                                 rc == 0 ? "true" : "false", rc, g_app_dir);
                        emit_json_line("G7_BOOT_SESSION", line);
                    });
                });
                PyGILState_Release(gil);
            });
        } else {
            g_facts.boot_fixture_rc = -1;
        }

        // 6. readiness JSON + marker for this product's staged resources
        g_ready = stack_ready();
        build_status_json(g_status_json, sizeof(g_status_json), g_ready);
        emit_json_line("G7_BOOT_JSON", g_status_json);
        emit_marker(g_ready ? "G7_READY" : "G7_NOT_READY");

        // 7. attach-aligned match — opt-in only
        const char *run = getenv("G7_BOOT_RUN_MATCH");
        if (!(run != NULL && strcmp(run, "1") == 0)) {
            boot_release_gil();
            return;   // readiness-only boot (the g7_boot-equivalent entry)
        }
        const char *gen = getenv("G7_MATCH_GENERATION");
        if (gen != NULL && *gen != '\0') {
            long long parsed = strtoll(gen, NULL, 10);
            if (parsed > 0) g_generation = parsed;
        }
        const char *match_json = getenv("G7_BOOT_MATCH_JSON");
        if (match_json != NULL && *match_json != '\0') {
            g_match_json = file_exists(match_json) ? read_file(match_json) : strdup(match_json);
        }

        // Release the GIL; the watcher thread acquires it on its own.
        boot_release_gil();
        pthread_t tid;
        if (pthread_create(&tid, NULL, match_thread_main, NULL) == 0) {
            pthread_detach(tid);
        } else {
            emit_json_line("G7_BOOT_MATCH", "{\"ok\": false, \"reason\": \"could not start match watcher\"}");
            emit_marker("G7_MATCH_NOT_READY");
        }
    }
}
