// FLPlatformRuntime.mm — Objective-C++ implementation of the contract.
//
// See FLPlatformRuntime.h for the contract.  It implements every member of
// platform-runtime-interface.md, routes `infer` through the `_flort` ORT-session
// builtin, and routes the frame/action/telemetry members through
// `FLProbeNativeRunner` (real verb wiring) or the fail-closed `FLNativeRunnerStub`
// when no transport is attached.

#include <Python.h>

#import "FLPlatformRuntime.h"

#import <Foundation/Foundation.h>
#import <os/log.h>

#include <string.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <time.h>
#include <limits.h>
#include <pthread.h>
#include <limits.h>

NSString *const FLPlatformRuntimeErrorDomain = @"FLPlatformRuntimeError";

// The 89 model inputs produced by mobile_fair_app.MobileFair.ordered_inputs.
static const NSUInteger kDecisionInputCount = 89;
// The three runtime-owned recurrent inputs appended before the 92-input ORT run.
static const NSUInteger kRecurrentWidth = 512;
// RecurrentPolicySession.java:22-23: FIRST_INFERENCE_TICK = 90,
// INFERENCE_TICK_STRIDE = 5. The runtime owns the same absolute tick grid.
static const int64_t kPolicyFirstTick = 90;
static const int64_t kPolicyTickStride = 5;

static const char *kLogSubsystem = "firstlight.runtime";

#pragma mark - errors

static NSError *FLError(NSString *message) {
    return [NSError errorWithDomain:FLPlatformRuntimeErrorDomain
                               code:1
                           userInfo:@{NSLocalizedDescriptionKey : message}];
}

/// Converts (and clears) the pending Python exception into an NSError.
static NSError *FLErrorFromPython(void) {
    PyObject *type = NULL, *value = NULL, *traceback = NULL;
    PyErr_Fetch(&type, &value, &traceback);
    PyErr_NormalizeException(&type, &value, &traceback);
    NSString *description = nil;
    if (value) {
        PyObject *text = PyObject_Str(value);
        if (text) {
            const char *utf8 = PyUnicode_AsUTF8(text);
            if (utf8) description = [NSString stringWithUTF8String:utf8];
            Py_DECREF(text);
        }
    }
    Py_XDECREF(type);
    Py_XDECREF(value);
    Py_XDECREF(traceback);
    return FLError(description ?: @"_flort call failed");
}

#pragma mark - _flort (ORT session) access

/// Runs one 92-input inference through the `_flort` builtin and returns the 8
/// raw output tensors (little-endian bytes, binding order).  The caller owns the
/// returned array.  `error` receives a Python-derived NSError on failure.
static NSArray<NSData *> *FLCallFlortRun(NSArray<NSData *> *payloads, PyObject *lease,
                                         NSError **error) {
    PyObject *flort = PyImport_ImportModule("_flort");
    if (!flort) {
        if (error) *error = FLErrorFromPython();
        return nil;
    }
    PyObject *list = PyList_New((Py_ssize_t)payloads.count);
    if (!list) {
        Py_DECREF(flort);
        if (error) *error = FLErrorFromPython();
        return nil;
    }
    for (NSUInteger i = 0; i < payloads.count; i++) {
        NSData *data = payloads[i];
        PyObject *bytes = PyBytes_FromStringAndSize((const char *)data.bytes, (Py_ssize_t)data.length);
        if (!bytes) {
            Py_DECREF(list);
            Py_DECREF(flort);
            if (error) *error = FLErrorFromPython();
            return nil;
        }
        PyList_SET_ITEM(list, (Py_ssize_t)i, bytes);  // steals `bytes`
    }
    // With a lease the two-argument entry re-checks that the lease's policy is
    // still the published one and its model generation is current
    // (flort_bridge_c.m `run`; the iOS form of GameOrtBootstrap.isCurrent), so
    // a switch during the battle refuses the step instead of running on the new
    // model. Without a lease the legacy one-argument form uses g_published.
    PyObject *result = lease != NULL
        ? PyObject_CallMethod(flort, "run", "OO", list, lease)
        : PyObject_CallMethod(flort, "run", "O", list);
    Py_DECREF(list);
    Py_DECREF(flort);
    if (!result) {
        if (error) *error = FLErrorFromPython();
        return nil;
    }
    if (!PyList_Check(result)) {
        Py_DECREF(result);
        if (error) *error = FLError(@"_flort.run did not return a list");
        return nil;
    }
    NSMutableArray<NSData *> *outputs = [NSMutableArray arrayWithCapacity:(NSUInteger)PyList_Size(result)];
    for (Py_ssize_t i = 0; i < PyList_Size(result); i++) {
        PyObject *item = PyList_GetItem(result, i);
        char *buffer = NULL;
        Py_ssize_t length = 0;
        if (PyBytes_AsStringAndSize(item, &buffer, &length) < 0) {
            Py_DECREF(result);
            if (error) *error = FLErrorFromPython();
            return nil;
        }
        [outputs addObject:[NSData dataWithBytes:buffer length:(NSUInteger)length]];
    }
    Py_DECREF(result);
    return outputs;
}

/// Drops one reference to a `_flort` policy lease.  The battle worker's finally
/// runs after it released the GIL (java:121 runs on the worker thread, not
/// inside a Python call), so the reference is released under a re-entrant
/// PyGILState_Ensure.  Guarded by Py_IsInitialized so a late owner never touches
/// a finalized interpreter.
static void FLLeaseRelease(PyObject *lease) {
    if (lease == NULL || !Py_IsInitialized()) return;
    PyGILState_STATE gil = PyGILState_Ensure();
    Py_DECREF(lease);
    PyGILState_Release(gil);
}

#pragma mark - ABI metadata + tensor decoding

static NSUInteger FLShapeCount(NSArray *shape) {
    NSUInteger count = 1;
    for (NSNumber *dimension in shape) {
        long long value = dimension.longLongValue;
        if (value <= 0) return 0;
        count *= (NSUInteger)value;
    }
    return count;
}

