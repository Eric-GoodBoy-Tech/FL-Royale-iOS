// flai_runtime_module.m — CPython binding for the platform runtime (G7 skeleton).
//
// Exposes two Python types so the carrier host can inject them into
// `mobile_fair_app.run_device_match(..., runtime=..., log=...)`:
//
//   _flai_runtime.PlatformRuntime(binding_json=None, fixture=False,
//                                    dispatch=None, control_protocol=False,
//                                    control_port=26789)
//       # dispatch: host callable(command) -> str|None, forwarded to
//       #   FLProbeNativeRunner via FLCallableProbeTransport (verb wiring).
//       # control_protocol=True: FLControlProtocolTransport -> cr-native-control.v1.
//       # default (neither): fail-closed FLNativeRunnerStub.
//       .nextFrame(generation, tick)          -> str | None
//       .queueAction(generation, observed_tick, due_tick, hand_index,
//                    card_global_id, x, y, is_ability,
//                    object_index, secondary_index) -> str
//       .infer(generation, tick, inputs)      -> str
//       .recordNativePlay(generation, owner, tick, card_global_id) -> None
//       .setForeground(foreground)            -> None  (nativeSetForeground)
//       .setBootReady(fixture)                -> None  (nativeBootReady)
//       .submitMatch(request, fixture)        -> None  (nativeSubmitMatch)
//       .renamePlayer(name)                   -> None  (nativeRenamePlayer)
//       .returnHome()                         -> None  (nativeReturnHome)
//       .abort(generation)                    -> None  (nativeAbort)
//       .sessionStatus()                      -> str | None  (local-session projection)
//
//   _flai_runtime.Log()
//       .i(tag, msg)                          -> None
//
// The member signatures are a one-to-one match with

// the ObjC classes in FLPlatformRuntime.{h,mm}; it adds no game logic.

#define PY_SSIZE_T_CLEAN
#include <Python.h>

#import <Foundation/Foundation.h>
#import "FLPlatformRuntime.h"

#pragma mark - PlatformRuntime type

typedef struct {
    PyObject_HEAD
    void *runtime;   // CFBridgingRetain(FLPlatformRuntime *)
    void *callable;  // PyObject * (the host dispatch callable), owned by this object
} FLPythonRuntime;

static FLPlatformRuntime *FLRuntimeObject(FLPythonRuntime *self) {
    return (__bridge FLPlatformRuntime *)self->runtime;
}

// Bridges a Python `dispatch(command) -> str|None` callable to the ObjC transport.
// Runs inside a binding method (the GIL is held); a raising / non-str callable
// fails closed (nil), which the runner turns into `nil` / `{"ok":false}`.
static NSString *FLRuntimeCallDispatch(PyObject *callable, NSString *command) {
    PyObject *argument = PyUnicode_FromString(command.UTF8String ?: "");
    if (!argument) return nil;
    PyObject *result = PyObject_CallFunctionObjArgs(callable, argument, NULL);
    Py_DECREF(argument);
    if (!result) { PyErr_Clear(); return nil; }
    NSString *text = nil;
    if (PyUnicode_Check(result)) {
        const char *utf8 = PyUnicode_AsUTF8(result);
        if (utf8) text = [NSString stringWithUTF8String:utf8];
    }
    Py_DECREF(result);
    return text;
}

