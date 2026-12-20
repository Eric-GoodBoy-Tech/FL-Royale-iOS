// ---------------------------------------------------------------------------
// _flort: ONNX Runtime bridge exposed to embedded CPython -- C-API form.
//
// Port of bridge/flort_bridge.m (which targets the onnxruntime-objc pod) onto
// the ONNX Runtime **C API** (onnxruntime_c_api.h).  Rationale:

//     is the onnxruntime-c (C-API) distribution: it carries onnxruntime_c_api.h
//     and NO onnxruntime_objc/onnxruntime.h nor its Objective-C implementation;
//   * the ObjC bridge therefore cannot be compiled/linked offline
//     (`bridge/flort_bridge.m:7` -> 'onnxruntime_objc/onnxruntime.h' not found);
//   * ai-runtime-carry-plan.md §2.3 sanctions exactly this fallback:
//     "若 NuGet 切片与 onnxruntime-objc 头不兼容，改用 C API 桥（flai_ios.c 形态）".
//
// Ownership mirrors the Android model chain
// (GameOrtBootstrap.java -> OnDeviceOrtPolicy.java):
//   * each policy object owns its ORT session, session options, tensor ABI and
//     one private AI worker with a 4-slot queue;
//   * `load` prepares a candidate on that worker and commits it atomically,
//     incrementing the model generation.  A failed or superseded candidate is
//     closed without touching the published model or generation;
//   * the selection identity is (aiId, modelSha256), as in
//     GameOrtBootstrap.setModel: a duplicate call while that load is pending
//     shares its outcome, and reselecting the committed model only invalidates
//     a different pending load -- the published policy, its lease and the
//     generation all stay.  Only a real, successful switch increments the
//     generation;
//   * when the caller declares the model identity, the candidate verifies the
//     SHA-256 of its model bytes before creating the ORT session
//     (OnDeviceOrtPolicy.installVerifiedModel); a mismatch keeps the old
//     policy.  A three-argument load has no identity to infer and keeps the
//     pre-identity contract (publish and increment on every success);
//   * committing closes the previous policy (stop accepting, drain accepted
//     work, then release its ORT objects);
//   * `acquire()` returns an opaque lease carrying an immutable snapshot of the
//     policy identity, the selected aiId/model SHA-256 and the committed model
//     generation.  The lease keeps the object reachable but does not keep a
//     closed session usable;
//   * `run(payloads, lease)` checks the lease against the current policy before
//     submitting, snapshots the inputs, and waits with the GIL released.  The
//     worker reads pinned immutable buffers without calling Python.
//
// The Python-visible contract keeps the existing calls:
//   _flort.load(model_path, schema_json, binding_json[, ai_id, model_sha256])
//                                                        -> None
//   _flort.run(list_of_bytes)                            -> list_of_bytes
//   _flort.version                                       -> ORT version string
// and adds the policy-identity calls:
//   _flort.acquire()                                     -> lease
//   _flort.is_current(lease)                             -> bool
//   _flort.run(list_of_bytes, lease)                     -> list_of_bytes
//   _flort.lease_info(lease)                             -> dict
//
// Registered via PyImport_AppendInittab before Py_InitializeFromConfig.
// ---------------------------------------------------------------------------
#include <Python.h>
#include "onnxruntime_c_api.h"
#import <Foundation/Foundation.h>
#import <CommonCrypto/CommonDigest.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <TargetConditionals.h>
#ifndef FLORT_COREML
#define FLORT_COREML (TARGET_OS_IOS && !TARGET_OS_MACCATALYST && !TARGET_OS_SIMULATOR)
#endif

#define FLORT_QUEUED_TASK_LIMIT 4

typedef struct flort_spec {
    char *schema_name;
    char *onnx_name;
    char *dtype;
    ONNXTensorElementDataType type;
    int64_t *dims;
    size_t ndims;
    size_t bytes;   /* inputs: required encoded size from the schema */
} flort_spec;

typedef enum flort_task_kind {
    FLORT_TASK_PRELOAD = 1,
    FLORT_TASK_RUN = 2,
} flort_task_kind;

typedef struct flort_input {
    PyObject *owner;  /* Only the submitting thread touches Python references. */
    char *data;
    size_t size;
} flort_input;

typedef struct flort_task {
    struct flort_task *next;
    flort_task_kind kind;

    /* ORT borrows these bytes read-only through Run and any CPU retry. */
    flort_input *inputs;
    size_t in_count;

    /* Run outputs: copied from ORT by the owning AI worker. */
    char **out_data;
    size_t *out_len;
    size_t out_count;

    char error[1024];
    int done;
    pthread_mutex_t lock;
    pthread_cond_t cond;
} flort_task;

typedef struct flort_policy {
    atomic_int refs;

    /* Queue state, shared with submitters and the AI worker. */
    pthread_mutex_t lock;
    pthread_cond_t work;
    flort_task *head;
    flort_task *tail;
    size_t queued;
    int closing;
    pthread_t worker;

    /* Immutable after creation. */
    char *model_path;
    char *model_sha256;   /* declared model identity; NULL when not declared */
    char *schema_json;
    char *binding_json;
    flort_spec *inputs;
    size_t input_count;
    flort_spec *outputs;
    size_t output_count;
    const char **input_onnx_names;
    const char **output_onnx_names;

    /* Owned and touched only by the AI worker. */
    OrtSession *session;
    OrtSession *front, *spatial, *attention;
    unsigned char tail_input[92];
    OrtSessionOptions *options;
    int loaded;
    int coreml;
    int compact_uids;
} flort_policy;

typedef struct flort_lease {
    PyObject_HEAD
    flort_policy *policy;   /* strong reference; NULL when no model is published */
    unsigned long generation;
    /* Immutable identity snapshot taken by acquire(); NULL when the published
     * policy carries no declared identity. */
    char *ai_id;
    char *sha256;
} flort_lease;

/* One in-flight model selection, keyed by (ai_id, sha256).  It mirrors the
 * pendingSwitch Future in GameOrtBootstrap.setModel: a duplicate call with
 * the same identity joins it and observes the same outcome, and a newer
 * selection invalidates it before it can commit.  The record is reachable
 * from g_pending and from every joining caller, hence the reference count. */
typedef struct flort_selection {
    atomic_int refs;
    unsigned long request;   /* g_selection_request value that owns it */
    char *ai_id;
    char *sha256;
    /* Guarded by g_state_lock.  `done` is set exactly once: by the owner when
     * its candidate finished, or by a superseding call before it got there. */
    int done;
    int ok;
    char error[512];
} flort_selection;

static const OrtApi *g_api = NULL;
static OrtEnv *g_env = NULL;

static pthread_mutex_t g_state_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_state_cond = PTHREAD_COND_INITIALIZER;
static flort_policy *g_published = NULL;
static unsigned long g_generation = 0;
static unsigned long g_selection_request = 0;
static char *g_selected_ai_id = NULL;      /* committed identity */
static char *g_selected_sha256 = NULL;
static flort_selection *g_pending = NULL;  /* in-flight selection, or NULL */

static PyTypeObject flort_lease_type;

/* ---- small helpers ------------------------------------------------------- */

static ONNXTensorElementDataType flort_elem(NSString *dtype) {
    if ([dtype isEqualToString:@"float32"]) return ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT;
    if ([dtype isEqualToString:@"int64"])   return ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64;
    if ([dtype isEqualToString:@"uint8"])   return ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8;
    if ([dtype isEqualToString:@"int32"])   return ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32;
    return ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
}

static size_t flort_elem_size(ONNXTensorElementDataType t) {
    switch (t) {
        case ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT:  return 4;
        case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8:  return 1;
        case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT8:   return 1;
        case ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT16: return 2;
        case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT16:  return 2;
        case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32:  return 4;
        case ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64:  return 8;
        case ONNX_TENSOR_ELEMENT_DATA_TYPE_BOOL:   return 1;
        case ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16:return 2;
        case ONNX_TENSOR_ELEMENT_DATA_TYPE_DOUBLE: return 8;
        default: return 0;
    }
}

static void flort_format_status(const char *prefix, OrtStatus *status, char *out, size_t out_len) {
    const char *message = status ? g_api->GetErrorMessage(status) : "unknown ORT error";
    snprintf(out, out_len, "%s: %s", prefix, message);
    if (status) g_api->ReleaseStatus(status);
}