/// The built-in 8-output table, identical to binding_fullshape_uint8.json.
static NSArray<NSDictionary *> *FLDefaultOutputs(void) {
    return @[
        @{@"name" : @"gate", @"dtype" : @"int64", @"shape" : @[ @1 ]},
        @{@"name" : @"micro_action_count", @"dtype" : @"int64", @"shape" : @[ @1 ]},
        @{@"name" : @"candidate_index", @"dtype" : @"int64", @"shape" : @[ @1, @2 ]},
        @{@"name" : @"candidate_uid", @"dtype" : @"int64", @"shape" : @[ @1, @2 ]},
        @{@"name" : @"target_cell", @"dtype" : @"int64", @"shape" : @[ @1, @2 ]},
        @{@"name" : @"delay_offset_bin", @"dtype" : @"int64", @"shape" : @[ @1, @2 ]},
        @{@"name" : @"next_hidden", @"dtype" : @"float32", @"shape" : @[ @1, @512 ]},
        @{@"name" : @"next_cell", @"dtype" : @"float32", @"shape" : @[ @1, @512 ]},
    ];
}

/// Parses `binding_fullshape_uint8.json` output order; falls back to the ABI table.
static NSArray<NSDictionary *> *FLParseBindingOutputs(NSString *bindingJSON) {
    if (bindingJSON.length == 0) return FLDefaultOutputs();
    NSData *data = [bindingJSON dataUsingEncoding:NSUTF8StringEncoding];
    id root = data ? [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL] : nil;
    NSArray *outputs = [root isKindOfClass:[NSDictionary class]] ? root[@"outputs"] : nil;
    if (![outputs isKindOfClass:[NSArray class]] || outputs.count == 0) return FLDefaultOutputs();
    NSMutableArray<NSDictionary *> *result = [NSMutableArray arrayWithCapacity:outputs.count];
    for (id entry in outputs) {
        if (![entry isKindOfClass:[NSDictionary class]]) continue;
        NSString *name = entry[@"schema_name"] ?: entry[@"name"];
        NSArray *shape = entry[@"shape"];
        NSString *dtype = entry[@"dtype"];
        if (!name || !shape || !dtype) continue;
        [result addObject:@{@"name" : name, @"dtype" : dtype, @"shape" : shape}];
    }
    return result.count ? result : FLDefaultOutputs();
}

static NSDictionary *FLOutputNamed(NSArray<NSDictionary *> *outputs, NSString *name) {
    for (NSDictionary *entry in outputs) {
        if ([entry[@"name"] isEqualToString:name]) return entry;
    }
    return nil;
}

static NSUInteger FLRecurrentBytes(NSArray<NSDictionary *> *outputs) {
    NSDictionary *hidden = FLOutputNamed(outputs, @"next_hidden");
    NSDictionary *cell = FLOutputNamed(outputs, @"next_cell");
    if (![hidden[@"dtype"] isEqualToString:@"float32"] || ![cell[@"dtype"] isEqualToString:@"float32"] ||
        ![hidden[@"shape"] isEqual:cell[@"shape"]]) return 0;
    return FLShapeCount(hidden[@"shape"]) * sizeof(float);
}

/// Decodes one little-endian int64 tensor into a scalar (count == 1) or an array.
static id FLDecodeInt64Tensor(NSData *data, NSDictionary *spec, NSError **error) {
    NSString *dtype = spec[@"dtype"];
    if (![dtype isEqualToString:@"int64"]) {
        if (error) *error = FLError([NSString stringWithFormat:@"unsupported decision dtype %@", dtype]);
        return nil;
    }
    NSUInteger count = FLShapeCount(spec[@"shape"]);
    if (data.length < count * sizeof(int64_t)) {
        if (error) *error = FLError(@"decision tensor shorter than its declared shape");
        return nil;
    }
    const uint8_t *base = (const uint8_t *)data.bytes;
    if (count == 1) {
        int64_t value = 0;
        memcpy(&value, base, sizeof(value));
        return @(value);
    }
    NSMutableArray<NSNumber *> *values = [NSMutableArray arrayWithCapacity:count];
    for (NSUInteger i = 0; i < count; i++) {
        int64_t value = 0;
        memcpy(&value, base + i * sizeof(int64_t), sizeof(value));
        [values addObject:@(value)];
    }
    return values;
}

#pragma mark - native runner stub

@implementation FLNativeRunnerStub

- (instancetype)init {
    if ((self = [super init])) {
        _fixtureEnabled = NO;
    }
    return self;
}

- (nullable NSString *)nextFrameGeneration:(int64_t)generation tick:(int64_t)tick {
    (void)generation;
    (void)tick;
    // Fail-closed: a real runner returns the {"ordinary","rich"} snapshot here.
    return self.fixtureEnabled ? self.fixtureSnapshotJSON : nil;
}

- (nullable NSString *)queueActionGeneration:(int64_t)generation
                                observedTick:(int64_t)observedTick
                                     dueTick:(int64_t)dueTick
                                    relative:(BOOL)relative
                                   handIndex:(int64_t)handIndex
                                cardGlobalId:(int64_t)cardGlobalId
                                           x:(int64_t)x
                                           y:(int64_t)y
                                   isAbility:(BOOL)isAbility
                                 objectIndex:(int64_t)objectIndex
                              secondaryIndex:(int64_t)secondaryIndex {
    (void)generation; (void)observedTick; (void)dueTick; (void)handIndex; (void)cardGlobalId;
    (void)x; (void)y; (void)isAbility; (void)objectIndex; (void)secondaryIndex;
    if (self.fixtureEnabled) {
        return @"{\"ok\":true,\"stub\":true}";
    }
    return @"{\"ok\":false,\"error\":\"native runner stub: no engine attached\"}";
}

- (void)recordNativePlayGeneration:(int64_t)generation
                             owner:(int64_t)owner
                              tick:(int64_t)tick
                      cardGlobalId:(int64_t)cardGlobalId {
    (void)generation; (void)owner; (void)tick; (void)cardGlobalId;
    // Telemetry only; idempotent no-op in the stub.
}


// entries are no-ops. Recording them would invent state nothing can report.
- (void)attachLocalSessionObserver:(nullable id<FLLocalSessionObserver>)observer {
    (void)observer;
}

- (void)setLocalSessionBootReady:(NSString *)fixture {
    (void)fixture;
}

- (void)submitLocalSessionMatch:(uint64_t)request fixture:(NSString *)fixture {
    (void)request; (void)fixture;
}

- (void)requestLocalSessionRename:(NSString *)name {
    (void)name;
}

- (void)requestLocalSessionReturnHome {
}

- (void)abortLocalSessionForGeneration:(uint64_t)generation {
    (void)generation;
}

// nativeSetForeground: the stub owns no session. Recording a flag it could
// never report would invent state, so the entry is a no-op and the status
// accessor fails closed with nil.
- (void)setForeground:(BOOL)foreground {
    (void)foreground;
}