static int FLRuntimeInit(FLPythonRuntime *self, PyObject *args, PyObject *kwds) {
    static char *keywords[] = {"binding_json", "fixture", "dispatch", "control_protocol", "control_port", NULL};
    const char *bindingJSON = NULL;
    int fixture = 0;
    PyObject *dispatch = NULL;
    int controlProtocol = 0;
    int controlPort = 26789;
    // 5 keywords (binding_json, fixture, dispatch, control_protocol, control_port) need 5
    // format units: z (binding_json) p (fixture) O (dispatch) i (control_protocol) i (control_port).
    // The historical "|zpOi" had only 4 units, so CPython 3.12 raised
    // "SystemError: More keyword list entries (5) than format specifiers (4)" the moment a
    // caller passed control_protocol= / control_port= (device FLHostCreateRuntime path).
    if (!PyArg_ParseTupleAndKeywords(args, kwds, "|zpOii", keywords, &bindingJSON, &fixture, &dispatch,
                                     &controlProtocol, &controlPort)) {
        return -1;
    }
    NSString *binding = bindingJSON ? [NSString stringWithUTF8String:bindingJSON] : nil;
    id<FLNativeRunner> runner = nil;
    PyObject *retainedCallable = NULL;
    if (dispatch != NULL && dispatch != Py_None) {
        if (!PyCallable_Check(dispatch)) {
            PyErr_SetString(PyExc_TypeError, "dispatch must be callable");
            return -1;
        }
        Py_INCREF(dispatch);
        retainedCallable = dispatch;
        PyObject *callable = dispatch;  // raw capture; lifetime owned by this struct
        NSString *(^block)(NSString *) = ^NSString *(NSString *command) {
            return FLRuntimeCallDispatch(callable, command);
        };
        FLCallableProbeTransport *transport = [[FLCallableProbeTransport alloc] initWithBlock:block];
        runner = [[FLProbeNativeRunner alloc] initWithTransport:transport];
    } else if (controlProtocol) {
        FLControlProtocolTransport *transport =
            [[FLControlProtocolTransport alloc] initWithHost:@"127.0.0.1"
                                                        port:(uint16_t)controlPort
                                                     timeout:15.0];
        runner = [[FLProbeNativeRunner alloc] initWithTransport:transport];
    } else {
        FLNativeRunnerStub *stub = [[FLNativeRunnerStub alloc] init];
        stub.fixtureEnabled = fixture ? YES : NO;
        runner = stub;
    }
    FLPlatformRuntime *runtime = [[FLPlatformRuntime alloc] initWithNativeRunner:runner bindingJSON:binding];
    void *handle = (void *)CFBridgingRetain(runtime);
    if (self->runtime) CFBridgingRelease(self->runtime);
    self->runtime = handle;
    if (self->callable) Py_DECREF((PyObject *)self->callable);
    self->callable = (void *)retainedCallable;
    return 0;
}