/* ModelSpec.modelSha256 is validated as [0-9a-f]{64} (OnDeviceOrtPolicy.java:79). */
static int flort_sha256_text(const char *text) {
    if (text == NULL || strlen(text) != 64) return 0;
    for (const char *c = text; *c != '\0'; c++) {
        int hex = (*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'f');
        if (!hex) return 0;
    }
    return 1;
}

/* SHA-256 of the model bytes (OnDeviceOrtPolicy.installVerifiedModel). */
static int flort_file_sha256(const char *path, char *out, char *error, size_t error_len) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        snprintf(error, error_len, "Cannot read model file for SHA-256 verification");
        return 0;
    }
    CC_SHA256_CTX context;
    CC_SHA256_Init(&context);
    unsigned char chunk[16384];
    size_t count;
    while ((count = fread(chunk, 1, sizeof(chunk), file)) > 0) {
        CC_SHA256_Update(&context, chunk, (CC_LONG)count);
    }
    int failed = ferror(file) != 0;
    fclose(file);
    if (failed) {
        snprintf(error, error_len, "Cannot read model file for SHA-256 verification");
        return 0;
    }
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256_Final(digest, &context);
    static const char alphabet[] = "0123456789abcdef";
    for (size_t i = 0; i < CC_SHA256_DIGEST_LENGTH; i++) {
        out[i * 2] = alphabet[(digest[i] >> 4) & 15];
        out[i * 2 + 1] = alphabet[digest[i] & 15];
    }
    out[CC_SHA256_DIGEST_LENGTH * 2] = '\0';
    return 1;
}

/* ---- selection records --------------------------------------------------- */

static flort_selection *flort_selection_create(unsigned long request,
                                              const char *ai_id, const char *sha256) {
    flort_selection *selection = calloc(1, sizeof(flort_selection));
    if (selection == NULL) return NULL;
    selection->ai_id = strdup(ai_id);
    selection->sha256 = strdup(sha256);
    if (selection->ai_id == NULL || selection->sha256 == NULL) {
        free(selection->ai_id);
        free(selection->sha256);
        free(selection);
        return NULL;
    }
    selection->request = request;
    atomic_init(&selection->refs, 1);   /* creator (and later each joiner) */
    return selection;
}

static void flort_selection_retain(flort_selection *selection) {
    atomic_fetch_add(&selection->refs, 1);
}

static void flort_selection_release(flort_selection *selection) {
    if (selection == NULL) return;
    if (atomic_fetch_sub(&selection->refs, 1) == 1) {
        free(selection->ai_id);
        free(selection->sha256);
        free(selection);
    }
}

static int flort_selection_matches(flort_selection *selection,
                                   const char *ai_id, const char *sha256) {
    return selection != NULL && strcmp(selection->ai_id, ai_id) == 0 &&
           strcmp(selection->sha256, sha256) == 0;
}

/* Record how the in-flight selection ended.  The first outcome wins: a
 * superseding call sets it before the owner gets back, exactly once.  Caller
 * holds g_state_lock; drops the publication reference. */
static void flort_pending_finish_locked(flort_selection *selection, int ok, const char *error) {
    if (selection == NULL || selection->done) return;
    if (g_pending == selection) g_pending = NULL;
    selection->done = 1;
    selection->ok = ok;
    snprintf(selection->error, sizeof(selection->error), "%s", error ? error : "");
    pthread_cond_broadcast(&g_state_cond);
    flort_selection_release(selection);   /* publication reference */
}

/* A newer selection invalidates the in-flight one; its joiners observe a
 * superseded switch (GameOrtBootstrap: CancellationException).  Caller holds
 * g_state_lock. */
static void flort_pending_supersede_locked(void) {
    flort_pending_finish_locked(g_pending, 0, "AI model selection was superseded");
}

/* Committed selection identity; NULL identity for identity-less loads.  Caller
 * holds g_state_lock. */
static void flort_identity_set_locked(const char *ai_id, const char *sha256) {
    free(g_selected_ai_id);
    free(g_selected_sha256);
    g_selected_ai_id = ai_id ? strdup(ai_id) : NULL;
    g_selected_sha256 = sha256 ? strdup(sha256) : NULL;
}

static void flort_spec_free(flort_spec *spec) {
    if (spec == NULL) return;
    free(spec->schema_name);
    free(spec->onnx_name);
    free(spec->dtype);
    free(spec->dims);
    memset(spec, 0, sizeof(*spec));
}

static void flort_specs_free(flort_spec *specs, size_t count) {
    if (specs == NULL) return;
    for (size_t i = 0; i < count; i++) flort_spec_free(&specs[i]);
    free(specs);
}

static void flort_policy_free_ort(flort_policy *policy) {
    if (policy->front) g_api->ReleaseSession(policy->front);
    if (policy->spatial) g_api->ReleaseSession(policy->spatial);
    if (policy->attention) g_api->ReleaseSession(policy->attention);
    policy->front = policy->spatial = policy->attention = NULL;
    if (policy->session) {
        g_api->ReleaseSession(policy->session);
        policy->session = NULL;
    }
    if (policy->options) {
        g_api->ReleaseSessionOptions(policy->options);
        policy->options = NULL;
    }
    policy->loaded = 0;
    policy->coreml = 0;
}

static void flort_policy_retain(flort_policy *policy) {
    atomic_fetch_add(&policy->refs, 1);
}

static void flort_policy_release(flort_policy *policy) {
    if (policy == NULL) return;
    if (atomic_fetch_sub(&policy->refs, 1) == 1) {
        flort_policy_free_ort(policy);
        flort_specs_free(policy->inputs, policy->input_count);
        flort_specs_free(policy->outputs, policy->output_count);
        free(policy->input_onnx_names);
        free(policy->output_onnx_names);
        free(policy->model_path);
        free(policy->model_sha256);
        free(policy->schema_json);
        free(policy->binding_json);
        pthread_mutex_destroy(&policy->lock);
        pthread_cond_destroy(&policy->work);
        free(policy);
    }
}

/* Stop accepting submissions.  Accepted work drains on the AI worker, which
 * releases the ORT session/options when the queue empties (OnDeviceOrtPolicy
 * close()/terminated()). */
static void flort_policy_close(flort_policy *policy) {
    pthread_mutex_lock(&policy->lock);
    if (!policy->closing) {
        policy->closing = 1;
        pthread_cond_broadcast(&policy->work);
    }
    pthread_mutex_unlock(&policy->lock);
}

static void flort_task_init(flort_task *task, flort_task_kind kind) {
    memset(task, 0, sizeof(*task));
    task->kind = kind;
    pthread_mutex_init(&task->lock, NULL);
    pthread_cond_init(&task->cond, NULL);
}

static void flort_task_destroy(flort_task *task) {
    pthread_mutex_destroy(&task->lock);
    pthread_cond_destroy(&task->cond);
}

static void flort_task_release_inputs(flort_task *task) {
    /* Called with the GIL on rejection or after the worker released every feed. */
    for (size_t i = 0; i < task->in_count; i++) Py_DECREF(task->inputs[i].owner);
    free(task->inputs);
    task->inputs = NULL;
    task->in_count = 0;
}

static void flort_task_release_outputs(flort_task *task) {
    if (task->out_data) {
        for (size_t i = 0; i < task->out_count; i++) free(task->out_data[i]);
        free(task->out_data);
        task->out_data = NULL;
    }
    free(task->out_len);
    task->out_len = NULL;
    task->out_count = 0;
}

/* Wait for a task without holding the GIL.  The AI worker never needs it. */
static void flort_wait_task(flort_task *task) {
    Py_BEGIN_ALLOW_THREADS
    pthread_mutex_lock(&task->lock);
    while (!task->done) pthread_cond_wait(&task->cond, &task->lock);
    pthread_mutex_unlock(&task->lock);
    Py_END_ALLOW_THREADS
}

static int flort_policy_enqueue(flort_policy *policy, flort_task *task,
                                char *error, size_t error_len) {
    int result = 0;
    pthread_mutex_lock(&policy->lock);
    if (policy->closing) {
        snprintf(error, error_len, "Firstlight policy is closing");
        result = -1;
    } else if (policy->queued >= FLORT_QUEUED_TASK_LIMIT) {
        snprintf(error, error_len, "Firstlight policy queue is full");
        result = -1;
    } else {
        task->next = NULL;
        if (policy->tail) policy->tail->next = task;
        else policy->head = task;
        policy->tail = task;
        policy->queued++;
        pthread_cond_signal(&policy->work);
    }
    pthread_mutex_unlock(&policy->lock);
    return result;
}