- (nullable NSString *)sessionStatus {
    return nil;
}

@end

#pragma mark - platform runtime

@implementation FLPlatformRuntime {
    id<FLNativeRunner> _runner;
    NSArray<NSDictionary *> *_bootOutputs;
    NSArray<NSDictionary *> *_outputs;
    NSUInteger _recurrentBytes;
    BOOL _stateInitialized;
    int64_t _stateGeneration;
    BOOL _episodeStarted;
    NSMutableData *_hidden;
    NSMutableData *_cell;
    // RecurrentPolicySession (Android) state: one battle generation, one epoch
    // that begin/abort invalidate, and the exact next decision tick.
    pthread_mutex_t _stateLock;
    uint64_t _stateEpoch;
    int64_t _expectedTick;
    BOOL _stateReady;
    BOOL _stateFailed;
    // GameOrtBootstrap.PolicyLease: the lease this battle acquired. Every step
    // runs on it (LocalBattleRuntime.infer checks isCurrent(lease)), and only
    // this generation's abortBattle releases it. Strong reference, mutated only
    // under _stateLock; the reference itself is dropped under the GIL.
    PyObject *_battleLease;
}

- (instancetype)initWithNativeRunner:(id<FLNativeRunner>)runner
                         bindingJSON:(nullable NSString *)bindingJSON {
    if ((self = [super init])) {
        _runner = runner;
        _bootOutputs = FLParseBindingOutputs(bindingJSON);
        pthread_mutex_init(&_stateLock, NULL);
        _stateInitialized = NO;
        _stateGeneration = 0;
        _stateEpoch = 0;
        _expectedTick = kPolicyFirstTick;
        _stateReady = NO;
        _stateFailed = NO;
        _episodeStarted = NO;
        _battleLease = NULL;
    }
    return self;
}

- (void)dealloc {
    // The last owner of a battle that never reached abort: drop the lease under
    // the GIL rather than touching a finalized interpreter.
    if (_battleLease != NULL) {
        FLLeaseRelease(_battleLease);
        _battleLease = NULL;
    }
    pthread_mutex_destroy(&_stateLock);
}

- (void)resetStateLockedForGeneration:(int64_t)generation {
    ++_stateEpoch;
    _stateInitialized = YES;
    _stateGeneration = generation;
    _expectedTick = kPolicyFirstTick;
    _stateReady = YES;
    _stateFailed = NO;
    _episodeStarted = NO;
    _hidden = [NSMutableData dataWithLength:_recurrentBytes];
    _cell = [NSMutableData dataWithLength:_recurrentBytes];
}

- (void)resetStateForGeneration:(int64_t)generation {
    pthread_mutex_lock(&_stateLock);
    [self resetStateLockedForGeneration:generation];
    pthread_mutex_unlock(&_stateLock);
}

- (void)beginBattleForGeneration:(int64_t)generation lease:(void *_Nullable)lease {
    [self beginBattleForGeneration:generation lease:lease bindingJSON:nil];
}

- (BOOL)beginBattleForGeneration:(int64_t)generation
                         lease:(void *_Nullable)lease
                   bindingJSON:(NSString *)bindingJSON {
    NSArray<NSDictionary *> *outputs = bindingJSON ? FLParseBindingOutputs(bindingJSON) : _bootOutputs;
    NSUInteger recurrentBytes = FLRecurrentBytes(outputs);
    if (recurrentBytes == 0) return NO;

    // RecurrentPolicySession.beginBattle: take this battle's lease (the caller's
    // PolicyLease equivalent), invalidate older steps, then reset. A newer
    // generation's begin replaces the stored lease, which also releases the
    // superseded battle's reference exactly once.
    PyObject *previous = NULL;
    pthread_mutex_lock(&_stateLock);
    _outputs = outputs;
    _recurrentBytes = recurrentBytes;
    [self resetStateLockedForGeneration:generation];
    previous = _battleLease;
    _battleLease = (PyObject *)lease;
    if (_battleLease != NULL) Py_INCREF(_battleLease);
    pthread_mutex_unlock(&_stateLock);
    if (previous != NULL) FLLeaseRelease(previous);
    return YES;
}

- (void)abortBattleForGeneration:(int64_t)generation {
    // RecurrentPolicySession.abortBattle: a superseded task must not clear the
    // newer generation's state (or release the newer battle's lease), so the
    // generation guard runs first.
    PyObject *released = NULL;
    pthread_mutex_lock(&_stateLock);
    if (!_stateInitialized || _stateGeneration != generation) {
        pthread_mutex_unlock(&_stateLock);
        return;
    }
    ++_stateEpoch;
    _stateReady = NO;
    _stateFailed = YES;
    _episodeStarted = NO;
    _hidden = [NSMutableData dataWithLength:_recurrentBytes];
    _cell = [NSMutableData dataWithLength:_recurrentBytes];
    released = _battleLease;
    _battleLease = NULL;
    pthread_mutex_unlock(&_stateLock);
    // java:121 finally runs on the battle worker after it released the GIL.
    if (released != NULL) FLLeaseRelease(released);
}

/// RecurrentPolicySession.failIfCurrent (java:237-244): an inference, decode or
/// dispatch failure ends the current battle's recurrent state so a later step
/// cannot resume from a half-updated LSTM cell.
- (void)markStateFailedForEpoch:(uint64_t)epoch {
    pthread_mutex_lock(&_stateLock);
    if (_stateEpoch == epoch) {
        _stateReady = NO;
        _stateFailed = YES;
    }
    pthread_mutex_unlock(&_stateLock);
}

- (nullable NSString *)nextFrameGeneration:(int64_t)generation tick:(int64_t)tick {
    return [_runner nextFrameGeneration:generation tick:tick];
}

- (nullable NSString *)queueActionGeneration:(int64_t)generation
                                observedTick:(int64_t)observedTick
                                     dueTick:(int64_t)dueTick
                                    relative:(BOOL)relative
                                   handIndex:(int64_t)handIndex
                                cardGlobalId:(int64_t)cardGlobalId
                                           x:(int64_t)x
                                           y:(int64_t)y
                                   isAbility:(BOOL)isAbility
                                 objectIndex:(int64_t)objectIndex
                              secondaryIndex:(int64_t)secondaryIndex {
    return [_runner queueActionGeneration:generation
                             observedTick:observedTick
                                  dueTick:dueTick
                                 relative:relative
                                handIndex:handIndex
                             cardGlobalId:cardGlobalId
                                        x:x
                                        y:y
                                isAbility:isAbility
                              objectIndex:objectIndex
                           secondaryIndex:secondaryIndex];
}