static void FLRuntimeDealloc(FLPythonRuntime *self) {
    if (self->runtime) {
        CFBridgingRelease(self->runtime);
        self->runtime = NULL;
    }
    if (self->callable) {
        Py_DECREF((PyObject *)self->callable);
        self->callable = NULL;
    }
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static PyObject *FLRuntimeNextFrame(FLPythonRuntime *self, PyObject *args) {
    long long generation = 0, tick = 0;
    if (!PyArg_ParseTuple(args, "LL", &generation, &tick)) return NULL;
    // Keep the runtime alive while the native condition wait releases the GIL.
    // This path never invokes the Python transport callable. Abort/foreground
    // and the producer must remain able to run on another thread.
    FLPlatformRuntime *runtime = FLRuntimeObject(self);
    NSString *text = nil;
    Py_BEGIN_ALLOW_THREADS
    text = [runtime nextFrameGeneration:generation tick:tick];
    Py_END_ALLOW_THREADS
    if (!text) Py_RETURN_NONE;
    return PyUnicode_FromString(text.UTF8String);
}

static PyObject *FLRuntimeQueueAction(FLPythonRuntime *self, PyObject *args, BOOL relative) {
    long long generation = 0, observed = 0, due = 0, hand = 0, card = 0;
    long long x = 0, y = 0, object = 0, secondary = 0;
    int isAbility = 0;
    if (!PyArg_ParseTuple(args, "LLLLLLLpLL", &generation, &observed, &due, &hand, &card,
                          &x, &y, &isAbility, &object, &secondary)) {
        return NULL;
    }
    // The native mailbox wait releases the session lock and must not hold the
    // GIL: the engine thread completes the request without it.
    FLPlatformRuntime *runtime = FLRuntimeObject(self);
    NSString *receipt = nil;
    Py_BEGIN_ALLOW_THREADS
    receipt = [runtime queueActionGeneration:generation
                                observedTick:observed
                                     dueTick:due
                                    relative:relative
                                   handIndex:hand
                                cardGlobalId:card
                                           x:x
                                           y:y
                                   isAbility:(isAbility ? YES : NO)
                                 objectIndex:object
                              secondaryIndex:secondary];
    Py_END_ALLOW_THREADS
    if (!receipt) {
        PyErr_SetString(PyExc_RuntimeError, "native runner returned no queue receipt");
        return NULL;
    }
    return PyUnicode_FromString(receipt.UTF8String);
}

static PyObject *FLRuntimeQueueActionAbsolute(FLPythonRuntime *self, PyObject *args) {
    return FLRuntimeQueueAction(self, args, NO);
}

static PyObject *FLRuntimeQueueActionAfter(FLPythonRuntime *self, PyObject *args) {
    return FLRuntimeQueueAction(self, args, YES);
}

static PyObject *FLRuntimeInfer(FLPythonRuntime *self, PyObject *args) {
    long long generation = 0, tick = 0;
    PyObject *inputs = NULL;
    if (!PyArg_ParseTuple(args, "LLO", &generation, &tick, &inputs)) return NULL;
    if (!PyList_Check(inputs)) {
        PyErr_SetString(PyExc_TypeError, "inputs must be a list of bytes");
        return NULL;
    }
    Py_ssize_t count = PyList_Size(inputs);
    NSMutableArray<NSData *> *payloads = [NSMutableArray arrayWithCapacity:(NSUInteger)count];
    for (Py_ssize_t i = 0; i < count; i++) {
        PyObject *item = PyList_GetItem(inputs, i);
        if (!PyBytes_Check(item)) {
            PyErr_SetString(PyExc_TypeError, "inputs must be a list of bytes");
            return NULL;
        }
        char *buffer = NULL;
        Py_ssize_t length = 0;
        if (PyBytes_AsStringAndSize(item, &buffer, &length) < 0) return NULL;
        [payloads addObject:[NSData dataWithBytes:buffer length:(NSUInteger)length]];
    }
    NSError *error = nil;
    NSString *decision = [FLRuntimeObject(self) inferGeneration:generation
                                                          tick:tick
                                                        inputs:payloads
                                                         error:&error];
    if (!decision) {
        PyErr_SetString(PyExc_RuntimeError, error.localizedDescription.UTF8String ?: "inference failed");
        return NULL;
    }
    return PyUnicode_FromString(decision.UTF8String);
}

static PyObject *FLRuntimeRecordNativePlay(FLPythonRuntime *self, PyObject *args) {
    long long generation = 0, owner = 0, tick = 0, card = 0;
    if (!PyArg_ParseTuple(args, "LLLL", &generation, &owner, &tick, &card)) return NULL;
    [FLRuntimeObject(self) recordNativePlayGeneration:generation owner:owner tick:tick cardGlobalId:card];
    Py_RETURN_NONE;
}

// nativeSetForeground (local_app_jni.inc:71-75): Android returns void and iOS
// mirrors that shape. The recorded flag is read back through sessionStatus.
static PyObject *FLRuntimeSetForeground(FLPythonRuntime *self, PyObject *args) {
    int foreground = 0;
    if (!PyArg_ParseTuple(args, "p", &foreground)) return NULL;
    [FLRuntimeObject(self) setForeground:(foreground ? YES : NO)];
    Py_RETURN_NONE;
}
// The local-session protocol members below are the Android
// LocalBattleRuntime JNI entries exposed to the injected host. Android
// returns void for every one of them, so the Python members return None; the
// state is read back through sessionStatus. The observer registration
// (nativeAttach) is ObjC-only: a Python object cannot implement the host
// callback protocol.

// nativeBootReady (local_app_jni.inc:7-13).
static PyObject *FLRuntimeSetBootReady(FLPythonRuntime *self, PyObject *args) {
    const char *fixture = NULL;
    if (!PyArg_ParseTuple(args, "s", &fixture)) return NULL;
    [FLRuntimeObject(self) setLocalSessionBootReady:[NSString stringWithUTF8String:fixture]];
    Py_RETURN_NONE;
}

// nativeSubmitMatch (local_app_jni.inc:14-19).
static PyObject *FLRuntimeSubmitMatch(FLPythonRuntime *self, PyObject *args) {
    unsigned long long request = 0;
    const char *fixture = NULL;
    if (!PyArg_ParseTuple(args, "Ks", &request, &fixture)) return NULL;
    [FLRuntimeObject(self) submitLocalSessionMatch:(uint64_t)request
                                         fixture:[NSString stringWithUTF8String:fixture]];
    Py_RETURN_NONE;
}

// nativeRenamePlayer (local_app_jni.inc:20-28).
static PyObject *FLRuntimeRenamePlayer(FLPythonRuntime *self, PyObject *args) {
    const char *name = NULL;
    if (!PyArg_ParseTuple(args, "s", &name)) return NULL;
    [FLRuntimeObject(self) requestLocalSessionRename:[NSString stringWithUTF8String:name]];
    Py_RETURN_NONE;
}

// nativeReturnHome (local_app_jni.inc:64-66).
static PyObject *FLRuntimeReturnHome(FLPythonRuntime *self, PyObject *Py_UNUSED(ignored)) {
    [FLRuntimeObject(self) requestLocalSessionReturnHome];
    Py_RETURN_NONE;
}

// nativeAbort (local_app_jni.inc:67-70).
static PyObject *FLRuntimeAbort(FLPythonRuntime *self, PyObject *args) {
    unsigned long long generation = 0;
    if (!PyArg_ParseTuple(args, "K", &generation)) return NULL;
    [FLRuntimeObject(self) abortLocalSessionForGeneration:(uint64_t)generation];
    Py_RETURN_NONE;
}

// Projection of the existing local-session state; None when the runner owns no
// session (the fail-closed stub) or the projection cannot be serialised.
static PyObject *FLRuntimeSessionStatus(FLPythonRuntime *self, PyObject *Py_UNUSED(ignored)) {
    NSString *status = [FLRuntimeObject(self) sessionStatus];
    if (!status) Py_RETURN_NONE;
    return PyUnicode_FromString(status.UTF8String);
}

static PyMethodDef FLRuntimeMethods[] = {
    {"nextFrame", (PyCFunction)FLRuntimeNextFrame, METH_VARARGS,
     "nextFrame(generation, tick) -> str | None"},
    {"queueActionAfter", (PyCFunction)FLRuntimeQueueActionAfter, METH_VARARGS,
     "queueActionAfter(generation, observed_tick, execute_in_ticks, hand_index, card_global_id, x, y, "
     "is_ability, object_index, secondary_index) -> receipt JSON"},
    {"queueAction", (PyCFunction)FLRuntimeQueueActionAbsolute, METH_VARARGS,
     "queueAction(generation, observed_tick, due_tick, hand_index, card_global_id, x, y, "
     "is_ability, object_index, secondary_index) -> str"},
    {"infer", (PyCFunction)FLRuntimeInfer, METH_VARARGS,
     "infer(generation, tick, inputs) -> str"},
    {"recordNativePlay", (PyCFunction)FLRuntimeRecordNativePlay, METH_VARARGS,
     "recordNativePlay(generation, owner, tick, card_global_id) -> None"},
    {"setForeground", (PyCFunction)FLRuntimeSetForeground, METH_VARARGS,
     "setForeground(foreground) -> None  (nativeSetForeground)"},
    {"setBootReady", (PyCFunction)FLRuntimeSetBootReady, METH_VARARGS,
     "setBootReady(fixture) -> None  (nativeBootReady)"},
    {"submitMatch", (PyCFunction)FLRuntimeSubmitMatch, METH_VARARGS,
     "submitMatch(request, fixture) -> None  (nativeSubmitMatch)"},
    {"renamePlayer", (PyCFunction)FLRuntimeRenamePlayer, METH_VARARGS,
     "renamePlayer(name) -> None  (nativeRenamePlayer)"},
    {"returnHome", (PyCFunction)FLRuntimeReturnHome, METH_NOARGS,
     "returnHome() -> None  (nativeReturnHome)"},
    {"abort", (PyCFunction)FLRuntimeAbort, METH_VARARGS,
     "abort(generation) -> None  (nativeAbort)"},
    {"sessionStatus", (PyCFunction)FLRuntimeSessionStatus, METH_NOARGS,
     "sessionStatus() -> str | None  (local-session projection)"},
    {NULL, NULL, 0, NULL},
};

static PyTypeObject FLRuntimeType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "_flai_runtime.PlatformRuntime",
    .tp_basicsize = sizeof(FLPythonRuntime),
    .tp_dealloc = (destructor)FLRuntimeDealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_doc = "Platform runtime implementing platform-runtime-interface.md §2.",
    .tp_methods = FLRuntimeMethods,
    .tp_init = (initproc)FLRuntimeInit,
    .tp_new = PyType_GenericNew,
};