/* ---- schema / binding ABI ------------------------------------------------- */

static int flort_get_string(NSDictionary *dict, NSString *key, char **out) {
    id value = dict[key];
    if (![value isKindOfClass:[NSString class]]) return 0;
    const char *text = [value UTF8String];
    *out = strdup(text ? text : "");
    return *out != NULL;
}

static int flort_get_ll(NSDictionary *dict, NSString *key, long long *out) {
    id value = dict[key];
    if (![value isKindOfClass:[NSNumber class]]) return 0;
    *out = [value longLongValue];
    return 1;
}

static int flort_get_shape(NSDictionary *dict, NSString *key, int64_t **dims, size_t *ndims) {
    id value = dict[key];
    if (![value isKindOfClass:[NSArray class]]) return 0;
    NSArray *array = (NSArray *)value;
    *ndims = (size_t)array.count;
    *dims = calloc(*ndims ? *ndims : 1, sizeof(int64_t));
    if (*dims == NULL) return 0;
    for (NSUInteger i = 0; i < array.count; i++) {
        id dim = array[i];
        if (![dim isKindOfClass:[NSNumber class]]) return 0;
        (*dims)[i] = [dim longLongValue];
    }
    return 1;
}

static int flort_shapes_equal(const int64_t *a, size_t a_count,
                              const int64_t *b, size_t b_count) {
    if (a_count != b_count) return 0;
    for (size_t i = 0; i < a_count; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static int flort_spec_from(NSDictionary *schema, NSDictionary *binding, size_t index,
                           int input, flort_spec *spec, char *error, size_t error_len) {
    if (![schema isKindOfClass:[NSDictionary class]] || ![binding isKindOfClass:[NSDictionary class]]) {
        snprintf(error, error_len, "Policy ABI binding mismatch at %zu", index);
        return 0;
    }

    long long schema_index = -1, binding_index = -1;
    char *schema_name = NULL, *binding_schema_name = NULL;
    char *schema_dtype = NULL, *binding_dtype = NULL;
    char *onnx_name = NULL;
    NSString *dtype = nil;
    int64_t *schema_dims = NULL, *binding_dims = NULL;
    size_t schema_ndims = 0, binding_ndims = 0;
    int ok = 0;

    if (!flort_get_string(schema, @"name", &schema_name) ||
        !flort_get_string(schema, @"dtype", &schema_dtype) ||
        !flort_get_string(binding, @"schema_name", &binding_schema_name) ||
        !flort_get_string(binding, @"dtype", &binding_dtype) ||
        !flort_get_string(binding, @"onnx_name", &onnx_name) ||
        !flort_get_ll(schema, @"index", &schema_index) ||
        !flort_get_ll(binding, @"index", &binding_index) ||
        !flort_get_shape(schema, @"shape", &schema_dims, &schema_ndims) ||
        !flort_get_shape(binding, @"shape", &binding_dims, &binding_ndims)) {
        snprintf(error, error_len, "Policy ABI binding mismatch at %zu", index);
        goto done;
    }

    if (schema_index != (long long)index || binding_index != (long long)index ||
        strcmp(schema_name, binding_schema_name) != 0 ||
        strcmp(schema_dtype, binding_dtype) != 0 ||
        !flort_shapes_equal(schema_dims, schema_ndims, binding_dims, binding_ndims)) {
        snprintf(error, error_len, "Policy ABI binding mismatch at %zu", index);
        goto done;
    }

    dtype = [NSString stringWithUTF8String:schema_dtype];
    ONNXTensorElementDataType type = flort_elem(dtype);
    if (type == ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED ||
        (input && type != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT &&
                  type != ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64 &&
                  type != ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8) ||
        (!input && type != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT &&
                   type != ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64)) {
        snprintf(error, error_len, "Unsupported policy %s dtype %s",
                 input ? "input" : "output", schema_dtype);
        goto done;
    }

    size_t bytes = 0;
    if (input) {
        long long schema_bytes = 0;
        if (!flort_get_ll(schema, @"bytes", &schema_bytes) || schema_bytes <= 0) {
            snprintf(error, error_len, "Invalid policy input bytes at %zu", index);
            goto done;
        }
        bytes = (size_t)schema_bytes;
    }

    spec->schema_name = schema_name;
    schema_name = NULL;
    spec->onnx_name = onnx_name;
    onnx_name = NULL;
    spec->dtype = schema_dtype;
    schema_dtype = NULL;
    spec->type = type;
    spec->dims = schema_dims;
    schema_dims = NULL;
    spec->ndims = schema_ndims;
    spec->bytes = bytes;
    ok = 1;

done:
    free(schema_name);
    free(binding_schema_name);
    free(schema_dtype);
    free(binding_dtype);
    free(onnx_name);
    free(schema_dims);
    free(binding_dims);
    return ok;
}

static int flort_read_specs(NSDictionary *schema, NSDictionary *binding,
                            flort_spec **inputs, size_t *input_count,
                            flort_spec **outputs, size_t *output_count,
                            char *error, size_t error_len) {
    NSArray *schema_inputs = schema[@"inputs"];
    NSArray *schema_outputs = schema[@"outputs"];
    NSArray *binding_inputs = binding[@"inputs"];
    NSArray *binding_outputs = binding[@"outputs"];
    if (![schema_inputs isKindOfClass:[NSArray class]] ||
        ![schema_outputs isKindOfClass:[NSArray class]] ||
        ![binding_inputs isKindOfClass:[NSArray class]] ||
        ![binding_outputs isKindOfClass:[NSArray class]]) {
        snprintf(error, error_len, "failed to parse schema/binding JSON");
        return 0;
    }
    if (schema_inputs.count != binding_inputs.count ||
        schema_outputs.count != binding_outputs.count) {
        snprintf(error, error_len, "schema/binding length mismatch");
        return 0;
    }

    size_t in_count = (size_t)schema_inputs.count;
    size_t out_count = (size_t)schema_outputs.count;
    flort_spec *in_specs = calloc(in_count ? in_count : 1, sizeof(flort_spec));
    flort_spec *out_specs = calloc(out_count ? out_count : 1, sizeof(flort_spec));
    if (in_specs == NULL || out_specs == NULL) {
        snprintf(error, error_len, "policy ABI allocation failed");
        free(in_specs);
        free(out_specs);
        return 0;
    }

    for (size_t i = 0; i < in_count; i++) {
        if (!flort_spec_from(schema_inputs[i], binding_inputs[i], i, 1, &in_specs[i],
                             error, error_len)) {
            flort_specs_free(in_specs, in_count);
            flort_specs_free(out_specs, out_count);
            return 0;
        }
    }
    for (size_t i = 0; i < out_count; i++) {
        if (!flort_spec_from(schema_outputs[i], binding_outputs[i], i, 0, &out_specs[i],
                             error, error_len)) {
            flort_specs_free(in_specs, in_count);
            flort_specs_free(out_specs, out_count);
            return 0;
        }
    }

    *inputs = in_specs;
    *input_count = in_count;
    *outputs = out_specs;
    *output_count = out_count;
    return 1;
}

/* ---- AI worker ------------------------------------------------------------ */

/* Resolve one spec against the graph **by name**.  The Java API exposes
 * Map<String, NodeInfo> and OnDeviceOrtPolicy.checkNode (:380-389) looks the
 * tensor up by spec.onnxName, so graph tensor order is irrelevant.  The C API
 * only enumerates names by index: scan for the matching name, then read that
 * entry's dtype/shape. */
static int flort_check_node(flort_policy *policy, int input, size_t index,
                            char *error, size_t error_len) {
    flort_spec *spec = input ? &policy->inputs[index] : &policy->outputs[index];
    OrtSession *graph = input && policy->front ? policy->front : policy->session;
    OrtAllocator *allocator = NULL;
    OrtTypeInfo *type_info = NULL;
    size_t graph_count = 0;
    size_t graph_index = 0;
    int found = 0;
    int ok = 0;

    OrtStatus *status = g_api->GetAllocatorWithDefaultOptions(&allocator);
    if (status) {
        flort_format_status("ORT allocator lookup failed", status, error, error_len);
        return 0;
    }
    status = input ? g_api->SessionGetInputCount(graph, &graph_count)
                   : g_api->SessionGetOutputCount(graph, &graph_count);
    if (status) {
        flort_format_status("ORT session node lookup failed", status, error, error_len);
        return 0;
    }
    for (size_t i = 0; i < graph_count; i++) {
        char *name = NULL;
        status = input ? g_api->SessionGetInputName(graph, i, allocator, &name)
                       : g_api->SessionGetOutputName(graph, i, allocator, &name);
        if (status) {
            flort_format_status("ORT session node lookup failed", status, error, error_len);
            if (name != NULL) (void)g_api->AllocatorFree(allocator, name);
            return 0;
        }
        int match = name != NULL && strcmp(name, spec->onnx_name) == 0;
        if (name != NULL) (void)g_api->AllocatorFree(allocator, name);
        if (match) {
            graph_index = i;
            found = 1;
            break;
        }
    }
    if (!found) {
        snprintf(error, error_len, "Missing ONNX tensor %s", spec->onnx_name);
        return 0;
    }

    status = input ? g_api->SessionGetInputTypeInfo(graph, graph_index, &type_info)
                   : g_api->SessionGetOutputTypeInfo(graph, graph_index, &type_info);
    if (status) {
        flort_format_status("ORT session type lookup failed", status, error, error_len);
        goto done;
    }
    const OrtTensorTypeAndShapeInfo *tensor_info = NULL;
    status = g_api->CastTypeInfoToTensorInfo(type_info, &tensor_info);
    if (status || tensor_info == NULL) {
        if (status) flort_format_status("ORT type cast failed", status, error, error_len);
        else snprintf(error, error_len, "ONNX dtype/shape mismatch for %s", spec->onnx_name);
        goto done;
    }
    ONNXTensorElementDataType element_type = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
    size_t ndims = 0;
    status = g_api->GetTensorElementType(tensor_info, &element_type);
    if (!status) status = g_api->GetDimensionsCount(tensor_info, &ndims);
    if (status) {
        flort_format_status("ORT type read failed", status, error, error_len);
        goto done;
    }
    int64_t *dims = calloc(ndims ? ndims : 1, sizeof(int64_t));
    if (dims == NULL) {
        snprintf(error, error_len, "ONNX dtype/shape mismatch for %s", spec->onnx_name);
        goto done;
    }
    status = g_api->GetDimensions(tensor_info, dims, ndims);
    if (status) {
        flort_format_status("ORT dimension read failed", status, error, error_len);
        free(dims);
        goto done;
    }
    if (element_type != spec->type || ndims != spec->ndims ||
        !flort_shapes_equal(dims, ndims, spec->dims, spec->ndims)) {
        snprintf(error, error_len, "ONNX dtype/shape mismatch for %s", spec->onnx_name);
        free(dims);
        goto done;
    }
    free(dims);
    ok = 1;

done:
    if (type_info != NULL) g_api->ReleaseTypeInfo(type_info);
    return ok;
}

// In this exact graph inputs_67 feeds only two Gather paths to select_scatter_46.
// Core ML narrows integers to int32, while a candidate UID may use 63 bits.
// Transport row numbers instead. A CPU retry still sees the original task.
enum { UID_INPUT = 67, UID_OUTPUT = 3, UID_ROWS = 6, UID_STEPS = 2 };

static int flort_can_compact_uids(const flort_policy *policy) {
    if (!policy->model_sha256 || strcmp(policy->model_sha256,
            "3fb45b44fd576e0f6efa00f91a7a4d34d7e2fb9de819fb7fea1f9a0338c71850") ||
        policy->input_count <= UID_INPUT || policy->output_count <= UID_OUTPUT) return 0;
    const flort_spec *in = &policy->inputs[UID_INPUT], *out = &policy->outputs[UID_OUTPUT];
    return !strcmp(in->onnx_name, "inputs_67") && in->bytes == UID_ROWS * sizeof(int64_t) &&
           !strcmp(out->onnx_name, "select_scatter_46");
}

static int flort_restore_uids(int64_t *result, const char *original) {
    for (size_t i = 0; i < UID_STEPS; i++) {
        int64_t row = result[i];
        if (row == -1) continue;  // unused action slot
        if (row < 1 || row > UID_ROWS) return 0;
        memcpy(&result[i], original + (row - 1) * sizeof(int64_t), sizeof(int64_t));
    }
    return 1;
}

#include "flort_spatial.inc"

static int flort_open_session(flort_policy *policy, int coreml, char *error, size_t error_len) {
    OrtStatus *status = g_api->CreateSessionOptions(&policy->options);
    if (status) {
        flort_format_status("ORT session options create failed", status, error, error_len);
        return 0;
    }
    status = g_api->SetIntraOpNumThreads(policy->options, 2);
    if (!status) status = g_api->SetSessionGraphOptimizationLevel(policy->options, ORT_ENABLE_ALL);
    if (status) {
        flort_format_status("ORT session options setup failed", status, error, error_len);
        flort_policy_free_ort(policy);
        return 0;
    }

    // A joint request needs the ten-output tail even on CPU retry. The
    // original full policy graph by itself only has eight outputs.
    const int offset = spatial_offset(policy);
    if (offset >= 0 && (coreml || (offset == 0 && policy->output_count == 10))) {
        if (!spatial_open(policy, offset, coreml, error, error_len)) {
            flort_policy_free_ort(policy);
            return 0;
        }
    } else if (coreml) {
        const char *keys[] = {"MLComputeUnits", "ModelFormat"};
        const char *values[] = {"CPUAndGPU", "NeuralNetwork"};
        status = g_api->SessionOptionsAppendExecutionProvider(
            policy->options, "CoreML", keys, values, 2);
        if (status) {
            flort_format_status("CoreML registration failed", status, error, error_len);
            flort_policy_free_ort(policy);
            return 0;
        }
    }
    if (!policy->front) status = g_api->CreateSession(g_env, policy->model_path, policy->options, &policy->session);
    if (status || policy->session == NULL) {
        if (status) flort_format_status("ORT session create failed", status, error, error_len);
        else snprintf(error, error_len, "ORT session create failed");
        flort_policy_free_ort(policy);
        return 0;
    }

    size_t input_count = 0, output_count = 0;
    status = g_api->SessionGetInputCount(policy->front ? policy->front : policy->session, &input_count);
    if (!status) status = g_api->SessionGetOutputCount(policy->session, &output_count);
    if (status) {
        flort_format_status("ORT session shape read failed", status, error, error_len);
        flort_policy_free_ort(policy);
        return 0;
    }
    if (input_count != policy->input_count || output_count != policy->output_count) {
        snprintf(error, error_len, "ONNX graph must have %zu inputs and %zu outputs",
                 policy->input_count, policy->output_count);
        flort_policy_free_ort(policy);
        return 0;
    }
    for (size_t i = 0; i < policy->input_count; i++) {
        if (!flort_check_node(policy, 1, i, error, error_len)) {
            flort_policy_free_ort(policy);
            return 0;
        }
    }
    for (size_t i = 0; i < policy->output_count; i++) {
        if (!flort_check_node(policy, 0, i, error, error_len)) {
            flort_policy_free_ort(policy);
            return 0;
        }
    }

    policy->compact_uids = coreml && !policy->front && flort_can_compact_uids(policy);
    policy->coreml = coreml;
    policy->loaded = 1;
    return 1;
}

static int flort_policy_load(flort_policy *policy, int try_coreml, char *error, size_t error_len) {
    if (policy->loaded) return 1;
    if (g_env == NULL) {
        snprintf(error, error_len, "ORT env create failed: no environment");
        return 0;
    }

    /* The declared identity must match the model bytes before the session is
     * created (OnDeviceOrtPolicy.ensureLoaded -> installVerifiedModel).
     * Nothing is allocated yet, so a mismatch needs no cleanup here. */
    if (policy->model_sha256 != NULL) {
        char actual[CC_SHA256_DIGEST_LENGTH * 2 + 1];
        if (!flort_file_sha256(policy->model_path, actual, error, error_len)) return 0;
        if (strcmp(actual, policy->model_sha256) != 0) {
            snprintf(error, error_len, "Bundled model SHA-256 mismatch: %s", actual);
            return 0;
        }
    }

    if (try_coreml) {
        char reason[512] = {0};
        if (flort_open_session(policy, 1, reason, sizeof(reason))) {
            NSLog(@"[flort] CoreML CPUAndGPU enabled for %s (%s)", policy->model_path,
                  policy->front ? "spatial MLProgram" : "NeuralNetwork");
            return 1;
        }
        NSLog(@"[flort] CoreML setup failed, retrying on CPU: %s", reason);
    }
    return flort_open_session(policy, 0, error, error_len);
}

static void flort_execute_preload(flort_policy *policy, flort_task *task) {
    flort_policy_load(policy, FLORT_COREML, task->error, sizeof(task->error));
}

static void flort_execute_run(flort_policy *policy, flort_task *task) {
    if (!policy->loaded || policy->session == NULL) {
        snprintf(task->error, sizeof(task->error), "session not loaded");
        return;
    }
    if (task->in_count != policy->input_count) {
        snprintf(task->error, sizeof(task->error), "Expected %zu ordered policy tensors",
                 policy->input_count);
        return;
    }

    OrtMemoryInfo *meminfo = NULL;
    OrtStatus *status = g_api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &meminfo);
    if (status) {
        flort_format_status("ORT memory info create failed", status,
                            task->error, sizeof(task->error));
        return;
    }

    int64_t rows[UID_ROWS] = {1, 2, 3, 4, 5, 6};
    const OrtValue **feeds = calloc(policy->input_count ? policy->input_count : 1,
                                    sizeof(OrtValue *));
    if (feeds == NULL) {
        g_api->ReleaseMemoryInfo(meminfo);
        snprintf(task->error, sizeof(task->error), "policy input allocation failed");
        return;
    }
    for (size_t i = 0; i < policy->input_count; i++) {
        flort_spec *spec = &policy->inputs[i];
        if (task->inputs[i].size != spec->bytes) {
            snprintf(task->error, sizeof(task->error),
                     "Bad tensor bytes at %zu (%s)", i, spec->schema_name);
            goto cleanup_inputs;
        }
        OrtValue *value = NULL;
        void *data = task->inputs[i].data;
        if (policy->compact_uids && i == UID_INPUT) data = rows;
        status = g_api->CreateTensorWithDataAsOrtValue(meminfo, data, task->inputs[i].size,
                                                       spec->dims, spec->ndims, spec->type, &value);
        if (status || value == NULL) {
            if (status) {
                flort_format_status("ORTValue init failed", status,
                                    task->error, sizeof(task->error));
            } else {
                snprintf(task->error, sizeof(task->error), "ORTValue init failed");
            }
            goto cleanup_inputs;
        }
        feeds[i] = value;
    }

    OrtValue **outs = calloc(policy->output_count ? policy->output_count : 1,
                             sizeof(OrtValue *));
    if (outs == NULL) {
        snprintf(task->error, sizeof(task->error), "policy output allocation failed");
        goto cleanup_inputs;
    }
    if (policy->front) {
        status = spatial_run(policy, feeds, outs);
    } else {
        status = g_api->Run(policy->session, NULL, policy->input_onnx_names, feeds,
                            policy->input_count, policy->output_onnx_names, policy->output_count, outs);
    }
    for (size_t i = 0; i < policy->input_count; i++) {
        if (feeds[i]) g_api->ReleaseValue((OrtValue *)feeds[i]);
    }
    free(feeds);
    feeds = NULL;
    g_api->ReleaseMemoryInfo(meminfo);
    meminfo = NULL;
    if (status) {
        for (size_t i = 0; i < policy->output_count; i++) {
            if (outs[i]) g_api->ReleaseValue(outs[i]);
        }
        free(outs);
        // Retry only after releasing all partial results. This worker owns the
        // session exclusively and the original task still owns its input bytes.
        if (policy->coreml) {
            NSLog(@"[flort] CoreML run failed, switching to CPU: %s", g_api->GetErrorMessage(status));
            g_api->ReleaseStatus(status);
            flort_policy_free_ort(policy);
            if (flort_policy_load(policy, 0, task->error, sizeof(task->error)))
                flort_execute_run(policy, task);
            return;
        }
        flort_format_status("ORT run failed", status, task->error, sizeof(task->error));
        return;
    }

    task->out_data = calloc(policy->output_count ? policy->output_count : 1, sizeof(char *));
    task->out_len = calloc(policy->output_count ? policy->output_count : 1, sizeof(size_t));
    if (task->out_data == NULL || task->out_len == NULL) {
        snprintf(task->error, sizeof(task->error), "policy result allocation failed");
        goto cleanup_outputs;
    }
    task->out_count = policy->output_count;

    for (size_t i = 0; i < policy->output_count; i++) {
        flort_spec *spec = &policy->outputs[i];
        if (outs[i] == NULL) {
            snprintf(task->error, sizeof(task->error), "Missing policy output %s", spec->schema_name);
            goto cleanup_outputs;
        }
        OrtTensorTypeAndShapeInfo *info = NULL;
        status = g_api->GetTensorTypeAndShape(outs[i], &info);
        if (status || info == NULL) {
            if (status) {
                flort_format_status("ORT result type read failed", status,
                                    task->error, sizeof(task->error));
            } else {
                snprintf(task->error, sizeof(task->error), "Bad policy output %s", spec->schema_name);
            }
            if (info) g_api->ReleaseTensorTypeAndShapeInfo(info);
            goto cleanup_outputs;
        }
        ONNXTensorElementDataType element_type = ONNX_TENSOR_ELEMENT_DATA_TYPE_UNDEFINED;
        size_t ndims = 0, count = 0;
        status = g_api->GetTensorElementType(info, &element_type);
        if (!status) status = g_api->GetDimensionsCount(info, &ndims);
        if (!status) status = g_api->GetTensorShapeElementCount(info, &count);
        int shape_ok = 0;
        int64_t *dims = calloc(ndims ? ndims : 1, sizeof(int64_t));
        if (!status && dims != NULL) {
            status = g_api->GetDimensions(info, dims, ndims);
            if (!status) {
                shape_ok = element_type == spec->type && ndims == spec->ndims &&
                           flort_shapes_equal(dims, ndims, spec->dims, spec->ndims);
            }
        }
        free(dims);
        if (status) {
            flort_format_status("ORT result read failed", status,
                                task->error, sizeof(task->error));
            g_api->ReleaseTensorTypeAndShapeInfo(info);
            g_api->ReleaseValue(outs[i]);
            outs[i] = NULL;
            goto cleanup_outputs;
        }
        if (!shape_ok) {
            snprintf(task->error, sizeof(task->error), "Bad policy output %s", spec->schema_name);
            g_api->ReleaseTensorTypeAndShapeInfo(info);
            g_api->ReleaseValue(outs[i]);
            outs[i] = NULL;
            goto cleanup_outputs;
        }
        size_t element_size = flort_elem_size(element_type);
        if ((i < 2 && count == 0) || element_size == 0) {
            snprintf(task->error, sizeof(task->error), "Empty policy output %s", spec->schema_name);
            g_api->ReleaseTensorTypeAndShapeInfo(info);
            g_api->ReleaseValue(outs[i]);
            outs[i] = NULL;
            goto cleanup_outputs;
        }
        size_t bytes = count * element_size;
        void *data = NULL;
        status = g_api->GetTensorMutableData(outs[i], &data);
        if (status || data == NULL) {
            if (status) {
                flort_format_status("ORT result data read failed", status,
                                    task->error, sizeof(task->error));
            } else {
                snprintf(task->error, sizeof(task->error), "Bad policy output %s", spec->schema_name);
            }
            g_api->ReleaseTensorTypeAndShapeInfo(info);
            g_api->ReleaseValue(outs[i]);
            outs[i] = NULL;
            goto cleanup_outputs;
        }
        task->out_data[i] = malloc(bytes ? bytes : 1);
        if (task->out_data[i] == NULL) {
            snprintf(task->error, sizeof(task->error), "policy result allocation failed");
            g_api->ReleaseTensorTypeAndShapeInfo(info);
            g_api->ReleaseValue(outs[i]);
            outs[i] = NULL;
            goto cleanup_outputs;
        }
        memcpy(task->out_data[i], data, bytes);
        task->out_len[i] = bytes;
        g_api->ReleaseTensorTypeAndShapeInfo(info);
        g_api->ReleaseValue(outs[i]);
        outs[i] = NULL;
    }
    if (policy->compact_uids &&
        (task->out_len[UID_OUTPUT] != UID_STEPS * sizeof(int64_t) ||
         !flort_restore_uids((int64_t *)task->out_data[UID_OUTPUT], task->inputs[UID_INPUT].data))) {
        snprintf(task->error, sizeof(task->error), "Invalid Everlight candidate row");
        goto cleanup_outputs;
    }
    free(outs);
    return;

cleanup_outputs:
    for (size_t i = 0; i < policy->output_count; i++) {
        if (outs[i]) g_api->ReleaseValue(outs[i]);
    }
    free(outs);
    flort_task_release_outputs(task);
    return;

cleanup_inputs:
    for (size_t i = 0; i < policy->input_count; i++) {
        if (feeds[i]) g_api->ReleaseValue((OrtValue *)feeds[i]);
    }
    free(feeds);
    g_api->ReleaseMemoryInfo(meminfo);
}

static void *flort_worker_main(void *argument) {
    flort_policy *policy = (flort_policy *)argument;
    for (;;) {
        pthread_mutex_lock(&policy->lock);
        while (!policy->closing && policy->head == NULL) {
            pthread_cond_wait(&policy->work, &policy->lock);
        }
        if (policy->head == NULL) {
            pthread_mutex_unlock(&policy->lock);
            break;
        }
        flort_task *task = policy->head;
        policy->head = task->next;
        if (policy->head == NULL) policy->tail = NULL;
        policy->queued--;
        pthread_mutex_unlock(&policy->lock);

        @autoreleasepool {
            if (task->kind == FLORT_TASK_PRELOAD) flort_execute_preload(policy, task);
            else flort_execute_run(policy, task);
        }

        pthread_mutex_lock(&task->lock);
        task->done = 1;
        pthread_cond_signal(&task->cond);
        pthread_mutex_unlock(&task->lock);
    }

    /* terminated(): the queue is drained, so no run can still use the session. */
    flort_policy_free_ort(policy);
    flort_policy_release(policy);
    return NULL;
}

static flort_policy *flort_policy_create(const char *model_path, const char *model_sha256,
                                         const char *schema_json, const char *binding_json,
                                         flort_spec *inputs, size_t input_count,
                                         flort_spec *outputs, size_t output_count,
                                         char *error, size_t error_len) {
    flort_policy *policy = calloc(1, sizeof(flort_policy));
    if (policy == NULL) {
        snprintf(error, error_len, "policy allocation failed");
        return NULL;
    }
    policy->model_path = strdup(model_path);
    if (model_sha256 != NULL) policy->model_sha256 = strdup(model_sha256);
    policy->schema_json = strdup(schema_json);
    policy->binding_json = strdup(binding_json);
    policy->input_onnx_names = calloc(input_count ? input_count : 1, sizeof(char *));
    policy->output_onnx_names = calloc(output_count ? output_count : 1, sizeof(char *));
    if (policy->model_path == NULL || (model_sha256 != NULL && policy->model_sha256 == NULL) ||
        policy->schema_json == NULL || policy->binding_json == NULL ||
        policy->input_onnx_names == NULL || policy->output_onnx_names == NULL) {
        snprintf(error, error_len, "policy allocation failed");
        free(policy->model_path);
        free(policy->model_sha256);
        free(policy->schema_json);
        free(policy->binding_json);
        free(policy->input_onnx_names);
        free(policy->output_onnx_names);
        free(policy);
        return NULL;
    }
    for (size_t i = 0; i < input_count; i++) policy->input_onnx_names[i] = inputs[i].onnx_name;
    for (size_t i = 0; i < output_count; i++) policy->output_onnx_names[i] = outputs[i].onnx_name;

    policy->inputs = inputs;
    policy->input_count = input_count;
    policy->outputs = outputs;
    policy->output_count = output_count;
    atomic_init(&policy->refs, 2);   /* creator + AI worker */
    pthread_mutex_init(&policy->lock, NULL);
    pthread_cond_init(&policy->work, NULL);
    if (pthread_create(&policy->worker, NULL, flort_worker_main, policy) != 0) {
        snprintf(error, error_len, "policy worker start failed");
        pthread_mutex_destroy(&policy->lock);
        pthread_cond_destroy(&policy->work);
        free(policy->input_onnx_names);
        free(policy->output_onnx_names);
        free(policy->model_path);
        free(policy->model_sha256);
        free(policy->schema_json);
        free(policy->binding_json);
        free(policy);
        return NULL;
    }
    return policy;
}

/* ---- Python: lease and entry points -------------------------------------- */

static void flort_lease_dealloc(flort_lease *self) {
    flort_policy_release(self->policy);
    free(self->ai_id);
    free(self->sha256);
    Py_TYPE(self)->tp_free((PyObject *)self);
}

static PyObject *flort_acquire(PyObject *self, PyObject *args) {
    (void)self;
    (void)args;
    flort_lease *lease = PyObject_New(flort_lease, &flort_lease_type);
    if (lease == NULL) return NULL;
    lease->policy = NULL;
    lease->generation = 0;
    lease->ai_id = NULL;
    lease->sha256 = NULL;
    pthread_mutex_lock(&g_state_lock);
    lease->policy = g_published;
    lease->generation = g_generation;
    /* Immutable snapshot: a later switch must not rewrite an acquired lease. */
    if (g_selected_ai_id != NULL) lease->ai_id = strdup(g_selected_ai_id);
    if (g_selected_sha256 != NULL) lease->sha256 = strdup(g_selected_sha256);
    if (lease->policy) flort_policy_retain(lease->policy);
    pthread_mutex_unlock(&g_state_lock);
    return (PyObject *)lease;
}

/* Read-only identity view of an acquired lease.  Consumers must treat the
 * generation as the single model generation: it is never compared against a
 * battle/epoch generation, and ai_id never substitutes for policy identity. */
static PyObject *flort_lease_info(PyObject *self, PyObject *args) {
    (void)self;
    PyObject *object = NULL;
    if (!PyArg_ParseTuple(args, "O", &object)) return NULL;
    if (!PyObject_TypeCheck(object, &flort_lease_type)) {
        PyErr_SetString(PyExc_TypeError, "lease_info expects a lease from acquire()");
        return NULL;
    }
    flort_lease *lease = (flort_lease *)object;
    PyObject *info = PyDict_New();
    if (info == NULL) return NULL;
    PyObject *value = lease->ai_id ? PyUnicode_FromString(lease->ai_id) : Py_None;
    if (value == NULL) goto error;
    if (value == Py_None) Py_INCREF(Py_None);
    if (PyDict_SetItemString(info, "ai_id", value) < 0) {
        Py_DECREF(value);
        goto error;
    }
    Py_DECREF(value);
    value = lease->sha256 ? PyUnicode_FromString(lease->sha256) : Py_None;
    if (value == NULL) goto error;
    if (value == Py_None) Py_INCREF(Py_None);
    if (PyDict_SetItemString(info, "model_sha256", value) < 0) {
        Py_DECREF(value);
        goto error;
    }
    Py_DECREF(value);
    value = PyLong_FromUnsignedLong(lease->generation);
    if (value == NULL) goto error;
    if (PyDict_SetItemString(info, "generation", value) < 0) {
        Py_DECREF(value);
        goto error;
    }
    Py_DECREF(value);
    return info;

error:
    Py_DECREF(info);
    return NULL;
}

/* The same acquired owner supplies the tensor ABI and the ORT session. */
static PyObject *flort_lease_abi(PyObject *self, PyObject *object) {
    (void)self;
    if (!PyObject_TypeCheck(object, &flort_lease_type)) {
        PyErr_SetString(PyExc_TypeError, "lease_abi expects a lease from acquire()");
        return NULL;
    }
    flort_lease *lease = (flort_lease *)object;
    if (lease->policy == NULL) {
        PyErr_SetString(PyExc_RuntimeError, "policy ABI unavailable");
        return NULL;
    }
    return Py_BuildValue("(sss)", lease->policy->schema_json, lease->policy->binding_json, lease->ai_id);
}

static PyObject *flort_is_current(PyObject *self, PyObject *args) {
    (void)self;
    PyObject *object = NULL;
    if (!PyArg_ParseTuple(args, "O", &object)) return NULL;
    if (!PyObject_TypeCheck(object, &flort_lease_type)) {
        PyErr_SetString(PyExc_TypeError, "is_current expects a lease from acquire()");
        return NULL;
    }
    flort_lease *lease = (flort_lease *)object;
    int current = 0;
    pthread_mutex_lock(&g_state_lock);
    current = lease->policy != NULL && lease->policy == g_published &&
              lease->generation == g_generation;
    pthread_mutex_unlock(&g_state_lock);
    return PyBool_FromLong(current);
}

/* Pin each immutable item independently. The caller may mutate the list while waiting. */
static int flort_snapshot_payloads(flort_policy *policy, PyObject *payloads,
                                   flort_task *task, char *error, size_t error_len) {
    if (!PyList_Check(payloads)) {
        snprintf(error, error_len, "run expects a list of bytes payloads");
        return 0;
    }
    Py_ssize_t count = PyList_GET_SIZE(payloads);
    if ((size_t)count != policy->input_count) {
        snprintf(error, error_len, "Expected %zu ordered policy tensors", policy->input_count);
        return 0;
    }
    task->inputs = calloc(count ? (size_t)count : 1, sizeof(*task->inputs));
    if (!task->inputs) {
        snprintf(error, error_len, "policy input allocation failed");
        return 0;
    }
    for (Py_ssize_t i = 0; i < count; i++) {
        PyObject *item = PyList_GET_ITEM(payloads, i);
        if (!PyBytes_Check(item)) {
            snprintf(error, error_len, "policy tensor %zd is not bytes", i);
            flort_task_release_inputs(task);
            return 0;
        }
        task->inputs[i] = (flort_input){
            .owner = Py_NewRef(item),
            .data = PyBytes_AS_STRING(item),
            .size = (size_t)PyBytes_GET_SIZE(item),
        };
        task->in_count++;
    }
    return 1;
}

/* Consumes one retained reference on every return path. */
static PyObject *flort_execute(flort_policy *policy, PyObject *payloads) {
    flort_task task;
    flort_task_init(&task, FLORT_TASK_RUN);
    char error[256];
    if (!flort_snapshot_payloads(policy, payloads, &task, error, sizeof(error))) {
        flort_task_destroy(&task);
        flort_policy_release(policy);
        PyErr_SetString(PyExc_RuntimeError, error);
        return NULL;
    }
    if (flort_policy_enqueue(policy, &task, error, sizeof(error)) != 0) {
        flort_task_release_inputs(&task);
        flort_task_destroy(&task);
        flort_policy_release(policy);
        PyErr_SetString(PyExc_RuntimeError, error);
        return NULL;
    }

    flort_wait_task(&task);

    PyObject *result = NULL;
    if (task.error[0] != '\0') {
        PyErr_SetString(PyExc_RuntimeError, task.error);
    } else {
        result = PyList_New((Py_ssize_t)task.out_count);
        if (result != NULL) {
            for (size_t i = 0; i < task.out_count; i++) {
                PyObject *blob = PyBytes_FromStringAndSize(task.out_data[i],
                                                           (Py_ssize_t)task.out_len[i]);
                if (blob == NULL) {
                    Py_DECREF(result);
                    result = NULL;
                    break;
                }
                PyList_SET_ITEM(result, (Py_ssize_t)i, blob);
            }
        }
    }

    flort_task_release_inputs(&task);
    flort_task_release_outputs(&task);
    flort_task_destroy(&task);
    flort_policy_release(policy);
    return result;
}

static PyObject *flort_run(PyObject *self, PyObject *args) {
    (void)self;
    PyObject *payloads = NULL;
    PyObject *lease_object = NULL;
    Py_ssize_t argc = PyTuple_GET_SIZE(args);
    if (argc == 1) {
        if (!PyArg_ParseTuple(args, "O", &payloads)) return NULL;
    } else if (argc == 2) {
        if (!PyArg_ParseTuple(args, "OO", &payloads, &lease_object)) return NULL;
    } else {
        PyErr_SetString(PyExc_TypeError, "run(payloads[, lease]) expects one or two arguments");
        return NULL;
    }

    flort_policy *policy = NULL;
    if (lease_object != NULL) {
        if (!PyObject_TypeCheck(lease_object, &flort_lease_type)) {
            PyErr_SetString(PyExc_TypeError, "run lease must be an opaque policy lease");
            return NULL;
        }
        flort_lease *lease = (flort_lease *)lease_object;
        int current = 0;
        pthread_mutex_lock(&g_state_lock);
        current = lease->policy != NULL && lease->policy == g_published &&
                  lease->generation == g_generation;
        if (current) {
            policy = lease->policy;
            flort_policy_retain(policy);
        }
        pthread_mutex_unlock(&g_state_lock);
        if (!current) {
            PyErr_SetString(PyExc_RuntimeError, "policy lease is not current");
            return NULL;
        }
    } else {
        pthread_mutex_lock(&g_state_lock);
        policy = g_published;
        if (policy) flort_policy_retain(policy);
        pthread_mutex_unlock(&g_state_lock);
        if (policy == NULL) {
            PyErr_SetString(PyExc_RuntimeError, "session not loaded");
            return NULL;
        }
    }

    return flort_execute(policy, payloads);
}

static flort_policy *flort_prepare(const char *model_path, const char *model_sha256,
                                   const char *schema_json, const char *binding_json,
                                   char *error, size_t error_len) {
    flort_policy *candidate = NULL;
    int ok = 0;

    @autoreleasepool {
        NSError *json_error = nil;
        NSDictionary *schema = [NSJSONSerialization
            JSONObjectWithData:[NSData dataWithBytes:schema_json length:strlen(schema_json)]
                       options:0 error:&json_error];
        NSDictionary *binding = [NSJSONSerialization
            JSONObjectWithData:[NSData dataWithBytes:binding_json length:strlen(binding_json)]
                       options:0 error:&json_error];
        if (![schema isKindOfClass:[NSDictionary class]] ||
            ![binding isKindOfClass:[NSDictionary class]]) {
            snprintf(error, error_len, "failed to parse schema/binding JSON");
        } else {
            flort_spec *inputs = NULL, *outputs = NULL;
            size_t input_count = 0, output_count = 0;
            if (flort_read_specs(schema, binding, &inputs, &input_count,
                                 &outputs, &output_count, error, error_len)) {
                candidate = flort_policy_create(model_path, model_sha256, schema_json, binding_json,
                                                inputs, input_count, outputs, output_count,
                                                error, error_len);
                if (candidate == NULL) {
                    flort_specs_free(inputs, input_count);
                    flort_specs_free(outputs, output_count);
                }
            }
        }
    }

    if (candidate != NULL) {
        flort_task task;
        flort_task_init(&task, FLORT_TASK_PRELOAD);
        if (flort_policy_enqueue(candidate, &task, error, error_len) != 0) {
            flort_task_destroy(&task);
        } else {
            flort_wait_task(&task);
            flort_task_destroy(&task);
            if (task.error[0] != '\0') snprintf(error, error_len, "%s", task.error);
            else ok = 1;
        }
    }

    if (!ok && candidate) {
        flort_policy_close(candidate);
        flort_policy_release(candidate);
        return NULL;
    }
    return candidate;
}

/* Analysis has a private worker. It never changes the selected AI or its leases. */
static void flort_close_analysis(PyObject *capsule) {
    flort_policy *policy = PyCapsule_GetPointer(capsule, "_flort.analysis");
    flort_policy_close(policy);
    flort_policy_release(policy);
}

static PyObject *flort_analyze(PyObject *capsule, PyObject *payloads) {
    flort_policy *policy = PyCapsule_GetPointer(capsule, "_flort.analysis");
    if (!policy) return NULL;
    flort_policy_retain(policy);
    return flort_execute(policy, payloads);
}

static PyObject *flort_open_analysis(PyObject *self, PyObject *args) {
    (void)self;
    const char *path, *schema, *binding, *digest;
    if (!PyArg_ParseTuple(args, "ssss", &path, &schema, &binding, &digest)) return NULL;
    char error[512] = {0};
    flort_policy *policy = flort_prepare(path, digest, schema, binding, error, sizeof(error));
    if (!policy) {
        PyErr_SetString(PyExc_RuntimeError, error);
        return NULL;
    }
    PyObject *capsule = PyCapsule_New(policy, "_flort.analysis", flort_close_analysis);
    if (!capsule) {
        flort_policy_close(policy);
        flort_policy_release(policy);
        return NULL;
    }
    static PyMethodDef method = {"analyze", flort_analyze, METH_O, NULL};
    PyObject *call = PyCFunction_New(&method, capsule);
    Py_DECREF(capsule);
    return call;
}

static PyObject *flort_load(PyObject *self, PyObject *args) {
    (void)self;
    const char *model_path = NULL, *schema_json = NULL, *binding_json = NULL;
    const char *ai_id = NULL, *model_sha256 = NULL;
    Py_ssize_t argc = PyTuple_GET_SIZE(args);
    if (argc == 3) {
        if (!PyArg_ParseTuple(args, "sss", &model_path, &schema_json, &binding_json)) return NULL;
    } else if (argc == 5) {
        if (!PyArg_ParseTuple(args, "sssss", &model_path, &schema_json, &binding_json,
                              &ai_id, &model_sha256)) return NULL;
    } else {
        PyErr_SetString(PyExc_TypeError,
                        "load(model_path, schema_json, binding_json[, ai_id, model_sha256]) "
                        "expects three or five arguments");
        return NULL;
    }
    if (g_api == NULL) {
        PyErr_SetString(PyExc_RuntimeError, "ORT API unavailable");
        return NULL;
    }

    if (ai_id != NULL) {
        /* ModelSpec validates the identity eagerly: a missing id or a malformed
         * SHA-256 cannot select a model (OnDeviceOrtPolicy.java:79). */
        if (ai_id[0] == '\0') {
            PyErr_SetString(PyExc_ValueError, "Missing AI id");
            return NULL;
        }
        if (!flort_sha256_text(model_sha256)) {
            PyErr_SetString(PyExc_ValueError,
                            "Invalid model sha256 (expected 64 lowercase hex digits)");
            return NULL;
        }

        int joined = 0;
        int joined_ok = 0;
        char joined_error[512];
        joined_error[0] = '\0';
        pthread_mutex_lock(&g_state_lock);
        if (flort_selection_matches(g_pending, ai_id, model_sha256)) {
            /* An identical selection is already in flight: share its outcome
             * instead of preparing a second candidate (GameOrtBootstrap:73-76).
             * The owner runs on another Python thread, so wait without the GIL;
             * the state mutex is dropped before the GIL is reacquired. */
            flort_selection *join = g_pending;
            flort_selection_retain(join);
            joined = 1;
            Py_BEGIN_ALLOW_THREADS
            while (!join->done) pthread_cond_wait(&g_state_cond, &g_state_lock);
            joined_ok = join->ok;
            snprintf(joined_error, sizeof(joined_error), "%s", join->error);
            flort_selection_release(join);
            pthread_mutex_unlock(&g_state_lock);
            Py_END_ALLOW_THREADS
        } else if (g_published != NULL && g_selected_ai_id != NULL &&
                   g_selected_sha256 != NULL &&
                   strcmp(ai_id, g_selected_ai_id) == 0 &&
                   strcmp(model_sha256, g_selected_sha256) == 0) {
            /* Reselecting the committed model supersedes a different pending
             * load without closing the working policy or changing its
             * generation (GameOrtBootstrap:77-86).  That policy is already
             * loaded, so its preload() is a no-op. */
            g_selection_request++;
            flort_pending_supersede_locked();
            pthread_mutex_unlock(&g_state_lock);
            Py_RETURN_NONE;
        } else {
            pthread_mutex_unlock(&g_state_lock);
        }
        if (joined) {
            if (joined_ok) Py_RETURN_NONE;
            PyErr_SetString(PyExc_RuntimeError, joined_error);
            return NULL;
        }
    }

    /* A real switch.  Register the selection before preparing so duplicates
     * join it and a newer call supersedes it (GameOrtBootstrap:88-96); the
     * request token still gates publication. */
    flort_selection *selection = NULL;
    unsigned long request = 0;
    pthread_mutex_lock(&g_state_lock);
    request = ++g_selection_request;
    flort_pending_supersede_locked();
    if (ai_id != NULL) {
        selection = flort_selection_create(request, ai_id, model_sha256);
        if (selection != NULL) {
            flort_selection_retain(selection);   /* publication reference */
            g_pending = selection;
        }
    }
    pthread_mutex_unlock(&g_state_lock);
    if (ai_id != NULL && selection == NULL) {
        PyErr_SetString(PyExc_RuntimeError, "policy allocation failed");
        return NULL;
    }

    char error[512] = {0};
    flort_policy *candidate = flort_prepare(model_path, model_sha256, schema_json, binding_json,
                                            error, sizeof(error));
    int ok = candidate != NULL;
    flort_policy *previous = NULL;
    if (ok) {
        pthread_mutex_lock(&g_state_lock);
        if (request != g_selection_request) {
            snprintf(error, sizeof(error), "AI model selection was superseded");
        } else {
            previous = g_published;
            g_published = candidate;          /* transfer the creator reference */
            candidate = NULL;
            g_generation++;
            flort_identity_set_locked(ai_id, model_sha256);
            flort_pending_finish_locked(selection, 1, NULL);
        }
        pthread_mutex_unlock(&g_state_lock);
        ok = candidate == NULL;
    }

    if (candidate != NULL) {
        /* Never published: the failed or superseded candidate is closed and
         * released exactly once, leaving the old policy and generation alone. */
        flort_policy_close(candidate);
        flort_policy_release(candidate);
        candidate = NULL;
    }
    if (!ok) {
        pthread_mutex_lock(&g_state_lock);
        flort_pending_finish_locked(selection, 0, error);
        pthread_mutex_unlock(&g_state_lock);
    }
    if (selection != NULL) flort_selection_release(selection);   /* creator */
    if (previous != NULL) {
        flort_policy_close(previous);
        flort_policy_release(previous);   /* drop the publication reference */
    }
    if (!ok) {
        PyErr_SetString(PyExc_RuntimeError, error);
        return NULL;
    }
    Py_RETURN_NONE;
}

static PyMethodDef flort_methods[] = {
    {"open_analysis", flort_open_analysis, METH_VARARGS, "Open a private inference session."},
    {"load", flort_load, METH_VARARGS,
     "load(model_path, schema_json, binding_json[, ai_id, model_sha256]) -> None"},
    {"run", flort_run, METH_VARARGS, "run(list_of_bytes[, lease]) -> list_of_bytes"},
    {"acquire", flort_acquire, METH_NOARGS, "acquire() -> policy lease"},
    {"is_current", flort_is_current, METH_VARARGS, "is_current(lease) -> bool"},
    {"lease_abi", flort_lease_abi, METH_O, "lease_abi(lease) -> (schema_json, binding_json, ai_id)"},
    {"lease_info", flort_lease_info, METH_VARARGS,
     "lease_info(lease) -> {ai_id, model_sha256, generation}"},
    {NULL, NULL, 0, NULL}
};

static struct PyModuleDef flort_module = {
    PyModuleDef_HEAD_INIT,
    .m_name = "_flort",
    .m_doc = "onnxruntime C-API bridge for the AI full loop",
    .m_size = -1,
    .m_methods = flort_methods,
    .m_slots = NULL,
    .m_traverse = NULL,
    .m_clear = NULL,
    .m_free = NULL,
};

static void flort_module_free(void *module) {
    (void)module;
    flort_policy *previous = NULL;
    pthread_mutex_lock(&g_state_lock);
    previous = g_published;
    g_published = NULL;
    flort_pending_supersede_locked();
    flort_identity_set_locked(NULL, NULL);
    pthread_mutex_unlock(&g_state_lock);
    if (previous != NULL) {
        flort_policy_close(previous);
        flort_policy_release(previous);
    }
}

PyMODINIT_FUNC PyInit__flort(void) {
    flort_lease_type.tp_name = "flort.PolicyLease";
    flort_lease_type.tp_basicsize = sizeof(flort_lease);
    flort_lease_type.tp_dealloc = (destructor)flort_lease_dealloc;
    flort_lease_type.tp_flags = Py_TPFLAGS_DEFAULT;
    flort_lease_type.tp_doc = "Opaque immutable policy identity and committed model generation";
    if (PyType_Ready(&flort_lease_type) < 0) return NULL;
    flort_module.m_free = flort_module_free;
    PyObject *m = PyModule_Create(&flort_module);
    if (!m) return NULL;
    PyModule_AddStringConstant(m, "version", OrtGetApiBase()->GetVersionString());

    g_api = OrtGetApiBase()->GetApi(ORT_API_VERSION);
    if (g_api != NULL && g_env == NULL) {
        OrtStatus *status = g_api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "flort", &g_env);
        if (status != NULL) {
            g_api->ReleaseStatus(status);
            g_env = NULL;
        }
    }
    return m;
}