- (void)recordNativePlayGeneration:(int64_t)generation
                             owner:(int64_t)owner
                              tick:(int64_t)tick
                      cardGlobalId:(int64_t)cardGlobalId {
    [_runner recordNativePlayGeneration:generation owner:owner tick:tick cardGlobalId:cardGlobalId];
}

// The local-session protocol members (S-C) are host lifecycle entries, not
// engine calls: each is forwarded to the runner that owns the session state.
// Void return shapes match the Android JNI entries.
- (void)attachLocalSessionObserver:(nullable id<FLLocalSessionObserver>)observer {
    [_runner attachLocalSessionObserver:observer];
}

- (void)setLocalSessionBootReady:(NSString *)fixture {
    [_runner setLocalSessionBootReady:fixture];
}

- (void)submitLocalSessionMatch:(uint64_t)request fixture:(NSString *)fixture {
    [_runner submitLocalSessionMatch:request fixture:fixture];
}

- (void)requestLocalSessionRename:(NSString *)name {
    [_runner requestLocalSessionRename:name];
}

- (void)requestLocalSessionReturnHome {
    [_runner requestLocalSessionReturnHome];
}

- (void)abortLocalSessionForGeneration:(uint64_t)generation {
    [_runner abortLocalSessionForGeneration:generation];
}

// nativeSetForeground is a host lifecycle entry, not an engine call: it is
// forwarded to the runner that owns the session state.
- (void)setForeground:(BOOL)foreground {
    [_runner setForeground:foreground];
}

- (nullable NSString *)sessionStatus {
    return [_runner sessionStatus];
}

- (nullable NSString *)inferGeneration:(int64_t)generation
                                  tick:(int64_t)tick
                                inputs:(NSArray<NSData *> *)inputs
                                 error:(NSError *_Nullable *_Nullable)error {
    if (inputs.count != kDecisionInputCount) {
        if (error) {
            *error = FLError([NSString stringWithFormat:@"expected %lu decision inputs, got %lu",
                                                        (unsigned long)kDecisionInputCount,
                                                        (unsigned long)inputs.count]);
        }
        return nil;
    }
    // LocalBattleRuntime.infer (java:125-126): `recurrent == null ||
    // !GameOrtBootstrap.isCurrent(lease)` throws "Policy changed". There is no
    // production or research path that infers before onNativeBattleCreated has
    // begun the battle, so a step without a begun battle is refused instead of
    // bootstrapping a lease-less state.
    NSData *hidden = nil;
    NSData *cell = nil;
    BOOL episodeStarted = NO;
    uint64_t stepEpoch = 0;
    PyObject *lease = NULL;
    int64_t expected = 0;
    int guard = 0;
    NSArray<NSDictionary *> *outputSpecs = nil;
    pthread_mutex_lock(&_stateLock);
    if (!_stateInitialized) {
        guard = 4;
    } else if (_stateGeneration != generation) {
        guard = 5;
    } else if (!_stateReady || _stateFailed) {
        guard = 1;
    } else if (_battleLease == NULL) {
        // GameOrtBootstrap.isCurrent(lease) has nothing to validate against.
        guard = 2;
    } else if (tick != _expectedTick) {
        _stateReady = NO;
        _stateFailed = YES;
        expected = _expectedTick;
        guard = 3;
    } else {
        lease = _battleLease;
        Py_INCREF(lease);   // keeps it alive if this generation aborts mid-run
        hidden = _hidden;
        cell = _cell;
        episodeStarted = _episodeStarted;
        stepEpoch = _stateEpoch;
        outputSpecs = _outputs;
    }
    pthread_mutex_unlock(&_stateLock);
    if (guard != 0) {
        if (guard == 1) {
            if (error) *error = FLError(@"policy step for an inactive battle generation");
        } else if (guard == 2) {
            if (error) *error = FLError(@"policy lease unavailable for the active battle");
        } else if (guard == 4) {
            if (error) *error = FLError(@"policy step for a battle that has not begun");
        } else if (guard == 5) {
            if (error) *error = FLError(@"policy step for a previous battle generation");
        } else if (error) {
            *error = FLError([NSString stringWithFormat:@"Expected policy tick %lld, got %lld",
                                                        (long long)expected, (long long)tick]);
        }
        return nil;
    }

    // 89 decision tensors + hidden + cell + episode_start == 92, exactly as
    // loop_driver.py:295-299 feeds the model.
    NSMutableArray<NSData *> *payloads = [NSMutableArray arrayWithCapacity:92];
    [payloads addObjectsFromArray:inputs];
    [payloads addObject:hidden];
    [payloads addObject:cell];
    uint8_t episodeStart = episodeStarted ? 0 : 1;
    [payloads addObject:[NSData dataWithBytes:&episodeStart length:sizeof(episodeStart)]];

    NSArray<NSData *> *outputs = FLCallFlortRun(payloads, lease, error);
    FLLeaseRelease(lease);
    if (!outputs) {
        [self markStateFailedForEpoch:stepEpoch];
        return nil;
    }
    if (outputs.count != outputSpecs.count) {
        [self markStateFailedForEpoch:stepEpoch];
        if (error) {
            *error = FLError([NSString stringWithFormat:@"_flort returned %lu outputs, expected %lu",
                                                        (unsigned long)outputs.count,
                                                        (unsigned long)outputSpecs.count]);
        }
        return nil;
    }

    static NSSet<NSString *> *decisionNames = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        decisionNames = [NSSet setWithArray:@[
            @"gate", @"micro_action_count", @"candidate_index",
            @"candidate_uid", @"target_cell", @"delay_offset_bin",
        ]];
    });

    NSMutableDictionary<NSString *, id> *decision = [NSMutableDictionary dictionary];
    for (NSUInteger i = 0; i < outputSpecs.count; i++) {
        NSDictionary *spec = outputSpecs[i];
        NSString *name = spec[@"name"];
        if (![decisionNames containsObject:name]) continue;  // next_hidden/next_cell stay internal
        id value = FLDecodeInt64Tensor(outputs[i], spec, error);
        if (!value) {
            [self markStateFailedForEpoch:stepEpoch];
            return nil;
        }
        decision[name] = value;
    }

    // Retain the recurrent state for the next decision tick.
    NSDictionary *hiddenSpec = FLOutputNamed(outputSpecs, @"next_hidden");
    NSDictionary *cellSpec = FLOutputNamed(outputSpecs, @"next_cell");
    if (!hiddenSpec || !cellSpec) {
        [self markStateFailedForEpoch:stepEpoch];
        if (error) *error = FLError(@"binding has no next_hidden/next_cell outputs");
        return nil;
    }
    NSUInteger hiddenIndex = [outputSpecs indexOfObject:hiddenSpec];
    NSUInteger cellIndex = [outputSpecs indexOfObject:cellSpec];
    if (outputs[hiddenIndex].length != hidden.length || outputs[cellIndex].length != cell.length) {
        [self markStateFailedForEpoch:stepEpoch];
        if (error) *error = FLError(@"recurrent output does not match the battle policy ABI");
        return nil;
    }
    // Commit only if the same epoch that produced this run is still current;
    // an abort or a newer beginBattle during the ORT call invalidates the
    // result instead of letting it write the newer generation's state
    // (RecurrentPolicySession.java:157-168).
    pthread_mutex_lock(&_stateLock);
    if (_stateEpoch != stepEpoch || !_stateReady) {
        pthread_mutex_unlock(&_stateLock);
        if (error) *error = FLError(@"policy step belongs to a previous battle generation");
        return nil;
    }
    _hidden = [outputs[hiddenIndex] mutableCopy];
    _cell = [outputs[cellIndex] mutableCopy];
    _episodeStarted = YES;
    _expectedTick = tick + kPolicyTickStride;
    pthread_mutex_unlock(&_stateLock);

    NSData *json = [NSJSONSerialization dataWithJSONObject:decision options:0 error:error];
    if (!json) return nil;
    return [[NSString alloc] initWithData:json encoding:NSUTF8StringEncoding];
}