// Python PlatformRuntime, then needs the underlying ObjC FLPlatformRuntime to
// register its FLLocalSessionObserver through the existing
// -attachLocalSessionObserver: path. This is a read-only type bridge, not a
// second registry: the observer is owned by the host, and the runtime stores
// it in the existing FLProbeNativeRunner ivar.
__attribute__((visibility("default"))) FLPlatformRuntime *FLRuntimePlatformObject(PyObject *object) {
    if (object == NULL || !PyObject_TypeCheck(object, &FLRuntimeType)) return nil;
    return FLRuntimeObject((FLPythonRuntime *)object);
}

#pragma mark - Log type

typedef struct {
    PyObject_HEAD
    void *log;  // CFBridgingRetain(FLPlatformLog *)
} FLPythonLog;

static int FLLogInit(FLPythonLog *self, PyObject *args, PyObject *kwds) {
    if (args && PyTuple_GET_SIZE(args) != 0) {
        PyErr_SetString(PyExc_TypeError, "Log() takes no arguments");
        return -1;
    }
    (void)kwds;
    FLPlatformLog *log = [[FLPlatformLog alloc] init];
    void *handle = (void *)CFBridgingRetain(log);
    if (self->log) CFBridgingRelease(self->log);
    self->log = handle;
    return 0;
}

