// ---------------------------------------------------------------------------
// _flort: onnxruntime-objc bridge exposed to embedded CPython.
// Registered via PyImport_AppendInittab before Py_InitializeFromConfig.
// API:  _flort.load(model_path, schema_json, binding_json)
//       _flort.run(list_of_bytes92) -> list_of_bytes8
// ---------------------------------------------------------------------------
#import <onnxruntime_objc/onnxruntime.h>
#include <string.h>

static ORTSession *g_flort_session = nil;
static NSArray<NSDictionary *> *g_flort_inputs = nil;
static NSArray<NSDictionary *> *g_flort_outputs = nil;

static ORTTensorElementDataType flort_elem(NSString *dtype) {
    if ([dtype isEqualToString:@"float32"]) return ORTTensorElementDataTypeFloat;
    if ([dtype isEqualToString:@"int64"]) return ORTTensorElementDataTypeInt64;
    if ([dtype isEqualToString:@"uint8"]) return ORTTensorElementDataTypeUInt8;
    if ([dtype isEqualToString:@"int32"]) return ORTTensorElementDataTypeInt32;
    return ORTTensorElementDataTypeUndefined;
}

static PyObject *flort_load(PyObject *self, PyObject *args) {
    const char *model_path, *schema_json, *binding_json;
    if (!PyArg_ParseTuple(args, "sss", &model_path, &schema_json, &binding_json)) return NULL;
    @autoreleasepool {
        NSError *error = nil;
        NSDictionary *schema = [NSJSONSerialization
            JSONObjectWithData:[NSData dataWithBytes:schema_json length:strlen(schema_json)] options:0 error:&error];
        NSDictionary *binding = [NSJSONSerialization
            JSONObjectWithData:[NSData dataWithBytes:binding_json length:strlen(binding_json)] options:0 error:&error];
        if (!schema || !binding) { PyErr_SetString(PyExc_RuntimeError, "failed to parse schema/binding JSON"); return NULL; }
        NSArray *sIn = schema[@"inputs"], *bIn = binding[@"inputs"];
        NSArray *sOut = schema[@"outputs"], *bOut = binding[@"outputs"];
        if (sIn.count != bIn.count || sOut.count != bOut.count) {
            PyErr_SetString(PyExc_RuntimeError, "schema/binding length mismatch"); return NULL;
        }
        NSMutableArray *inSpecs = [NSMutableArray array], *outSpecs = [NSMutableArray array];
        for (NSUInteger i = 0; i < sIn.count; i++)
            [inSpecs addObject:@{@"name": bIn[i][@"onnx_name"], @"dtype": sIn[i][@"dtype"], @"shape": sIn[i][@"shape"]}];
        for (NSUInteger i = 0; i < sOut.count; i++)
            [outSpecs addObject:@{@"name": bOut[i][@"onnx_name"], @"dtype": sOut[i][@"dtype"], @"shape": sOut[i][@"shape"]}];
        ORTEnv *env = [[ORTEnv alloc] initWithLoggingLevel:ORTLoggingLevelWarning error:&error];
        ORTSessionOptions *opts = [[ORTSessionOptions alloc] initWithError:&error];
        [opts setIntraOpNumThreads:2 error:&error];
        [opts setGraphOptimizationLevel:ORTGraphOptimizationLevelAll error:&error];
        g_flort_session = [[ORTSession alloc] initWithEnv:env
            modelPath:[NSString stringWithUTF8String:model_path] sessionOptions:opts error:&error];
        if (!g_flort_session) {
            PyErr_SetString(PyExc_RuntimeError, [[NSString stringWithFormat:@"ORT session create failed: %@", error] UTF8String]);
            return NULL;
        }
        g_flort_inputs = inSpecs;
        g_flort_outputs = outSpecs;
    }
    Py_RETURN_NONE;
}

static PyObject *flort_run(PyObject *self, PyObject *args) {
    PyObject *payloads;
    if (!PyArg_ParseTuple(args, "O", &payloads)) return NULL;
    PyObject *result = PyList_New(0);
    if (!result) return NULL;
    @autoreleasepool {
        NSMutableDictionary *feeds = [NSMutableDictionary dictionary];
        NSMutableArray *keepAlive = [NSMutableArray array];
        for (NSUInteger i = 0; i < g_flort_inputs.count; i++) {
            NSDictionary *spec = g_flort_inputs[i];
            PyObject *item = PyList_GetItem(payloads, (Py_ssize_t)i);
            if (!item) { Py_DECREF(result); return NULL; }
            char *buf; Py_ssize_t len;
            if (PyBytes_AsStringAndSize(item, &buf, &len) < 0) { Py_DECREF(result); return NULL; }
            NSMutableData *md = [NSMutableData dataWithBytes:buf length:(NSUInteger)len];
            [keepAlive addObject:md];
            NSMutableArray *shape = [NSMutableArray array];
            for (NSNumber *dim in spec[@"shape"]) [shape addObject:dim];
            NSError *error = nil;
            ORTValue *value = [[ORTValue alloc] initWithTensorData:md
                elementType:flort_elem(spec[@"dtype"]) shape:shape error:&error];
            if (!value) {
                Py_DECREF(result);
                PyErr_SetString(PyExc_RuntimeError, [[NSString stringWithFormat:@"ORTValue init failed: %@", error] UTF8String]);
                return NULL;
            }
            feeds[spec[@"name"]] = value;
        }
        NSMutableSet *outNames = [NSMutableSet set];
        for (NSDictionary *spec in g_flort_outputs) [outNames addObject:spec[@"name"]];
        NSError *error = nil;
        NSDictionary *outs = [g_flort_session runWithInputs:feeds outputNames:outNames runOptions:nil error:&error];
        if (!outs) {
            Py_DECREF(result);
            PyErr_SetString(PyExc_RuntimeError, [[NSString stringWithFormat:@"ORT run failed: %@", error] UTF8String]);
            return NULL;
        }
        for (NSDictionary *spec in g_flort_outputs) {
            ORTValue *value = outs[spec[@"name"]];
            NSMutableData *data = [value tensorDataWithError:&error];
            PyObject *blob = PyBytes_FromStringAndSize([data bytes], (Py_ssize_t)[data length]);
            if (!blob) { Py_DECREF(result); return NULL; }
            PyList_Append(result, blob);
            Py_DECREF(blob);
        }
    }
    return result;
}

static PyMethodDef flort_methods[] = {
    {"load", flort_load, METH_VARARGS, "load(model_path, schema_json, binding_json)"},
    {"run", flort_run, METH_VARARGS, "run(list_of_bytes) -> list_of_bytes"},
    {NULL, NULL, 0, NULL}
};

static struct PyModuleDef flort_module = {
    PyModuleDef_HEAD_INIT, "_flort", "onnxruntime-objc bridge for the AI full loop", -1, flort_methods
};

PyMODINIT_FUNC PyInit__flort(void) {
    PyObject *m = PyModule_Create(&flort_module);
    if (!m) return NULL;
    PyModule_AddStringConstant(m, "version", [ORTVersion() UTF8String]);
    return m;
}