@end

#pragma mark - platform log

@implementation FLPlatformLog

- (void)i:(NSString *)tag message:(NSString *)message {
    static os_log_t handle;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        handle = os_log_create(kLogSubsystem, "runtime");
    });
    // Format strings must be compile-time constants; %{public}s keeps the message
    // visible without dynamic-format-string hazards.  No I/O beyond os_log.
    if ([tag isEqualToString:@"FirstlightLocal"]) {
        os_log_info(handle, "%{public}s", message.UTF8String ?: "");
    } else {
        os_log_info(handle, "[%{public}s] %{public}s", tag.UTF8String ?: "", message.UTF8String ?: "");
    }
}

@end

#pragma mark - JSON helpers (real runner)

// Parses text as a JSON object; nil for empty / non-object / malformed input.
static NSDictionary *FLParseJSONObject(NSString *text) {
    if (text.length == 0) return nil;
    NSData *data = [text dataUsingEncoding:NSUTF8StringEncoding];
    if (!data) return nil;
    id root = [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL];
    return [root isKindOfClass:[NSDictionary class]] ? root : nil;
}

// The fail-closed receipt the runner returns when a verb cannot be dispatched or
// its answer is not a JSON object.  The caller reads `ok` (interface §2.2).
static NSString *FLRunnerFailureReceipt(NSString *reason) {
    NSData *data = [NSJSONSerialization dataWithJSONObject:@{@"ok" : @NO, @"error" : reason}
                                                   options:0
                                                     error:NULL];
    NSString *text = data ? [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding] : nil;
    return text ?: @"{\"ok\":false,\"error\":\"native runner unavailable\"}";
}

#pragma mark - probe transports

@implementation FLInProcessProbeTransport {
    FLProbeDispatchFunction _function;
    NSLock *_lock;
    NSUInteger _capacity;
}

- (instancetype)initWithDispatchFunction:(nullable FLProbeDispatchFunction)function {
    if ((self = [super init])) {
        _function = function;
        _lock = [[NSLock alloc] init];
        _capacity = 12 * 1024 * 1024;  // includes NUL; matches probe control server
    }
    return self;
}

+ (nullable instancetype)transportWithLoadedEngineDispatch {
    // Mach-O C symbol for crprobe::engine_dispatch(const char*, char*, unsigned long).
    void *symbol = dlsym(RTLD_DEFAULT, "_ZN7crprobe15engine_dispatchEPKcPcm");
    if (symbol == NULL) return nil;
    return [[self alloc] initWithDispatchFunction:(FLProbeDispatchFunction)symbol];
}

- (nullable NSString *)dispatchCommand:(NSString *)command {
    if (_function == NULL) return nil;                 // fail closed: no engine dispatcher
    const char *utf8 = command.UTF8String;
    if (utf8 == NULL) return nil;
    char *buffer = (char *)malloc(_capacity);
    if (buffer == NULL) return nil;
    buffer[0] = '\0';
    [_lock lock];
    const BOOL wrote = _function(utf8, buffer, _capacity);
    const size_t length = wrote ? strnlen(buffer, _capacity) : 0;
    NSString *response = (length > 0 && length < _capacity)
        ? [[NSString alloc] initWithBytes:buffer length:length encoding:NSUTF8StringEncoding]
        : nil;
    [_lock unlock];
    free(buffer);
    return response;
}

@end

@implementation FLCallableProbeTransport {
    NSString *(^_block)(NSString *);
}

- (instancetype)initWithBlock:(nullable NSString *(^)(NSString *))block {
    if ((self = [super init])) {
        _block = [block copy];
    }
    return self;
}

- (nullable NSString *)dispatchCommand:(NSString *)command {
    if (_block == nil) return nil;
    return _block(command);
}

@end

@implementation FLControlProtocolTransport {
    NSString *_host;
    uint16_t _port;
    NSTimeInterval _timeout;
}

- (instancetype)initWithHost:(NSString *)host port:(uint16_t)port timeout:(NSTimeInterval)timeout {
    if ((self = [super init])) {
        _host = [host copy] ?: @"127.0.0.1";
        _port = port;
        _timeout = timeout > 0 ? timeout : 15.0;
    }
    return self;
}

+ (instancetype)defaultTransport {
    return [[self alloc] initWithHost:@"127.0.0.1" port:26789 timeout:15.0];
}