static void FLLogDealloc(FLPythonLog *self) {
    if (self->log) {
        CFBridgingRelease(self->log);
        self->log = NULL;
    }
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static PyObject *FLLogI(FLPythonLog *self, PyObject *args) {
    const char *tag = NULL;
    const char *message = NULL;
    if (!PyArg_ParseTuple(args, "ss", &tag, &message)) return NULL;
    FLPlatformLog *log = (__bridge FLPlatformLog *)self->log;
    [log i:[NSString stringWithUTF8String:tag] message:[NSString stringWithUTF8String:message]];
    Py_RETURN_NONE;
}

static PyMethodDef FLLogMethods[] = {
    {"i", (PyCFunction)FLLogI, METH_VARARGS, "i(tag, msg) -> None"},
    {NULL, NULL, 0, NULL},
};

static PyTypeObject FLLogType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "_flai_runtime.Log",
    .tp_basicsize = sizeof(FLPythonLog),
    .tp_dealloc = (destructor)FLLogDealloc,
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_doc = "Platform log implementing platform-runtime-interface.md §3.",
    .tp_methods = FLLogMethods,
    .tp_init = (initproc)FLLogInit,
    .tp_new = PyType_GenericNew,
};

#pragma mark - module

static PyMethodDef FLModuleMethods[] = {
    {NULL, NULL, 0, NULL},
};

static struct PyModuleDef FLRuntimeModule = {
    PyModuleDef_HEAD_INIT,
    "_flai_runtime",
    "iOS/macCatalyst platform runtime for mobile_fair (platform-runtime-interface.md).",
    -1,
    FLModuleMethods,
};

PyMODINIT_FUNC PyInit__flai_runtime(void) {
    if (PyType_Ready(&FLRuntimeType) < 0) return NULL;
    if (PyType_Ready(&FLLogType) < 0) return NULL;
    PyObject *module = PyModule_Create(&FLRuntimeModule);
    if (!module) return NULL;
    Py_INCREF(&FLRuntimeType);
    if (PyModule_AddObject(module, "PlatformRuntime", (PyObject *)&FLRuntimeType) < 0) {
        Py_DECREF(&FLRuntimeType);
        Py_DECREF(module);
        return NULL;
    }
    Py_INCREF(&FLLogType);
    if (PyModule_AddObject(module, "Log", (PyObject *)&FLLogType) < 0) {
        Py_DECREF(&FLLogType);
        Py_DECREF(module);
        return NULL;
    }
    return module;
}