- (nullable NSString *)dispatchCommand:(NSString *)command {
    uint16_t port = _port;
    if (port == 0) {
        typedef int (*ServerPortFn)(void);
        ServerPortFn serverPort = (ServerPortFn)dlsym(RTLD_DEFAULT, "crprobe_ios_server_port");
        const int publishedPort = serverPort != nullptr ? serverPort() : 0;
        if (publishedPort <= 0 || publishedPort > UINT16_MAX) return nil;
        port = (uint16_t)publishedPort;
    }
    struct in_addr address;
    const char *host = _host.UTF8String;
    if (host == NULL || inet_pton(AF_INET, host, &address) != 1) return nil;
    NSString *line = [command stringByAppendingString:@"\n"];
    NSData *payload = [line dataUsingEncoding:NSUTF8StringEncoding];
    if (payload == NULL) return nil;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return nil;
    struct timeval tv;
    tv.tv_sec = (long)_timeout;
    tv.tv_usec = (long)((_timeout - (long)_timeout) * 1e6);
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_in server = {0};
    server.sin_family = AF_INET;
    server.sin_port = htons(port);
    server.sin_addr = address;
    NSString *result = nil;
    if (connect(fd, (struct sockaddr *)&server, sizeof(server)) == 0) {
        const uint8_t *bytes = (const uint8_t *)payload.bytes;
        size_t total = payload.length, sent = 0;
        BOOL sent_ok = YES;
        while (sent < total) {
            ssize_t n = send(fd, bytes + sent, total - sent, 0);
            if (n <= 0) { sent_ok = NO; break; }
            sent += (size_t)n;
        }
        if (sent_ok) {
            const NSUInteger kMax = 16 * 1024 * 1024;  // cr_native_env MAX_RUNNER_RESPONSE_BYTES
            NSMutableData *buffer = [NSMutableData data];
            uint8_t chunk[65536];
            while (buffer.length <= kMax) {
                ssize_t n = recv(fd, chunk, sizeof(chunk), 0);
                if (n <= 0) break;
                [buffer appendBytes:chunk length:(NSUInteger)n];
                if (chunk[n - 1] == '\n') break;
            }
            if (buffer.length <= kMax) {
                if (buffer.length > 0 && ((const uint8_t *)buffer.bytes)[buffer.length - 1] == '\n') {
                    buffer.length -= 1;
                }
                if (buffer.length > 0) result = [[NSString alloc] initWithData:buffer encoding:NSUTF8StringEncoding];
            }
        }
    }
    close(fd);
    return result;
}

@end

// local_app_jni.inc:1-6 nativeAttach resolves prepareMatch /
// onNativeBattleCreated / showResult on the Java class. iOS has no JVM: the
// host installs the same three sinks. The FLLocalSessionObserver protocol is
// declared in FLPlatformRuntime.h so a client host can register it through the
// public attach member. An absent observer, or one that does not implement a
// selector, is a no-op -- no event is fabricated.

@interface FLProbeNativeRunner ()
- (void)flSetLocalSessionObserver:(nullable id<FLLocalSessionObserver>)observer;
- (nullable id<FLLocalSessionObserver>)flLocalSessionObserver;
- (void)flRunClientStepBoundary;  // S-A: live frame -> direct probe step entry
- (void)flRunClientControllerFrame;  // S-A: live frame -> direct controller pass
@end


// context is the runner (retained by its owner); the observer is read at call
// time, so clearing/replacing it needs no registry.
typedef void (*FLRT03SinkAttach)(void *, void (*)(void *, int64_t, const char *, const char *),
                               void (*)(void *, int64_t), void (*)(void *, int64_t, int32_t));

static id<FLLocalSessionObserver> FLRT03Observer(void *context) {
    FLProbeNativeRunner *runner = (__bridge FLProbeNativeRunner *)context;
    return [runner flLocalSessionObserver];
}

static void FLRT03Prepare(void *context, int64_t request, const char *aiId, const char *deckJSON) {
    id<FLLocalSessionObserver> observer = FLRT03Observer(context);
    if ([observer respondsToSelector:@selector(localSessionPrepareMatch:aiId:deckJSON:)]) {
        [observer localSessionPrepareMatch:request
                                     aiId:(aiId != nullptr ? [NSString stringWithUTF8String:aiId] : @"")
                                 deckJSON:(deckJSON != nullptr ? [NSString stringWithUTF8String:deckJSON] : @"")];
    }
}

static void FLRT03BattleCreated(void *context, int64_t generation) {
    id<FLLocalSessionObserver> observer = FLRT03Observer(context);
    if ([observer respondsToSelector:@selector(localSessionBattleCreated:)]) {
        [observer localSessionBattleCreated:generation];
    }
}

static void FLRT03ShowResult(void *context, int64_t generation, int32_t code) {
    id<FLLocalSessionObserver> observer = FLRT03Observer(context);
    if ([observer respondsToSelector:@selector(localSessionShowResult:code:)]) {
        [observer localSessionShowResult:generation code:code];
    }
}

// Attach once, when a host first installs an observer. A missing probe export
// is a no-op: the pump then reports callbacksAttached=false instead of faking
// a sink.
static FLRT03SinkAttach FLRT03Sink(void) {
    static FLRT03SinkAttach attach = nullptr;
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        attach = (FLRT03SinkAttach)dlsym(RTLD_DEFAULT, "crprobe_rt03_attach_host_sink");
    }
    return attach;
}

static void FLRT03AttachSink(void *context) {
    FLRT03SinkAttach attach = FLRT03Sink();
    if (attach != nullptr) {
        (void)attach(context, FLRT03Prepare, FLRT03BattleCreated, FLRT03ShowResult);
    }
}

// S-A: the live client platform-runtime frame path calls the probe's client
// entry DIRECTLY (an in-process dlsym + function call). It is not a probe verb
// and not the polling observe lease. A missing entry fails closed: the frame
// still goes through the existing capture path, and no verb is substituted.
typedef int (*FLProbeClientFrameEntry)(void);

static FLProbeClientFrameEntry FLProbeClientFrameEntryNamed(const char *name) {
    return (FLProbeClientFrameEntry)dlsym(RTLD_DEFAULT, name);
}

// nativeAttach has no Android detach, but the host registration is a value: a
// nil observer clears it. The forward-only sink is removed too, so the probe
// store reports callbacksAttached=false instead of claiming a live sink with a
// nil observer.
static void FLRT03DetachSink(void) {
    FLRT03SinkAttach attach = FLRT03Sink();
    if (attach != nullptr) {
        (void)attach(nullptr, nullptr, nullptr, nullptr);
    }
}

// S-C host session entries: the Android LocalBattleRuntime JNI surface has no
// iOS counterpart, so the host protocol members forward to the existing probe
// session bodies through build-time exported C symbols. This is the same

// __TEXT write, no cave/slot). A missing probe image leaves the pointer null and
// the entry fails closed: void members become no-ops and no state is invented.
typedef void (*FLHostBootReadyFn)(const char *fixture);
typedef void (*FLHostSubmitMatchFn)(uint64_t request, const char *fixture);
typedef void (*FLHostRenameFn)(const char *name);
typedef void (*FLHostVoidFn)(void);
typedef void (*FLHostAbortFn)(uint64_t generation);
typedef void (*FLHostForegroundFn)(int foreground);
// local_app_jni.inc:43-63 queueAction: the probe export enqueues into the one
// shared LocalCommand mailbox and blocks for the engine-thread receipt.
typedef const char *(*FLHostQueueActionFn)(uint64_t generation, int observed, int due, int hand,
                                          int expected_card, int x, int y, int ability,
                                          int object_index, int secondary_index);

typedef struct {
    FLHostBootReadyFn boot_ready;
    FLHostSubmitMatchFn submit_match;
    FLHostRenameFn rename_player;
    FLHostVoidFn return_home;
    FLHostAbortFn abort_session;
    FLHostForegroundFn set_foreground;
} FLHostSessionEntries;

static FLHostSessionEntries FLHostSessionBind(void) {
    FLHostSessionEntries entries = {};
    {
        entries.boot_ready = (FLHostBootReadyFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_boot_ready");
        entries.submit_match = (FLHostSubmitMatchFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_submit_match");
        entries.rename_player = (FLHostRenameFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_rename_player");
        entries.return_home = (FLHostVoidFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_return_home");
        entries.abort_session = (FLHostAbortFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_abort");
        entries.set_foreground = (FLHostForegroundFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_set_foreground");
    }
    return entries;
}
#pragma mark - real native runner

@implementation FLProbeNativeRunner {
    NSMutableSet<NSString *> *_recordedPlays;
    // ---- local session state (local_runtime_bridge.inc:11-26) -------------
    // Frames and lifecycle authority live only in the probe LocalSession.
    // These are consumer/action diagnostics, not another producer or queue.
    BOOL _localAttached;
    BOOL _localRunning;          // g_local_running
    BOOL _localForeground;       // g_local_foreground{true}
    int64_t _localGeneration;    // g_local_generation
    int64_t _localTerminalTick;  // g_local_terminal_tick{-1}
    int64_t _localObservedTick;  // tick of the last frame handed to the client
    __weak id<FLLocalSessionObserver> _localObserver;  // nativeAttach sinks
}

- (instancetype)initWithTransport:(id<FLProbeTransport>)transport {
    if ((self = [super init])) {
        _transport = transport;
        _recordedPlays = [NSMutableSet set];
        // Local session defaults, matching local_runtime_bridge.inc:11-26.
        _localAttached = NO;
        _localRunning = NO;
        _localForeground = YES;  // g_local_foreground{true}
        _localGeneration = 0;
        _localTerminalTick = -1;  // g_local_terminal_tick{-1}
        _localObservedTick = -1;  // g_local_last_capture{-1}
        _localObserver = nil;
    }
    return self;
}

// Read-only attachment to the committed native session; requests never create
// generations. Native owner activation/teardown owns queue and cursor resets.
- (void)flAttachLocalSessionForGeneration:(int64_t)generation {
    // A consumer never creates/advances the native session. Read its actual
    // committed generation and running state; stale/future callers cannot arm it.
    NSDictionary *status = FLParseJSONObject([self sessionStatus]);
    if (status == nil || [status[@"generation"] longLongValue] != generation) {
        _localRunning = NO;
        return;
    }
    if (!_localAttached || _localGeneration != generation) {
        _localObservedTick = -1;
    }
    _localAttached = YES;
    _localGeneration = generation;
    _localRunning = [status[@"running"] boolValue];
    _localTerminalTick = [status[@"terminalTick"] longLongValue];
}

// The nativeAttach host entry. Android caches the jclass and resolves the
// three static method IDs; iOS stores the observer and installs the same three

- (void)flSetLocalSessionObserver:(nullable id<FLLocalSessionObserver>)observer {
    _localObserver = observer;
    if (observer == nil) {
        FLRT03DetachSink();
    } else {
        FLRT03AttachSink((__bridge void *)self);
    }
}

- (nullable id<FLLocalSessionObserver>)flLocalSessionObserver {
    return _localObserver;
}

// The nativeAttach host member (FLPlatformRuntime.h).
- (void)attachLocalSessionObserver:(nullable id<FLLocalSessionObserver>)observer {
    [self flSetLocalSessionObserver:observer];
}

// nativeBootReady (local_app_jni.inc:7-13): the existing session body stores
// the fixture and latches boot-ready. A missing probe image is a no-op; the
// host never invents the state the pump reads.
- (void)setLocalSessionBootReady:(NSString *)fixture {
    FLHostSessionEntries entries = FLHostSessionBind();
    if (entries.boot_ready != nullptr) {
        entries.boot_ready(fixture.UTF8String ?: "");
    }
}

// nativeSubmitMatch (local_app_jni.inc:14-19): the existing body applies the
// expected-request gate; a stale request is dropped exactly as Android drops
// it, and the void return shape matches the JNI entry.
- (void)submitLocalSessionMatch:(uint64_t)request fixture:(NSString *)fixture {
    FLHostSessionEntries entries = FLHostSessionBind();
    if (entries.submit_match != nullptr) {
        entries.submit_match(request, fixture.UTF8String ?: "");
    }
}

// nativeRenamePlayer (local_app_jni.inc:20-28): the existing submit_rename
// body applies the non-empty/<=128-byte gate before the pending slot.
- (void)requestLocalSessionRename:(NSString *)name {
    FLHostSessionEntries entries = FLHostSessionBind();
    if (entries.rename_player != nullptr) {
        entries.rename_player(name.UTF8String ?: "");
    }
}

// nativeReturnHome (local_app_jni.inc:64-66): the existing session body sets
// the teardown request the scene pump consumes at the next frame boundary.
- (void)requestLocalSessionReturnHome {
    FLHostSessionEntries entries = FLHostSessionBind();
    if (entries.return_home != nullptr) entries.return_home();
}

// nativeAbort (local_app_jni.inc:67-70): the existing body applies the
// current-generation-only guard and stops the session.
- (void)abortLocalSessionForGeneration:(uint64_t)generation {
    FLHostSessionEntries entries = FLHostSessionBind();
    if (entries.abort_session != nullptr) entries.abort_session(generation);
}

- (void)flRunClientStepBoundary {
    FLProbeClientFrameEntry entry = FLProbeClientFrameEntryNamed("crprobe_client_step_frame");
    if (entry == nullptr) {
        static BOOL warned = NO;
        if (!warned) {
            warned = YES;
            os_log_error(OS_LOG_DEFAULT, "S-A client step entry missing; frame boundary fails closed");
        }
        return;
    }
    const int bodyRan = entry();
    if (getenv("CRPROBE_RT02_TRACE_BOUNDARY") != nullptr) {
        os_log(OS_LOG_DEFAULT, "RT02_CARRIER direct step frame bodyRan=%d", bodyRan);
    }
}

// The controller half of the same client frame. The step entry in this frame
// already drains the native/player-local mailboxes; this entry publishes the
// controller lifecycle/state and applies the bounded speed overlay. A missing
// entry is reported once and the frame continues (fail closed, no verb).
- (void)flRunClientControllerFrame {
    FLProbeClientFrameEntry entry = FLProbeClientFrameEntryNamed("crprobe_client_controller_frame");
    if (entry == nullptr) {
        static BOOL warned = NO;
        if (!warned) {
            warned = YES;
            os_log_error(OS_LOG_DEFAULT, "S-A client controller entry missing; controller pass skipped");
        }
        return;
    }
    const int ran = entry();
    if (getenv("CRPROBE_RT02_TRACE_BOUNDARY") != nullptr) {
        os_log(OS_LOG_DEFAULT, "RT02_CARRIER direct controller frame bodyRan=%d", ran);
    }
}

- (BOOL)flLocalGenerationIsStale:(int64_t)generation {
    return _localAttached && generation < _localGeneration;
}

// local_app_jni.inc:71-75: notify the native session waiter. Background timeouts
// retry while running; foreground does not silently cancel the stream.
- (void)flSetForeground:(BOOL)foreground {
    _localForeground = foreground;
    FLHostSessionEntries entries = FLHostSessionBind();
    if (entries.set_foreground != nullptr) entries.set_foreground(foreground ? 1 : 0);
}

// The host session protocol member (FLPlatformRuntime.h). It records the flag
// through the existing -flSetForeground: body above. Android returns void, so
// this member does too; the Android waiter predicate (g_local_foreground) is
// exposed separately by -sessionStatus below.
- (void)setForeground:(BOOL)foreground {
    [self flSetForeground:foreground];
}

// One authoritative session projection, including native frame backlog and
// abort/running state. No separate Objective-C frame store or invented status.
- (nullable NSString *)sessionStatus {
    typedef bool (*StatusFn)(char *, size_t);
    StatusFn status = (StatusFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_session_status");
    char text[4096] = {};
    if (status == nullptr || !status(text, sizeof(text))) return nil;
    return [NSString stringWithUTF8String:text];
}

// local_app_jni.inc:43-63 and local_runtime_bridge.inc:56-87 now have exactly
// one implementation: the probe LocalSession mailbox. The submitter waits on
// that session's condition, the engine thread (native step boundary and owner
// update) executes the request with the native command executor, and the
// receipt is written into the request both sides share. This host keeps no
// second _localActions queue and no submission-time drain.


// local_app_jni.inc:29-41: consume the native game-thread queue on an AI worker.


- (nullable NSString *)nextFrameGeneration:(int64_t)generation tick:(int64_t)tick {
    if ([NSThread isMainThread] || generation <= 0 || tick < 0 || tick > INT_MAX) return nil;
    typedef const char *(*NextFrameFn)(uint64_t, int, int *, int *);
    NextFrameFn next = (NextFrameFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_next_frame");
    if (next == nullptr) return nil;
    // No observe-atomic, scene pump, action drain or step on the consumer. The
    // verified native game-thread carrier has already installed the real owner.
    int capturedTick = -1, terminal = 0;
    const char *text = next((uint64_t)generation, (int)tick, &capturedTick, &terminal);
    if (text == nullptr) return nil;
    NSString *frame = [NSString stringWithUTF8String:text];
    if (frame == nil) return nil;
    [self flAttachLocalSessionForGeneration:generation];
    // Native delivery committed under the session lock, as in JNI. A later
    // abort or replacement affects subsequent calls, not these owned bytes.
    if (_localRunning && _localGeneration == generation) {
        _localObservedTick = capturedTick;
        if (terminal) _localTerminalTick = capturedTick;
    }
    return frame;
}

- (nullable NSString *)queueActionGeneration:(int64_t)generation
                                observedTick:(int64_t)observedTick
                                     dueTick:(int64_t)dueTick
                                    relative:(BOOL)relative
                                   handIndex:(int64_t)handIndex
                                cardGlobalId:(int64_t)cardGlobalId
                                           x:(int64_t)x
                                           y:(int64_t)y
                                   isAbility:(BOOL)isAbility
                                 objectIndex:(int64_t)objectIndex
                              secondaryIndex:(int64_t)secondaryIndex {
    [self flAttachLocalSessionForGeneration:generation];
    // local_app_jni.inc:43-63: the probe export owns the terminal/generation/
    // full-mailbox guards, the enqueue, the 2 s native mailbox wait and the
    // resolved receipt. It returns only after the engine thread completed this
    // request, so no deferred failure can stand in for the original receipt.
    static const auto queueAbsolute = (FLHostQueueActionFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_queue_action");
    static const auto queueAfter = (FLHostQueueActionFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_queue_action_after");
    const FLHostQueueActionFn queue = relative ? queueAfter : queueAbsolute;
    if (queue == nullptr) return FLRunnerFailureReceipt(@"native action mailbox entry missing");
    const char *text = queue((uint64_t)generation, (int)observedTick, (int)dueTick, (int)handIndex,
                             (int)cardGlobalId, (int)x, (int)y, isAbility ? 1 : 0,
                             (int)objectIndex, (int)secondaryIndex);
    if (text == nullptr) return FLRunnerFailureReceipt(@"native action mailbox entry failed");
    NSString *receipt = [NSString stringWithUTF8String:text];
    return receipt ?: FLRunnerFailureReceipt(@"native action receipt is not UTF-8");
}

- (void)recordNativePlayGeneration:(int64_t)generation
                             owner:(int64_t)owner
                              tick:(int64_t)tick
                      cardGlobalId:(int64_t)cardGlobalId {
    // Telemetry / de-dup only: never an engine call (interface §2.4).
    NSString *key = [NSString stringWithFormat:@"%lld|%lld|%lld|%lld", generation, owner, tick, cardGlobalId];
    if ([_recordedPlays containsObject:key]) return;
    [_recordedPlays addObject:key];
}

@end
