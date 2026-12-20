// flai_host_bootstrap.m — host-side integration scaffold (G7 §5.2 / §5.3).
//
// This is the carrier host entry the G7 plan §5.2 describes.  It does NOT contain
// game logic; it only:
//   1. registers the two builtin modules the platform layer exports
//      (`_flort` from libflai_ios.dylib, `_flai_runtime` from lib_flai_runtime)
//      through PyImport_AppendInittab BEFORE Py_InitializeFromConfig;
//   2. loads the ORT session (`_flort.load(model, schema, binding)`, plan §5.2.4);
//   3. constructs the injected `runtime` / `log` objects
//      (`_flai_runtime.PlatformRuntime` / `.Log`);
//   4. calls `mobile_fair_app.run_device_match(gen, schema, match, runtime=…, log=…)`.
//
// The platform runtime is a `FLProbeNativeRunner` when a transport is available
// (in-process `engine_dispatch` function pointer, or the cr-native-control.v1
// socket via `control_protocol=1`); otherwise `PlatformRuntime()` stays on the
// fail-closed `FLNativeRunnerStub`.  Nothing here fabricates engine data.
//
// Compiles against the Python framework headers; `PyInit__flort` /
// `PyInit__flai_runtime` bind at runtime (the host links libflai_ios.dylib and
// lib_flai_runtime.dylib).  No sudo, no downloads, no signing.

#include <Python.h>

#include <dlfcn.h>
#include <limits.h>
#include <os/log.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#import <Foundation/Foundation.h>
#import "../../../probe/src/probe_runner_identity_record.h"
#import <dispatch/dispatch.h>
#import "FLPlatformRuntime.h"
#import "model_identity_generated.h"

// Provided by lib_flai_runtime (flai_runtime_module.m): type-checked bridge
// from the Python PlatformRuntime to its ObjC FLPlatformRuntime.
extern FLPlatformRuntime *FLRuntimePlatformObject(PyObject *object);

// Provided by libflai_ios (porting/src/runtime/bridge/flai_ios.c) and this module's
// sibling lib_flai_runtime (flai_runtime_module.m).  Declared here so the host
// can hand them to PyImport_AppendInittab before initialising Python.  Weak so
// the host dylib links (and stays loadable) before either carrier is present;
// a missing module then simply fails closed at import time.
extern PyObject *PyInit__flort(void) __attribute__((weak_import));
extern PyObject *PyInit__flai_runtime(void) __attribute__((weak_import));

// ---- host session observer (CU-000260) --------------------------------------
//
// local_app_jni.inc:1-6 nativeAttach: the client registers one observer for
// prepareMatch / onNativeBattleCreated / showResult. On iOS the same
// registration goes through the existing FLLocalSessionObserver protocol and
// the RT-03 forward-only sink; this host object is the real registration (it
// is not a second callback registry). The callbacks are host-visible evidence
// and would be the app's UI hand-off in a product host.

static volatile int g_host_prepare_count;
static volatile int g_host_battle_count;
static volatile int g_host_result_count;

@interface FLHostBattleWorker : NSObject
+ (instancetype)shared;
- (void)setAppDir:(const char *)appDir;
- (void)setRuntimeObject:(PyObject *)runtime log:(PyObject *)log platform:(FLPlatformRuntime *)platform;
- (void)prepareMatch:(int64_t)request aiId:(NSString *)aiId deckJSON:(NSString *)deckJSON;
- (void)battleCreated:(int64_t)generation;
- (void)showResult:(int64_t)generation code:(int)code;
- (BOOL)presentResultForGeneration:(int64_t)generation code:(int)code
                              title:(NSString **)title
                            message:(NSString **)message
                             action:(NSString **)action;
- (void)dismissResult;
- (void)abandon:(int64_t)generation;
- (BOOL)finishAndReturnHomeForGeneration:(int64_t)generation;
- (int64_t)activeGeneration;
- (int64_t)abandonedGeneration;
- (int64_t)endedGeneration;
- (void)setHomeFixture:(NSString *)fixture;
- (NSString *)homeFixture;
- (NSString *)appDirectory;
- (FLPlatformRuntime *)platform;
- (void)pushHostEvent:(NSDictionary *)event;
- (void)noteBattleCreated:(int64_t)generation;
- (NSDictionary *)takeHostEvent;
- (BOOL)hasPendingHostEventKind:(NSString *)kind;
- (void)pushHostNotice:(NSString *)message;
- (void)drainProbeHostRequests;
@end

@interface FLHostSessionObserver : NSObject <FLLocalSessionObserver>
@end

@implementation FLHostSessionObserver

static void FLHostSessionEmit(const char *name, NSString *detail) {
    fprintf(stderr, "[flai-host] SESSION_CALLBACK %s %s\n", name, detail.UTF8String ?: "");
    fflush(stderr);
}

- (void)localSessionPrepareMatch:(int64_t)request
                            aiId:(NSString *)aiId
                          deckJSON:(NSString *)deckJSON {
    __atomic_fetch_add(&g_host_prepare_count, 1, __ATOMIC_RELAXED);
    FLHostSessionEmit("prepareMatch", [NSString stringWithFormat:@"request=%lld aiId=%@ deckBytes=%lu",
                                                                 (long long)request, aiId ?: @"",
                                                                 (unsigned long)(deckJSON.length)]);
    // CU-000245: the real host body runs on the battle worker; the sink only
    // hands it the three original arguments.
    [[FLHostBattleWorker shared] prepareMatch:request aiId:aiId deckJSON:deckJSON];
}

- (void)localSessionBattleCreated:(int64_t)generation {
    __atomic_fetch_add(&g_host_battle_count, 1, __ATOMIC_RELAXED);
    FLHostSessionEmit("battleCreated", [NSString stringWithFormat:@"generation=%lld",
                                                                     (long long)generation]);
    // CU-000243/000260: battleCreated is the worker hand-off. The generation is
    // the committed session generation; the worker keeps it as its task id.
    // The product surface consumes the same arrival (the original
    // onNativeBattleCreated is the UI's battle edge) on its ordered host events.
    // The original onNativeBattleCreated is one callback, not a UI event; keep
    // the arrival in a single slot so a full event queue cannot lose it.
    [[FLHostBattleWorker shared] battleCreated:generation];
}

- (void)localSessionShowResult:(int64_t)generation code:(int)code {
    __atomic_fetch_add(&g_host_result_count, 1, __ATOMIC_RELAXED);
    FLHostSessionEmit("showResult", [NSString stringWithFormat:@"generation=%lld code=%d",
                                                                  (long long)generation, code]);
    // Same generation bookkeeping as the worker's own failure sink; the dialog
    // surface is the product result screen's, not a second state.
    [[FLHostBattleWorker shared] showResult:generation code:code];
}

@end


// ---- host battle worker (CU-000245/000250/000260) ----------------------------
//
// Android keeps the whole match worker in the APK host class
// (LocalBattleRuntime.java:73-170): one daemon executor named
// "firstlight-local-battle", a retained PolicyLease, one RecurrentPolicySession
// per battle generation, one submit of the prepared fixture, one
// run_device_match call and a finally that aborts the recurrent state and drops
// the lease. iOS has no JavaVM, so the same host object is this ObjC worker; the
// pure-Python body it calls (mobile_fair_app.run_device_match /
// create_match / prewarm) is unchanged and the policy/_flort objects are the
// existing ones.
//
// Fail-closed: every failure follows the original branch (prepare failure ->
// showResult(0,-2); battle failure -> the abandoned/ended/error split), and no
// frame, fixture or decision is synthesized.

static NSString *const kHostWorkerThreadName = @"firstlight-local-battle";
static const NSUInteger kHostEventQueueCapacity = 16;

static NSString *FLHostPythonErrorText(NSString *fallback) {
    PyObject *type = NULL, *value = NULL, *traceback = NULL;
    PyErr_Fetch(&type, &value, &traceback);
    PyErr_NormalizeException(&type, &value, &traceback);
    NSString *text = fallback;
    if (value != NULL) {
        PyObject *str = PyObject_Str(value);
        if (str != NULL) {
            const char *utf8 = PyUnicode_AsUTF8(str);
            if (utf8 != NULL) text = [NSString stringWithUTF8String:utf8];
            Py_DECREF(str);
        }
    }
    Py_XDECREF(type);
    Py_XDECREF(value);
    Py_XDECREF(traceback);
    return text;
}

// Android org.json equivalent: read the fixture as an object, write one
// avatar's name, serialize compactly. If the fixture is not an object the
// caller treats it as a preparation failure (the original getJSONObject throws).
static NSString *FLHostFixtureSettingAvatarName(NSString *fixture, int owner, NSString *name) {
    if (fixture.length == 0 || name.length == 0) return nil;
    NSData *data = [fixture dataUsingEncoding:NSUTF8StringEncoding];
    if (data == nil) return nil;
    id root = [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL];
    if (![root isKindOfClass:[NSDictionary class]]) return nil;
    NSMutableDictionary *configuration = [root mutableCopy];
    id battle = configuration[@"battle"];
    if (![battle isKindOfClass:[NSDictionary class]]) return nil;
    NSMutableDictionary *mutableBattle = [battle mutableCopy];
    NSString *key = [NSString stringWithFormat:@"avatar%d", owner];
    id avatar = mutableBattle[key];
    if (![avatar isKindOfClass:[NSDictionary class]]) return nil;
    NSMutableDictionary *mutableAvatar = [avatar mutableCopy];
    mutableAvatar[@"name"] = name;
    mutableBattle[key] = mutableAvatar;
    configuration[@"battle"] = mutableBattle;
    NSData *encoded = [NSJSONSerialization dataWithJSONObject:configuration options:0 error:NULL];
    if (encoded == nil) return nil;
    return [[NSString alloc] initWithData:encoded encoding:NSUTF8StringEncoding];
}
// ---- B15 profile / AI deck store (SharedPreferences analogue) ---------------
//
// LocalBattleRuntime.java:206-212 reads "firstlight_profile_v1"/player_name
// (default "Local Human"). AiDeckSettings.java:13-40 stores an independent copy
// under "firstlight_ai_decks_v1"/<ai id> (default "") and saves the same
// equipment for every catalog choice. NSUserDefaults suites keep the named
// store and key contract; the values stay plain strings.
static NSString *const kFLProfileStoreName = @"firstlight_profile_v1";
static NSString *const kFLAIDeckStoreName = @"firstlight_ai_decks_v1";
static NSString *const kFLPlayerNameKey = @"player_name";
static NSString *const kFLPlayerNameDefault = @"Local Human";

static NSUserDefaults *FLHostDefaults(NSString *suite) {
    static NSMutableDictionary<NSString *, NSUserDefaults *> *stores;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ stores = [NSMutableDictionary dictionary]; });
    @synchronized(stores) {
        NSUserDefaults *defaults = stores[suite];
        if (defaults == nil) {
            defaults = [[NSUserDefaults alloc] initWithSuiteName:suite];
            if (defaults == nil) defaults = [NSUserDefaults standardUserDefaults];
            stores[suite] = defaults;
        }
        return defaults;
    }
}

static NSString *FLHostPlayerName(void) {
    NSString *value = [FLHostDefaults(kFLProfileStoreName) stringForKey:kFLPlayerNameKey];
    return value.length > 0 ? value : kFLPlayerNameDefault;
}

static BOOL FLHostSetPlayerName(NSString *name) {
    NSUserDefaults *defaults = FLHostDefaults(kFLProfileStoreName);
    [defaults setObject:name forKey:kFLPlayerNameKey];
    return [defaults synchronize];
}

static NSString *FLHostSavedDeckForAI(NSString *aiID) {
    if (aiID.length == 0) return @"";
    NSString *value = [FLHostDefaults(kFLAIDeckStoreName) stringForKey:aiID];
    return value != nil ? value : @"";
}

// org.json JSONObject.getInt accepts any Number and throws on booleans/nulls.
static BOOL FLHostJSONInteger(id value) {
    if (![value isKindOfClass:[NSNumber class]]) return NO;
    return CFGetTypeID((__bridge CFTypeRef)value) != CFBooleanGetTypeID();
}

// AiDeckSettings.equipmentJson:21-32. Incomplete/duplicate/typed input is the
// original JSONException; cosmetics and the editor slot are not part of the AI
// copy.
static NSString *FLHostEquipmentJSON(NSString *deckJSON) {
    if (deckJSON.length == 0) return nil;
    NSData *data = [deckJSON dataUsingEncoding:NSUTF8StringEncoding];
    id root = data != nil ? [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL] : nil;
    if (![root isKindOfClass:[NSDictionary class]]) return nil;
    NSMutableDictionary *deck = [root mutableCopy];
    id cards = deck[@"cards"];
    id active = deck[@"active"];
    if (![cards isKindOfClass:[NSArray class]] || ![active isKindOfClass:[NSArray class]]) return nil;
    if ([(NSArray *)cards count] != 8 || [(NSArray *)active count] != 8) return nil;
    NSMutableSet *seen = [NSMutableSet set];
    for (id card in (NSArray *)cards) {
        if (!FLHostJSONInteger(card)) return nil;
        if ([seen containsObject:card]) return nil;
        [seen addObject:card];
    }
    if (!FLHostJSONInteger(deck[@"tower"])) return nil;
    [deck removeObjectForKey:@"cosmetics"];
    [deck removeObjectForKey:@"slot"];
    NSData *encoded = [NSJSONSerialization dataWithJSONObject:deck options:0 error:NULL];
    if (encoded == nil) return nil;
    return [[NSString alloc] initWithData:encoded encoding:NSUTF8StringEncoding];
}

// AiOpponentPicker.readCatalog:66-106 ids, in catalog order. The two failure
// classes are the original catch branches: a JSONException (unparseable or
// mistyped document) and an unreadable/oversized asset or an empty model list
// (IOException / IllegalArgumentException). The caller maps them to the
// original Toast text (B15-R01 F3).
static NSArray<NSString *> *FLHostCatalogAIIDs(NSString *directory, BOOL *jsonError) {
    if (jsonError != NULL) *jsonError = NO;
    if (directory.length == 0) return nil;
    NSString *path = [directory stringByAppendingPathComponent:@"firstlight/ai_catalog.json"];
    NSData *data = [NSData dataWithContentsOfFile:path];
    // readCatalog:68-79: a missing/short asset fails the stream open, an
    // oversized one throws IOException; both reach the generic catch.
    if (data.length == 0 || data.length > 16 * 1024) return nil;
    id root = [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL];
    // readCatalog:80-84: the JSON parse and the schema/models reads throw
    // org.json.JSONException.
    if (root == nil || ![root isKindOfClass:[NSDictionary class]]) {
        if (jsonError != NULL) *jsonError = YES;
        return nil;
    }
    id models = ((NSDictionary *)root)[@"models"];
    if (![models isKindOfClass:[NSArray class]]) {
        if (jsonError != NULL) *jsonError = YES;
        return nil;
    }
    NSMutableArray<NSString *> *identifiers = [NSMutableArray array];
    for (id entry in (NSArray *)models) {
        if (![entry isKindOfClass:[NSDictionary class]]) continue;
        id identifier = ((NSDictionary *)entry)[@"id"];
        if ([identifier isKindOfClass:[NSString class]] && ((NSString *)identifier).length > 0) {
            [identifiers addObject:identifier];
        }
    }
    return identifiers;
}

// LocalBattleRuntime.useCurrentDeckForAllAi:185-204 + AiDeckSettings.saveForAll.
// Returns the original Toast text; commit failure keeps the previous copies.
static BOOL FLHostSaveDeckForAll(NSString *directory, NSString *deckJSON, NSString **message) {
    NSString *equipment = FLHostEquipmentJSON(deckJSON);
    if (equipment == nil) {
        if (message != NULL) *message = @"请先配置完整的八张牌和塔楼部队";
        return NO;
    }
    BOOL catalogJSONError = NO;
    NSArray<NSString *> *identifiers = FLHostCatalogAIIDs(directory, &catalogJSONError);
    if (identifiers == nil) {
        // readCatalog's generic catch ('保存失败') covers a missing/oversized
        // asset; only its JSONException catch shows the deck message.
        if (message != NULL) *message = catalogJSONError ? @"请先配置完整的八张牌和塔楼部队" : @"保存失败，请重试";
        return NO;
    }
    if (identifiers.count == 0) {
        // readCatalog:85-87 rejects an empty model list before saveForAll.
        if (message != NULL) *message = @"保存失败，请重试";
        return NO;
    }
    NSUserDefaults *defaults = FLHostDefaults(kFLAIDeckStoreName);
    for (NSString *identifier in identifiers) [defaults setObject:equipment forKey:identifier];
    if (![defaults synchronize]) {
        if (message != NULL) *message = @"保存失败，请重试";
        return NO;
    }
    if (message != NULL) *message = @"全部 AI 已使用当前卡组";
    return YES;
}

// LocalBattleRuntime.showRenamePlayer:239-247: trim to a non-empty 1-16 code
// point name with no ISO control characters.
static NSString *FLHostTrimmedPlayerName(NSString *name) {
    NSUInteger start = 0, end = name.length;
    while (start < end && [name characterAtIndex:start] <= 0x20) ++start;
    while (end > start && [name characterAtIndex:end - 1] <= 0x20) --end;
    return [name substringWithRange:NSMakeRange(start, end - start)];
}

static NSUInteger FLHostCodePointCount(NSString *text) {
    NSUInteger count = 0;
    for (NSUInteger index = 0; index < text.length; ++index) {
        if (CFStringIsSurrogateLowCharacter([text characterAtIndex:index])) continue;
        ++count;
    }
    return count;
}

static BOOL FLHostValidPlayerName(NSString *name) {
    NSString *trimmed = FLHostTrimmedPlayerName(name != nil ? name : @"");
    if (trimmed.length == 0 || FLHostCodePointCount(trimmed) > 16) return NO;
    for (NSUInteger index = 0; index < trimmed.length; ++index) {
        unichar character = [trimmed characterAtIndex:index];
        if ((character < 0x20) || (character >= 0x7f && character <= 0x9f)) return NO;
    }
    return YES;
}


// LocalBattleRuntime.showResult:146-148 display guard: a stale generation, an
// abandoned battle, or an already visible result dialog is dropped. It runs
// where the UI thread shows the dialog (runOnUiThread), not where the result
// is produced: the shell asks the host at the display edge
// (FLHostSessionPresentResult).
static BOOL FLHostResultDisplayable(int64_t generation, int64_t activeGeneration,
                                   int64_t abandonedGeneration, BOOL resultShown) {
    if (generation != 0 && (generation != activeGeneration || generation == abandonedGeneration)) return NO;
    return !resultShown;
}

// LocalBattleRuntime.showRenamePlayer:225 (no battle owns the active
// generation) plus a late request from an older Home generation.
static BOOL FLHostRenameRequestDispatchable(int64_t activeGeneration,
                                            unsigned long long requestGeneration,
                                            unsigned long long currentGeneration,
                                            BOOL renamePending) {
    if (activeGeneration != 0) return NO;
    if (requestGeneration != 0 && currentGeneration != 0 && requestGeneration != currentGeneration) return NO;
    return !renamePending;
}

@implementation FLHostBattleWorker {
    NSCondition *_condition;
    NSMutableArray<dispatch_block_t> *_tasks;
    NSThread *_thread;
    BOOL _started;

    NSString *_appDir;                 // <bundle> (schema/catalog live under firstlight/)
    PyObject *_runtimeObject;          // borrowed contract object, one reference held
    PyObject *_logObject;
    __weak FLPlatformRuntime *_platform;  // the runtime's ObjC face (session members)

    // LocalBattleRuntime.java static fields.
    NSString *_matchConfiguration;
    NSString *_homeFixture;             // the actionable boot fixture (rename rewrites it)
    int64_t _activeGeneration;
    int64_t _abandonedGeneration;
    int64_t _endedGeneration;

    // B15 host adapter events (ordered, bounded, consumed by the product UI).
    NSMutableArray<NSDictionary *> *_hostEvents;
    // Start-lifecycle terminals are single-slot state, like the original
    // g_local_home_requested boolean and the onNativeBattleCreated callback.
    // A full _hostEvents queue therefore cannot lose them. 0 = none.
    int64_t _battleCreatedPending;
    BOOL _battleAbandonedPending;
    BOOL _battleStartCancelledPending;
    BOOL _battleStartDroppedPending;
    // The picker request whose fixture this host submitted and whose start has
    // not terminalized yet; a drop that names another request is stale.
    unsigned long long _pendingMatchRequest;
    // LocalBattleRuntime.java:136 resultDialog.isShowing(): true while the
    // product UI displays the result surface for the last presented event.
    BOOL _resultShown;
}

+ (instancetype)shared {
    static FLHostBattleWorker *worker;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ worker = [[FLHostBattleWorker alloc] init]; });
    return worker;
}

- (instancetype)init {
    if ((self = [super init])) {
        _condition = [[NSCondition alloc] init];
        _tasks = [NSMutableArray array];
        _started = NO;
        _matchConfiguration = nil;
        _homeFixture = nil;
        _activeGeneration = 0;
        _abandonedGeneration = 0;
        _endedGeneration = 0;
        _hostEvents = [NSMutableArray array];
        _battleCreatedPending = 0;
        _battleAbandonedPending = NO;
        _battleStartCancelledPending = NO;
        _battleStartDroppedPending = NO;
        _pendingMatchRequest = 0;
        _resultShown = NO;
    }
    return self;
}

- (void)dealloc {
    Py_XDECREF(_runtimeObject);
    Py_XDECREF(_logObject);
}

- (void)setAppDir:(const char *)appDir {
    if (appDir == NULL) return;
    [_condition lock];
    _appDir = [NSString stringWithUTF8String:appDir];
    [_condition unlock];
}

- (void)setRuntimeObject:(PyObject *)runtime log:(PyObject *)log platform:(FLPlatformRuntime *)platform {
    [_condition lock];
    Py_XINCREF(runtime);
    Py_XINCREF(log);
    Py_XDECREF(_runtimeObject);
    Py_XDECREF(_logObject);
    _runtimeObject = runtime;
    _logObject = log;
    _platform = platform;
    [_condition unlock];
}

// One daemon thread, FIFO, process lifetime: the Android single-thread executor.
- (void)enqueue:(dispatch_block_t)task {
    if (task == nil) return;
    [_condition lock];
    [_tasks addObject:[task copy]];
    if (!_started) {
        _started = YES;
        _thread = [[NSThread alloc] initWithTarget:self selector:@selector(runLoop) object:nil];
        _thread.name = kHostWorkerThreadName;
        _thread.qualityOfService = NSQualityOfServiceUserInitiated;
        [_thread start];
    }
    [_condition signal];
    [_condition unlock];
}

- (void)runLoop {
    for (;;) {
        dispatch_block_t task = nil;
        [_condition lock];
        while (_tasks.count == 0) [_condition wait];
        task = _tasks.firstObject;
        if (task != nil) [_tasks removeObjectAtIndex:0];
        [_condition unlock];
        if (task == nil) continue;
        @autoreleasepool {
            task();
        }
    }
}

- (NSString *)schemaJSON {
    NSString *directory = nil;
    [_condition lock];
    directory = _appDir;
    [_condition unlock];
    if (directory.length == 0) return nil;
    NSString *path = [directory stringByAppendingPathComponent:@"firstlight/production_tensor_schema_uint8.json"];
    NSData *data = [NSData dataWithContentsOfFile:path];
    if (data.length == 0) return nil;
    return [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
}

// AiOpponentPicker.readCatalog label lookup (java:83-86). Missing id is the
// original "Unknown AI id" failure, never a synthesized label.
- (NSString *)catalogLabelForAI:(NSString *)aiId {
    NSString *directory = nil;
    [_condition lock];
    directory = _appDir;
    [_condition unlock];
    if (directory.length == 0 || aiId.length == 0) return nil;
    NSString *path = [directory stringByAppendingPathComponent:@"firstlight/ai_catalog.json"];
    NSData *data = [NSData dataWithContentsOfFile:path];
    if (data.length == 0 || data.length > 16 * 1024) return nil;
    id root = [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL];
    if (![root isKindOfClass:[NSDictionary class]]) return nil;
    id models = ((NSDictionary *)root)[@"models"];
    if (![models isKindOfClass:[NSArray class]]) return nil;
    for (id entry in (NSArray *)models) {
        if (![entry isKindOfClass:[NSDictionary class]]) continue;
        NSString *identifier = ((NSDictionary *)entry)[@"id"];
        NSString *label = ((NSDictionary *)entry)[@"label"];
        if ([identifier isKindOfClass:[NSString class]] && [identifier isEqualToString:aiId] &&
            [label isKindOfClass:[NSString class]] && label.length > 0) {
            return label;
        }
    }
    return nil;
}

- (NSString *)playerName {
    // LocalBattleRuntime.playerName:210-212: read at call time, default when unset.
    return FLHostPlayerName();
}

- (void)setHomeFixture:(NSString *)fixture {
    [_condition lock];
    _homeFixture = [fixture copy];
    [_condition unlock];
}

- (NSString *)homeFixture {
    [_condition lock];
    NSString *fixture = _homeFixture;
    [_condition unlock];
    return fixture;
}

- (FLPlatformRuntime *)platform {
    [_condition lock];
    FLPlatformRuntime *platform = _platform;
    [_condition unlock];
    return platform;
}

- (NSString *)appDirectory {
    [_condition lock];
    NSString *directory = _appDir;
    [_condition unlock];
    return directory;
}

// Ordered, bounded host events for the product UI (the Android Activity UI
// thread's dialog/Toast work). Producers are the observer/result sink and the
// probe host-request drain; the consumer is the shell on the same main queue.
- (void)pushHostEvent:(NSDictionary *)event {
    if (event == nil) return;
    [_condition lock];
    if (_hostEvents.count >= kHostEventQueueCapacity) {
        fprintf(stderr, "[flai-host] HOST_EVENT_QUEUE_FULL kind=%s\n",
                [event[@"kind"] UTF8String] ?: "");
        fflush(stderr);
    } else {
        [_hostEvents addObject:event];
    }
    [_condition unlock];
}

- (NSDictionary *)takeHostEvent {
    [_condition lock];
    NSDictionary *event = _hostEvents.firstObject;
    if (_battleCreatedPending != 0 &&
        (event == nil || ([event[@"kind"] isEqualToString:@"result"] &&
                          [event[@"generation"] longLongValue] == _battleCreatedPending))) {
        const int64_t generation = _battleCreatedPending;
        _battleCreatedPending = 0;
        [_condition unlock];
        return @{@"kind": @"battle_created", @"generation": @(generation)};
    }
    if (event != nil) {
        [_hostEvents removeObjectAtIndex:0];
        [_condition unlock];
        return event;
    }
    if (_battleStartCancelledPending) {
        _battleStartCancelledPending = NO;
        [_condition unlock];
        return @{@"kind": @"battle_start_cancelled"};
    }
    if (_battleAbandonedPending) {
        _battleAbandonedPending = NO;
        [_condition unlock];
        return @{@"kind": @"battle_abandoned"};
    }
    if (_battleStartDroppedPending) {
        _battleStartDroppedPending = NO;
        [_condition unlock];
        return @{@"kind": @"battle_start_dropped"};
    }
    [_condition unlock];
    return nil;
}

- (void)noteBattleCreated:(int64_t)generation {
    [_condition lock];
    _activeGeneration = generation;   // java:105, before the queued work
    _pendingMatchRequest = 0;
    _battleCreatedPending = generation;
    [_condition unlock];
}

- (BOOL)hasPendingHostEventKind:(NSString *)kind {
    [_condition lock];
    const BOOL found = [self hasPendingHostEventKindLocked:kind];
    [_condition unlock];
    return found;
}

- (BOOL)hasPendingHostEventKindLocked:(NSString *)kind {
    for (NSDictionary *event in _hostEvents) {
        if ([event[@"kind"] isEqualToString:kind]) return YES;
    }
    return NO;
}

- (void)pushHostNotice:(NSString *)message {
    if (message.length == 0) return;
    [self pushHostEvent:@{@"kind": @"notice", @"text": message}];
}

// Drain the probe's ordered host-request queue (CU-000278/000285). The rename
// request keeps LocalBattleRuntime.showRenamePlayer:225's guard (no battle owns
// the active generation) and drops a request from an older Home generation.
- (void)drainProbeHostRequests {
    typedef int (*TakeHostRequestFn)(int *, int *, unsigned long long *, unsigned long long *);
    typedef int (*TakeHostRequestExFn)(int *, int *, unsigned long long *, unsigned long long *,
                                       unsigned long long *);
    typedef unsigned long long (*SceneGenerationFn)(void);
    static TakeHostRequestFn take_host_request;
    static TakeHostRequestExFn take_host_request_ex;
    static SceneGenerationFn scene_generation;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        take_host_request = (TakeHostRequestFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_take_host_request");
        take_host_request_ex = (TakeHostRequestExFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_take_host_request_ex");
        scene_generation = (SceneGenerationFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_scene_generation");
    });
    if (take_host_request == NULL && take_host_request_ex == NULL) return;
    for (;;) {
        int kind = 0, arg = 0;
        unsigned long long request_id = 0, generation = 0, source_request = 0;
        if (take_host_request_ex != NULL) {
            if (!take_host_request_ex(&kind, &arg, &request_id, &generation, &source_request)) break;
        } else if (!take_host_request(&kind, &arg, &request_id, &generation)) {
            break;
        }
        (void)request_id;
        if (kind == 0) {
            [self pushHostEvent:@{@"kind": @"offline_notice", @"arg": @(arg),
                                  @"text": @"离线版支持卡组编辑和 AI 对战"}];
            continue;
        }
        if (kind == 2) {
            // local_app_scene.inc:244: the failed start asked for Home. The
            // original failure is a bare state store with no battle generation,
            // so the surface observes the state change and nothing else.
            [_condition lock];
            _pendingMatchRequest = 0;
            _battleAbandonedPending = YES;
            [_condition unlock];
            continue;
        }
        if (kind == 3) {
            // The picker request ended without a ready (preload failure,
            // timeout or scene teardown).  The start attempt has no battle
            // and the original surface simply stays Home.
            [_condition lock];
            _pendingMatchRequest = 0;
            _battleStartCancelledPending = YES;
            [_condition unlock];
            continue;
        }
        if (kind == 4) {
            // The pump dropped a submitted fixture before a start. The original
            // logs and stays Home, so the attempt ends without a Home request;
            // only the request this host actually submitted may end it.
            BOOL matched = NO;
            [_condition lock];
            matched = source_request != 0 && source_request == _pendingMatchRequest;
            if (matched) {
                _pendingMatchRequest = 0;
                _battleStartDroppedPending = YES;
            }
            [_condition unlock];
            continue;
        }
        if (kind != 1) continue;
        const unsigned long long current = scene_generation != NULL ? scene_generation() : 0;
        if (!FLHostRenameRequestDispatchable([self activeGeneration], generation,
                                             current,
                                             [self hasPendingHostEventKind:@"rename_request"])) {
            continue;
        }
        [self pushHostEvent:@{@"kind": @"rename_request", @"generation": @(generation),
                              @"text": FLHostPlayerName()}];
    }
}

- (NSString *)matchConfiguration {
    [_condition lock];
    NSString *configuration = _matchConfiguration;
    [_condition unlock];
    return configuration;
}

- (int64_t)activeGeneration {
    [_condition lock];
    const int64_t value = _activeGeneration;
    [_condition unlock];
    return value;
}

- (int64_t)abandonedGeneration {
    [_condition lock];
    const int64_t value = _abandonedGeneration;
    [_condition unlock];
    return value;
}

- (int64_t)endedGeneration {
    [_condition lock];
    const int64_t value = _endedGeneration;
    [_condition unlock];
    return value;
}

// LocalBattleRuntime.java:73-101 prepareMatch.
- (void)prepareMatch:(int64_t)request aiId:(NSString *)aiId deckJSON:(NSString *)deckJSON {
    NSString *workerAI = [aiId copy];
    NSString *workerDeck = [deckJSON copy];
    [self enqueue:^{
        if (workerAI.length == 0 || workerDeck.length == 0) {
            FLHostSessionEmit("prepareMatch", @"missing aiId or deck");
            [self showResult:0 code:-2];
            return;
        }
        PyGILState_STATE gil = PyGILState_Ensure();
        BOOL ok = NO;
        NSString *failure = @"match preparation failed";
        NSString *configuration = nil;
        PyObject *flort = NULL, *lease = NULL, *module = NULL, *fixture = NULL;
        do {
            flort = PyImport_ImportModule("_flort");
            if (flort == NULL) { failure = FLHostPythonErrorText(@"policy carrier unavailable"); break; }
            lease = PyObject_CallMethod(flort, "acquire", NULL);
            if (lease == NULL) { failure = FLHostPythonErrorText(@"policy acquire failed"); break; }
            PyObject *current = PyObject_CallMethod(flort, "is_current", "O", lease);
            const int isCurrent = current != NULL && PyObject_IsTrue(current) == 1;
            Py_XDECREF(current);
            PyObject *info = PyObject_CallMethod(flort, "lease_info", "O", lease);
            NSString *leaseAI = nil;
            if (info != NULL) {
                PyObject *value = PyDict_GetItemString(info, "ai_id");
                if (value != NULL && PyUnicode_Check(value)) {
                    const char *utf8 = PyUnicode_AsUTF8(value);
                    if (utf8 != NULL) leaseAI = [NSString stringWithUTF8String:utf8];
                }
                Py_DECREF(info);
            }
            // java:76-78: policy==null || !aiId.equals(lease.aiId) || !isCurrent.
            if (!isCurrent || ![leaseAI isEqualToString:workerAI]) {
                failure = @"Selected policy changed";
                break;
            }
            module = PyImport_ImportModule("mobile_fair_app");
            if (module == NULL) { failure = FLHostPythonErrorText(@"mobile_fair_app unavailable"); break; }
            // AiDeckSettings.savedDeck(activity, aiId): the independent store
            // keyed by the model id, default "" when the AI has no saved deck.
            NSString *opponentDeck = FLHostSavedDeckForAI(workerAI);
            fixture = PyObject_CallMethod(module, "create_match", "sss",
                                          workerDeck.UTF8String, workerAI.UTF8String,
                                          opponentDeck.UTF8String);
            if (fixture == NULL || !PyUnicode_Check(fixture)) {
                failure = FLHostPythonErrorText(@"create_match failed");
                break;
            }
            const char *fixtureUTF8 = PyUnicode_AsUTF8(fixture);
            NSString *fixtureText = fixtureUTF8 != NULL ? [NSString stringWithUTF8String:fixtureUTF8] : nil;
            // java:80-81 withPlayerName(fixture, playerName()).
            NSString *named = FLHostFixtureSettingAvatarName(fixtureText, 0, [self playerName]);
            if (named == nil) { failure = @"fixture is not a local match object"; break; }
            NSString *label = [self catalogLabelForAI:workerAI];
            if (label == nil) { failure = [NSString stringWithFormat:@"Unknown AI id: %@", workerAI]; break; }
            // java:87-90 battle.avatar1.name = opponent label.
            configuration = FLHostFixtureSettingAvatarName(named, 1, label);
            if (configuration == nil) { failure = @"fixture is not a local match object"; break; }
            ok = YES;
        } while (0);
        Py_XDECREF(fixture);
        Py_XDECREF(module);
        Py_XDECREF(lease);
        Py_XDECREF(flort);
        PyGILState_Release(gil);

        if (!ok) {
            FLHostSessionEmit("prepareMatch", [NSString stringWithFormat:@"failed request=%lld: %@",
                                                                         (long long)request, failure]);
            [self showResult:0 code:-2];
            return;
        }
        [_condition lock];
        _matchConfiguration = configuration;
        // The fixture becomes the session's pending fixture under this request;
        // a drop for this request may now end the attempt.
        _pendingMatchRequest = (unsigned long long)request;
        [_condition unlock];
        FLPlatformRuntime *platform = nil;
        [_condition lock];
        platform = _platform;
        [_condition unlock];
        // java:92: nativeSubmitMatch(request, fixture). The session keeps it only
        // while request == the request the pump handed to prepareMatch.
        [platform submitLocalSessionMatch:(uint64_t)request fixture:configuration];
        FLHostSessionEmit("prepareMatch", [NSString stringWithFormat:@"submitted request=%lld bytes=%lu",
                                                                     (long long)request,
                                                                     (unsigned long)configuration.length]);
    }];
}

// LocalBattleRuntime.java:104-123 onNativeBattleCreated.
- (void)battleCreated:(int64_t)generation {
    [self noteBattleCreated:generation];
    [self enqueue:^{
        PyGILState_STATE gil = PyGILState_Ensure();
        BOOL ok = NO;
        NSString *failure = @"battle pipeline failed";
        PyObject *flort = NULL, *lease = NULL, *abi = NULL, *module = NULL, *function = NULL, *args = NULL,
                 *kwargs = NULL, *result = NULL;
        do {
            flort = PyImport_ImportModule("_flort");
            if (flort == NULL) { failure = FLHostPythonErrorText(@"policy carrier unavailable"); break; }
            lease = PyObject_CallMethod(flort, "acquire", NULL);
            if (lease == NULL) { failure = FLHostPythonErrorText(@"policy acquire failed"); break; }
            PyObject *current = PyObject_CallMethod(flort, "is_current", "O", lease);
            const int isCurrent = current != NULL && PyObject_IsTrue(current) == 1;
            Py_XDECREF(current);
            if (!isCurrent) { failure = @"Policy unavailable"; break; }
            const char *schema = NULL, *binding = NULL, *policyId = NULL;
            abi = PyObject_CallMethod(flort, "lease_abi", "O", lease);
            if (abi == NULL || !PyArg_ParseTuple(abi, "ssz", &schema, &binding, &policyId)) {
                failure = FLHostPythonErrorText(@"policy ABI unavailable");
                break;
            }
            FLPlatformRuntime *platform = nil;
            [_condition lock];
            platform = _platform;
            [_condition unlock];
            // java:110-111 RecurrentPolicySession.beginBattle(generation).get().
            // The acquired lease is this battle's PolicyLease: java:126 checks
            // it per step, so the recurrent owner retains it until java:121's
            // abortBattle(generation) releases it.
            if (![platform beginBattleForGeneration:generation
                                             lease:(void *)lease
                                       bindingJSON:[NSString stringWithUTF8String:binding]]) {
                failure = @"recurrent state binding unavailable";
                break;
            }
            module = PyImport_ImportModule("mobile_fair_app");
            if (module == NULL) { failure = FLHostPythonErrorText(@"mobile_fair_app unavailable"); break; }
            function = PyObject_GetAttrString(module, "run_device_match");
            if (function == NULL || !PyCallable_Check(function)) {
                failure = @"run_device_match unavailable";
                break;
            }
            NSString *configuration = [self matchConfiguration];
            if (configuration.length == 0) {
                failure = @"prepared match configuration unavailable";
                break;
            }
            args = Py_BuildValue("(Lss)", (long long)generation, schema, configuration.UTF8String);
            kwargs = Py_BuildValue("{s:z}", "policy_id", policyId);
            if (args == NULL || kwargs == NULL) { failure = @"run_device_match arguments unavailable"; break; }
            [_condition lock];
            PyObject *runtimeObject = _runtimeObject;
            PyObject *logObject = _logObject;
            if (runtimeObject != NULL) PyDict_SetItemString(kwargs, "runtime", runtimeObject);
            if (logObject != NULL) PyDict_SetItemString(kwargs, "log", logObject);
            [_condition unlock];
            result = PyObject_Call(function, args, kwargs);
            if (result == NULL) { failure = FLHostPythonErrorText(@"run_device_match failed"); break; }
            ok = YES;
        } while (0);
        Py_XDECREF(result);
        Py_XDECREF(kwargs);
        Py_XDECREF(args);
        Py_XDECREF(function);
        Py_XDECREF(module);
        Py_XDECREF(abi);
        Py_XDECREF(lease);
        Py_XDECREF(flort);
        PyGILState_Release(gil);

        if (!ok) {
            FLPlatformRuntime *platform = nil;
            [_condition lock];
            platform = _platform;
            const int64_t abandoned = _abandonedGeneration;
            const int64_t ended = _endedGeneration;
            [_condition unlock];
            // java:113-120: a battle the player already left or that finalised
            // closes quietly; anything else aborts THIS task's generation and
            // reports the failure through the same result sink.
            if (abandoned == generation) {
                FLHostSessionEmit("battleCreated", [NSString stringWithFormat:@"battle left generation=%lld",
                                                                             (long long)generation]);
            } else if (ended == generation) {
                FLHostSessionEmit("battleCreated", [NSString stringWithFormat:@"finalized worker closed generation=%lld",
                                                                             (long long)generation]);
            } else {
                typedef int (*AbortWorkerFailureFn)(uint64_t);
                AbortWorkerFailureFn abort_worker_failure = (AbortWorkerFailureFn)dlsym(
                    RTLD_DEFAULT, "crprobe_host_local_abort_worker_failure");
                BOOL report = YES;
                if (abort_worker_failure != NULL) {
                    report = abort_worker_failure((uint64_t)generation) == 1;
                } else {
                    [platform abortLocalSessionForGeneration:(uint64_t)generation];
                }
                if (report) {
                    os_log_error(OS_LOG_DEFAULT, "[flai-host] Battle pipeline failed generation=%lld: %{public}s",
                                 (long long)generation, failure.UTF8String ?: "");
                    FLHostSessionEmit("battleCreated", [NSString stringWithFormat:@"failed generation=%lld: %@",
                                                                                 (long long)generation, failure]);
                    [self showResult:generation code:-2];
                }
            }
        } else {
            FLHostSessionEmit("battleCreated", [NSString stringWithFormat:@"completed generation=%lld",
                                                                         (long long)generation]);
        }
        // java:121 finally: abortBattle(generation); recurrent=null; lease=null.
        FLPlatformRuntime *platform = nil;
        [_condition lock];
        platform = _platform;
        [_condition unlock];
        [platform abortBattleForGeneration:generation];
    }];
}

// LocalBattleRuntime.java:141-157 showResult. The producer half is the
// generation bookkeeping (java:143-144) and the ordered event the UI thread
// consumes. The stale/abandoned/already-visible guard (java:146-148) runs at
// the display edge in presentResultForGeneration:code:title:message:action:,
// because that is where the Activity's runOnUiThread block evaluated it.
- (void)showResult:(int64_t)generation code:(int)code {
    [_condition lock];
    if (generation > 0 && code != -2 && code != -3) _endedGeneration = generation;
    const int64_t active = _activeGeneration;
    BOOL queueResult = YES;
    if (_hostEvents.count >= kHostEventQueueCapacity) {
        // Reserve space beyond the ordinary FIFO for the active battle and
        // generation zero. Preserve arrival order and recheck the original
        // display guards when the shell consumes either result.
        queueResult = FLHostResultDisplayable(generation, active, _abandonedGeneration, _resultShown);
        NSUInteger stale = NSNotFound;
        for (NSUInteger index = 0; queueResult && index < _hostEvents.count; ++index) {
            NSDictionary *queued = _hostEvents[index];
            if (![queued[@"kind"] isEqualToString:@"result"]) continue;
            const int64_t queuedGeneration = [queued[@"generation"] longLongValue];
            if (queuedGeneration == generation) queueResult = NO;
            else if (!FLHostResultDisplayable(queuedGeneration, active, _abandonedGeneration, NO))
                stale = index;
        }
        if (queueResult && _hostEvents.count >= kHostEventQueueCapacity + 2) {
            if (stale != NSNotFound) [_hostEvents removeObjectAtIndex:stale];
            else queueResult = NO;
        }
    }
    if (queueResult)
        [_hostEvents addObject:@{@"kind": @"result", @"generation": @(generation), @"code": @(code)}];
    [_condition unlock];
    FLHostSessionEmit("showResult", [NSString stringWithFormat:@"generation=%lld code=%d active=%lld",
                                                                 (long long)generation, code,
                                                                 (long long)active]);
}

// LocalBattleRuntime.java:146-157, evaluated when the UI thread displays the
// result. Returns NO when the original guard drops it (stale generation,
// abandoned battle, or a result dialog already showing); on YES it latches
// "showing" and returns the exact dialog title/message/positive-button text
// (java:150-157). The shell renders those strings verbatim.
- (BOOL)presentResultForGeneration:(int64_t)generation code:(int)code
                              title:(NSString **)title
                            message:(NSString **)message
                             action:(NSString **)action {
    [_condition lock];
    const int64_t active = _activeGeneration;
    const int64_t abandoned = _abandonedGeneration;
    const BOOL displayable = FLHostResultDisplayable(generation, active, abandoned, _resultShown);
    if (displayable) _resultShown = YES;
    [_condition unlock];
    if (!displayable) return NO;
    NSString *text = nil;
    NSString *body = nil;
    switch (code) {
        case -3: text = @"卡组未完成"; body = @"请在卡组中配置八张不同的卡牌。"; break;
        case -2: text = @"本地对局暂时无法继续"; body = @"运行记录已保存在设备日志中。"; break;
        case 0: text = @"胜利"; body = @"离线对局已结束。"; break;
        case 1: text = @"对局结束"; body = @"离线对局已结束。"; break;
        default: text = @"平局"; body = @"离线对局已结束。"; break;
    }
    if (title != NULL) *title = text;
    if (message != NULL) *message = body;
    // java:155: generation 0 owns no native battle, so its button only dismisses.
    if (action != NULL) *action = generation == 0 ? @"确定" : @"返回大厅";
    return YES;
}

// The result surface closed (positive button or leave): resultDialog is no
// longer showing (java:136).
- (void)dismissResult {
    [_condition lock];
    _resultShown = NO;
    [_condition unlock];
}

// LocalBattleRuntime.java:159-171 onBackPressed positive: leave this battle,
// then ask the pump for Home. Only the current battle can be abandoned.
- (void)abandon:(int64_t)generation {
    [_condition lock];
    const int64_t active = _activeGeneration;
    if (generation == 0 || active == 0 || generation != active) {
        [_condition unlock];
        return;
    }
    _abandonedGeneration = generation;
    _activeGeneration = 0;
    FLPlatformRuntime *platform = _platform;
    [_condition unlock];
    [platform requestLocalSessionReturnHome];
}

// LocalBattleRuntime.java:153 result dialog positive: the finished battle
// returns Home and no longer owns the active generation.
- (BOOL)finishAndReturnHomeForGeneration:(int64_t)generation {
    if (generation == 0) return NO;
    [_condition lock];
    if (_activeGeneration != generation || _abandonedGeneration == generation) {
        [_condition unlock];
        return NO;
    }
    _activeGeneration = 0;
    FLPlatformRuntime *platform = _platform;
    [_condition unlock];
    [platform requestLocalSessionReturnHome];
    return YES;
}

@end

// Registers the host observer on the runner through the existing public
// attach member; the runner stores it in the pre-existing _localObserver ivar
// and the RT-03 sink trampolines read it at call time. Idempotent: the same
// host observer object is reused and the latest registration wins.
int FLHostAttachLocalSessionObserver(FLPlatformRuntime *runtime) {
    if (runtime == nil) return -1;
    static FLHostSessionObserver *observer;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ observer = [[FLHostSessionObserver alloc] init]; });
    [runtime attachLocalSessionObserver:observer];
    return 0;
}

// Read-only evidence projection of the callbacks this host has received.
const char *FLHostSessionObserverStatus(void) {
    static char text[256];  // trace-only, single-threaded, process-lifetime: no locking, not shared state
    const int prepare = __atomic_load_n(&g_host_prepare_count, __ATOMIC_RELAXED);
    const int battle = __atomic_load_n(&g_host_battle_count, __ATOMIC_RELAXED);
    const int result = __atomic_load_n(&g_host_result_count, __ATOMIC_RELAXED);
    snprintf(text, sizeof(text),
             "{\"ok\":true,\"prepareMatch\":%d,\"battleCreated\":%d,\"showResult\":%d}",
             prepare, battle, result);
    return text;
}

// ---- host session protocol (C01) -------------------------------------------
//
// The Android LocalBattleRuntime JNI entries have no iOS counterpart (no JVM), so
// the host calls the pre-existing FLNativeRunner / FLPlatformRuntime session
// members added by S-C. Each host entry below is a thin forwarder to one of
// those members, which in turn calls the already-implemented probe session body
// (crprobe_host_local_*). There is no second session store, no second pump and
// no probe verb on this path: the host owns the transition, the runtime owns the
// session, and the probe owns the body.
//
// Fail-closed: a nil runtime returns -1 and does nothing. The members are
// exercised by the host that created the runtime (flai_boot.m calls
// FLHostCreateRuntime, which installs the observer and the lifecycle relay).

int FLHostSessionSetForeground(FLPlatformRuntime *runtime, int foreground) {
    if (runtime == nil) return -1;
    [runtime setForeground:(foreground != 0)];
    return 0;
}

int FLHostSessionAbort(FLPlatformRuntime *runtime, uint64_t generation) {
    if (runtime == nil) return -1;
    [runtime abortLocalSessionForGeneration:generation];
    return 0;
}

int FLHostSessionReturnHome(FLPlatformRuntime *runtime) {
    if (runtime == nil) return -1;
    [runtime requestLocalSessionReturnHome];
    return 0;
}

int FLHostSessionBootReady(FLPlatformRuntime *runtime, const char *fixture) {
    if (runtime == nil || fixture == NULL) return -1;
    NSString *text = [NSString stringWithUTF8String:fixture];
    if (text == nil) return -1;
    [runtime setLocalSessionBootReady:text];
    return 0;
}

int FLHostSessionSubmitMatch(FLPlatformRuntime *runtime, uint64_t request,
                            const char *fixture) {
    if (runtime == nil || fixture == NULL) return -1;
    NSString *text = [NSString stringWithUTF8String:fixture];
    if (text == nil) return -1;
    [runtime submitLocalSessionMatch:request fixture:text];
    return 0;
}

// The product face's start entry (Android: BattlePickerRouter.requestFromNative
// -> model preload -> nativeOnBattleReady). The Swift surface already owns the
// AI page, so it passes the selected id; the probe bridge allocates the real
// request id and the host picker half preloads/commits the model identity.
// Returns 1 when a request owns the start (new or already pending), 0 when the
// picker declined, -1 when the probe image or the id is unavailable.
int FLHostSessionRequestBattle(const char *aiId) {
    typedef int (*RequestBattleFn)(const char *);
    static RequestBattleFn request_battle;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        request_battle = (RequestBattleFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_request_battle");
    });
    if (request_battle == NULL || aiId == NULL) return -1;
    return request_battle(aiId);
}

int FLHostSessionRename(FLPlatformRuntime *runtime, const char *name) {
    if (runtime == nil || name == NULL) return -1;
    NSString *text = [NSString stringWithUTF8String:name];
    if (text == nil) return -1;
    [runtime requestLocalSessionRename:text];
    return 0;
}

// Read-only projection of the runtime's session state (the Android wait-loop
// predicate exposed as a value). Copies into a static buffer so the returned
// pointer outlives the autorelease pool; it changes no state.
const char *FLHostSessionStatus(FLPlatformRuntime *runtime) {
    static char text[4096];  // trace-only, single-threaded, process-lifetime: no locking, not shared state
    if (runtime == nil) return NULL;
    NSString *status = [runtime sessionStatus];
    if (status == nil) return NULL;
    const char *utf8 = status.UTF8String;
    if (utf8 == NULL) return NULL;
    snprintf(text, sizeof(text), "%s", utf8);
    return text;
}

// Read-only projection of the probe-local session store. This is the same
// build-time export the runtime binds for the session members; it changes no
// state. The host uses it only for evidence and to read the session's own
// current generation (the abort guard is generation-scoped). A missing probe
// image returns NULL, exactly like a missing member.
const char *FLHostSessionProbeStatus(void) {
    typedef bool (*StatusFn)(char *, size_t);
    static StatusFn status_fn;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        status_fn = (StatusFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_session_status");
    });
    static char text[2048];  // trace-only, single-threaded, process-lifetime: no locking, not shared state
    if (status_fn == NULL) return NULL;
    if (!status_fn(text, sizeof(text))) return NULL;
    return text;
}

static int FLHostSessionProbeGeneration(uint64_t *generation) {
    if (generation == NULL) return -1;
    const char *status = FLHostSessionProbeStatus();
    if (status == NULL) return -1;
    NSString *text = [NSString stringWithUTF8String:status];
    if (text == nil) return -1;
    NSData *data = [text dataUsingEncoding:NSUTF8StringEncoding];
    if (data == nil) return -1;
    id object = [NSJSONSerialization JSONObjectWithData:data options:0 error:NULL];
    if (![object isKindOfClass:[NSDictionary class]]) return -1;
    NSNumber *value = ((NSDictionary *)object)[@"generation"];
    if (![value isKindOfClass:[NSNumber class]]) return -1;
    *generation = (uint64_t)value.unsignedLongLongValue;
    return 0;
}

// LocalBattleRuntime.start() prepares Home on the same worker as battles.
// Keep its fixture for rename, then pass it to the CU-000244 session entry.
void FLHostSessionStageBootFixture(PyObject *runtime, void (^completion)(int)) {
    FLPlatformRuntime *platform = runtime != NULL ? FLRuntimePlatformObject(runtime) : nil;
    if (platform == nil) {
        completion(-1);
        return;
    }
    // The host constructor attach ran through FLHostCreateRuntime before the
    // probe image's C++ static initializers (this deferred block runs after
    // them), so re-run the same idempotent attach member here. One registration
    // path, no second registry: the observer must be live before boot-ready is
    // latched, exactly as the Android nativeAttach precedes nativeBootReady.
    (void)FLHostAttachLocalSessionObserver(platform);
    FLHostBattleWorker *worker = [FLHostBattleWorker shared];
    [worker enqueue:^{
        static const char *const homeDeck =
            "[26000000,26000001,26000005,28000001,28000000,26000003,26000014,26000018]";
        PyGILState_STATE gil = PyGILState_Ensure();
        PyObject *module = PyImport_ImportModule("mobile_fair_app");
        PyObject *warmed = module != NULL ? PyObject_CallMethod(module, "prewarm", NULL) : NULL;
        NSString *schema = warmed != NULL ? [worker schemaJSON] : nil;
        PyObject *fixture = schema.length > 0
            ? PyObject_CallMethod(module, "create_match", "ss", homeDeck, "general") : NULL;
        const char *utf8 = fixture != NULL && PyUnicode_Check(fixture) ? PyUnicode_AsUTF8(fixture) : NULL;
        NSString *home = utf8 != NULL
            ? FLHostFixtureSettingAvatarName([NSString stringWithUTF8String:utf8], 0, FLHostPlayerName()) : nil;
        NSString *failure = home == nil ? FLHostPythonErrorText(@"Home fixture preparation failed") : nil;
        Py_XDECREF(fixture);
        Py_XDECREF(warmed);
        Py_XDECREF(module);
        PyGILState_Release(gil);

        if (home == nil) {
            FLHostSessionEmit("bootFixture", failure);
            [worker showResult:0 code:-2];
            completion(-1);
            return;
        }
        [worker setHomeFixture:home];
        completion(FLHostSessionBootReady(platform, home.UTF8String));
    }];
}

// CU-000250: abort the generation the session store reports as current. The
// Android entry only stops the current generation; reading the store's own
// generation keeps that guard intact (no guessed/derived id). Fail-closed when
// the probe image or the projection is absent.
int FLHostSessionAbortCurrent(FLPlatformRuntime *runtime) {
    if (runtime == nil) return -1;
    uint64_t generation = 0;
    if (FLHostSessionProbeGeneration(&generation) != 0) return -1;
    [runtime abortLocalSessionForGeneration:generation];
    return 0;
}

// Attach/sink last: the RT-03 forward-only sink needs a host
// FLLocalSessionObserver implementer, which this file already provides for
// CU-000260. This is the same registration, not a second one.

// ---- policy identity + runner pins (CU-000245 / CU-000226 parent input) ------
//
// GameOrtBootstrap.setModel(context, aiId, spec) commits (aiId, modelSHA256) and
// PolicyLease carries that identity (GameOrtBootstrap.java:67-136, 150-157).
// The iOS policy carrier already models the same selection: `_flort.load` takes
// the declared (ai_id, model sha256) and `lease_info` reports it. Passing them
// here is what makes prepareMatch's `aiId.equals(lease.aiId)` check meaningful;
// omitting them leaves every lease's ai_id empty.
int FLHostLoadOrtIdentity(const char *modelPath, const char *schemaJSON,
                          const char *bindingJSON, const char *aiID,
                          const char *modelSHA256) {
    if (modelPath == NULL || schemaJSON == NULL || bindingJSON == NULL) return -1;
    PyObject *module = PyImport_ImportModule("_flort");
    if (module == NULL) { PyErr_Print(); return -1; }
    PyObject *result = NULL;
    if (aiID != NULL && modelSHA256 != NULL) {
        result = PyObject_CallMethod(module, "load", "sssss", modelPath, schemaJSON, bindingJSON,
                                     aiID, modelSHA256);
    } else {
        result = PyObject_CallMethod(module, "load", "sss", modelPath, schemaJSON, bindingJSON);
    }
    Py_DECREF(module);
    if (result == NULL) { PyErr_Print(); return -1; }
    Py_DECREF(result);
    return 0;
}

// The pinned expectation for one policy id: PolicyModelCatalog.forId's fixed
// (id -> SHA-256) record, generated from src/runtime/models/MANIFEST.sha256.
// Unknown ids are refused like the original catalog's default throw; the model
// file is never hashed here, so a modified model cannot declare itself valid.
static const char *FLHostPinnedModelSHA256(const char *aiID) {
    if (aiID == NULL) return NULL;
    for (size_t index = 0; index < kFLAIModelIdentityCount; ++index) {
        if (strcmp(aiID, kFLAIModelIdentities[index].id) == 0) {
            return kFLAIModelIdentities[index].sha256;
        }
    }
    return NULL;
}

int FLHostLoadOrtFromFile(const char *modelPath, const char *schemaJSON,
                          const char *bindingJSON, const char *aiID) {
    if (modelPath == NULL || schemaJSON == NULL || bindingJSON == NULL) return -1;
    const char *expected = FLHostPinnedModelSHA256(aiID);
    if (expected == NULL) {
        fprintf(stderr, "[flai-host] MODEL_IDENTITY unknown ai id=%s\n", aiID ?: "(null)");
        fflush(stderr);
        return -1;
    }
    // Declared = the fixed catalog value; _flort hashes the file and rejects a
    // difference (flort_policy_load, the installVerifiedModel mismatch path).
    return FLHostLoadOrtIdentity(modelPath, schemaJSON, bindingJSON, aiID, expected);
}

// ---- host boot binding (worker objects + runner pins) -----------------------
//
// Android LocalBattleRuntime.start() wires the worker and the policy bootstrap
// before the first frame. This host entry is that one boot step for iOS: it
// hands the worker the injected runtime/log objects and the bundle directory
// (schema + catalog), exactly once.
int FLHostSessionBindHost(PyObject *runtime, PyObject *log, const char *appDir) {
    if (runtime == NULL || log == NULL || appDir == NULL) return -1;
    FLPlatformRuntime *platform = FLRuntimePlatformObject(runtime);
    if (platform == nil) return -1;
    FLHostBattleWorker *worker = [FLHostBattleWorker shared];
    [worker setAppDir:appDir];
    [worker setRuntimeObject:runtime log:log platform:platform];
    return 0;
}

// Product host installation of the same expected identity that the diagnostic
// probe binds before its frame carrier. Both use the probe's one pin store.
int FLHostSessionBindRunnerPins(const char *appDir) {
    CRProbeRunnerPinsBinder bindPins =
        (CRProbeRunnerPinsBinder)dlsym(RTLD_DEFAULT, "crprobe_host_local_bind_pins");
    const int rc = CRProbeReadRunnerIdentityRecord(appDir, bindPins);
    fprintf(stderr, "[flai-host] RUNNER_PINS rc=%d\n", rc);
    fflush(stderr);
    return rc;
}

// LocalBattleRuntime.java:153 / :167: the two host transitions that ask the
// scene pump for Home. They carry the original generation inputs and guards
// (worker.abandon / finishAndReturnHomeForGeneration); the product result/leave
// surface that triggers them is not this batch's UI.
int FLHostSessionFinishAndReturnHome(FLPlatformRuntime *runtime, int64_t generation) {
    if (runtime == nil) return -1;
    [[FLHostBattleWorker shared] finishAndReturnHomeForGeneration:generation];
    return 0;
}

int FLHostSessionAbandon(FLPlatformRuntime *runtime, int64_t generation) {
    if (runtime == nil) return -1;
    [[FLHostBattleWorker shared] abandon:generation];
    return 0;
}
// ---- B15 product host entries -----------------------------------------------
//
// The result/leave surface (LocalBattleRuntime.java:141-171 showResult /
// onBackPressed) and the AI-deck/profile consumers (AiDeckSettings.java:13-40,
// LocalBattleRuntime.java:176-218) are triggered by the product UI. These
// entries expose the same state machines; the UI only chooses display and the
// positive/negative action, exactly as the Android Activity did.

void FLHostSessionPostNotice(const char *message) {
    if (message == NULL) return;
    @autoreleasepool {
        [[FLHostBattleWorker shared] pushHostNotice:[NSString stringWithUTF8String:message]];
    }
}

// Ordered host event for the product UI. 1=offline_notice, 2=rename_request,
// 3=result, 4=notice, 5=battle_created (the original onNativeBattleCreated),
// 6=battle_abandoned (the failed start's Home request), 7=battle_start_cancelled
// (the picker request ended without a ready), 8=battle_start_dropped (the pump
// dropped a submitted fixture before a start; the surface stays Home).
int FLHostSessionTakeHostEvent(int *kind, long long *generation, int *code,
                               char *text, size_t capacity) {
    if (kind == NULL) return 0;
    NSDictionary *event = [[FLHostBattleWorker shared] takeHostEvent];
    if (event == nil) return 0;
    NSString *name = event[@"kind"];
    if ([name isEqualToString:@"offline_notice"]) *kind = 1;
    else if ([name isEqualToString:@"rename_request"]) *kind = 2;
    else if ([name isEqualToString:@"result"]) *kind = 3;
    else if ([name isEqualToString:@"notice"]) *kind = 4;
    else if ([name isEqualToString:@"battle_created"]) *kind = 5;
    else if ([name isEqualToString:@"battle_abandoned"]) *kind = 6;
    else if ([name isEqualToString:@"battle_start_cancelled"]) *kind = 7;
    else if ([name isEqualToString:@"battle_start_dropped"]) *kind = 8;
    else return 0;
    if (generation != NULL) {
        NSNumber *value = event[@"generation"];
        *generation = [value isKindOfClass:[NSNumber class]] ? value.longLongValue : 0;
    }
    if (code != NULL) {
        NSNumber *value = event[@"code"];
        *code = [value isKindOfClass:[NSNumber class]] ? value.intValue : 0;
    }
    if (text != NULL && capacity > 0) {
        NSString *value = event[@"text"];
        const char *utf8 = [value isKindOfClass:[NSString class]] ? value.UTF8String : NULL;
        snprintf(text, capacity, "%s", utf8 != NULL ? utf8 : "");
    }
    return 1;
}

// Called by the probe after it enqueues an ordered host request.
int FLHostHostRequestAvailable(void) {
    [[FLHostBattleWorker shared] drainProbeHostRequests];
    return 0;
}

int FLHostSessionActiveGeneration(int64_t *generation) {
    if (generation == NULL) return -1;
    *generation = [[FLHostBattleWorker shared] activeGeneration];
    return 0;
}

// Result dialog positive: return Home for the finished battle (java:153).
int FLHostSessionFinishGeneration(int64_t generation) {
    return [[FLHostBattleWorker shared] finishAndReturnHomeForGeneration:generation] ? 0 : -1;
}

int FLHostSessionFinishCurrent(void) {
    const int64_t generation = [[FLHostBattleWorker shared] activeGeneration];
    return FLHostSessionFinishGeneration(generation);
}

// java:146-148 at the display edge, with java:150-157's dialog text. The shell
// consumes one ordered result event and asks this before showing anything; 0
// means the original guard dropped it (no state or text is produced).
int FLHostSessionPresentResult(int64_t generation, int code,
                               char *title, size_t titleCapacity,
                               char *message, size_t messageCapacity,
                               char *action, size_t actionCapacity) {
    NSString *text = nil, *body = nil, *button = nil;
    if (![[FLHostBattleWorker shared] presentResultForGeneration:generation code:code
                                                           title:&text message:&body
                                                            action:&button]) {
        return 0;
    }
    if (title != NULL && titleCapacity > 0) snprintf(title, titleCapacity, "%s", text != nil ? text.UTF8String : "");
    if (message != NULL && messageCapacity > 0) snprintf(message, messageCapacity, "%s", body != nil ? body.UTF8String : "");
    if (action != NULL && actionCapacity > 0) snprintf(action, actionCapacity, "%s", button != nil ? button.UTF8String : "");
    if (message != NULL && messageCapacity > 0) snprintf(message, messageCapacity, "%s", body.UTF8String ?: "");
    if (action != NULL && actionCapacity > 0) snprintf(action, actionCapacity, "%s", button.UTF8String ?: "");
    return 1;
}

// The product result surface closed (return-home or leave).
int FLHostSessionDismissResult(void) {
    [[FLHostBattleWorker shared] dismissResult];
    return 0;
}

// Leave dialog positive: abandon the current battle, then return Home (java:167).
// Leave dialog positive: abandon the current battle, then return Home (java:167).
int FLHostSessionLeaveCurrent(void) {
    const int64_t generation = [[FLHostBattleWorker shared] activeGeneration];
    if (generation == 0) return -1;
    [[FLHostBattleWorker shared] abandon:generation];
    return 0;
}

int FLHostSessionPlayerName(char *out, size_t capacity) {
    if (out == NULL || capacity == 0) return -1;
    const char *name = FLHostPlayerName().UTF8String;
    snprintf(out, capacity, "%s", name != NULL ? name : "");
    return 0;
}

int FLHostSessionValidatePlayerName(const char *name) {
    if (name == NULL) return -1;
    NSString *text = [NSString stringWithUTF8String:name];
    return FLHostValidPlayerName(text) ? 0 : -1;
}

// java:247-255 worker half: rewrite the home fixture, persist first, then latch
// boot-ready and hand the name to the native session. A missing fixture is the
// original preparation failure and changes nothing.
int FLHostSessionApplyPlayerName(const char *name) {
    if (name == NULL) return -1;
    NSString *text = [NSString stringWithUTF8String:name];
    if (!FLHostValidPlayerName(text)) return -1;
    NSString *trimmed = FLHostTrimmedPlayerName(text);
    FLHostBattleWorker *worker = [FLHostBattleWorker shared];
    NSString *updated = FLHostFixtureSettingAvatarName([worker homeFixture], 0, trimmed);
    if (updated == nil) return -3;
    if (!FLHostSetPlayerName(trimmed)) return -2;
    [worker setHomeFixture:updated];
    FLPlatformRuntime *platform = [worker platform];
    if (platform != nil) (void)FLHostSessionBootReady(platform, updated.UTF8String);
    typedef void (*RenameFn)(const char *);
    static RenameFn rename_player;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        rename_player = (RenameFn)dlsym(RTLD_DEFAULT, "crprobe_host_local_rename_player");
    });
    if (rename_player != NULL) rename_player(trimmed.UTF8String);
    return 0;
}

// LocalBattleRuntime.useCurrentDeckForAllAi:185-204. The native click delivers
// the captured engine document; the UI-thread half saves every catalog model
// and reports the original Toast text through the host event queue.
int FLHostUseCurrentDeckForAllAI(const char *deck) {
    if (deck == NULL) return -1;
    NSString *text = [NSString stringWithUTF8String:deck];
    NSString *appDir = [[FLHostBattleWorker shared] appDirectory];
    dispatch_async(dispatch_get_main_queue(), ^{
        NSString *message = nil;
        (void)FLHostSaveDeckForAll(appDir, text, &message);
        [[FLHostBattleWorker shared] pushHostNotice:message];
    });
    return 0;
}

// AiDeckSettings.updatePlayerDeck:17: the in-memory player deck the AI deck
// editor dialog reads. Persisted AI copies are written by saveForAll above.
int FLHostUpdatePlayerDeck(const char *deck) {
    if (deck == NULL) return -1;
    static NSLock *lock;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ lock = [[NSLock alloc] init]; });
    static NSString *playerDeck;
    [lock lock];
    playerDeck = [NSString stringWithUTF8String:deck];
    [lock unlock];
    return 0;
}

int FLHostSessionAttach(FLPlatformRuntime *runtime) {
    return FLHostAttachLocalSessionObserver(runtime);
}

// Match Activity resume/pause at the active/inactive transitions, including
// interruptions which never enter the background. The notification names are the
// UIKit constants' string values, so no UIKit link is needed; the block reads
// the latest host-created runtime. Registration happens once; the runtime
// pointer is refreshed on every host creation.
static __weak FLPlatformRuntime *g_host_session_runtime;

int FLHostSessionInstallLifecycleRelay(FLPlatformRuntime *runtime) {
    if (runtime == nil) return -1;
    g_host_session_runtime = runtime;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSNotificationCenter *center = [NSNotificationCenter defaultCenter];
        [center addObserverForName:@"UIApplicationDidBecomeActiveNotification"
                            object:nil
                             queue:[NSOperationQueue mainQueue]
                         usingBlock:^(__unused NSNotification *note) {
            FLPlatformRuntime *current = g_host_session_runtime;
            if (current != nil) {
                if (getenv("CRPROBE_HOST_SESSION_TRACE") != NULL) {
                    fprintf(stderr, "[flai-host] SESSION_PROTOCOL setForeground=1 source=DidBecomeActive\n");
                    fflush(stderr);
                }
                [current setForeground:YES];
                if (getenv("CRPROBE_HOST_SESSION_TRACE") != NULL) {
                    const char *status = FLHostSessionStatus(current);
                    fprintf(stderr, "[flai-host] SESSION_STATUS after=foreground:%s\n", status ?: "null");
                    fflush(stderr);
                }
            }
        }];
        [center addObserverForName:@"UIApplicationWillResignActiveNotification"
                            object:nil
                             queue:[NSOperationQueue mainQueue]
                         usingBlock:^(__unused NSNotification *note) {
            FLPlatformRuntime *current = g_host_session_runtime;
            if (current != nil) {
                if (getenv("CRPROBE_HOST_SESSION_TRACE") != NULL) {
                    fprintf(stderr, "[flai-host] SESSION_PROTOCOL setForeground=0 source=WillResignActive\n");
                    fflush(stderr);
                }
                [current setForeground:NO];
                if (getenv("CRPROBE_HOST_SESSION_TRACE") != NULL) {
                    const char *status = FLHostSessionStatus(current);
                    fprintf(stderr, "[flai-host] SESSION_STATUS after=background:%s\n", status ?: "null");
                    fflush(stderr);
                }
                if (getenv("CRPROBE_HOST_SESSION_TRACE") != NULL) {
                    const char *probe = FLHostSessionProbeStatus();
                    fprintf(stderr, "[flai-host] SESSION_BOOT_STATE after=background:%s\n", probe ?: "null");
                    fflush(stderr);
                }
            }
        }];
        [center addObserverForName:@"UIApplicationWillTerminateNotification"
                            object:nil
                             queue:[NSOperationQueue mainQueue]
                         usingBlock:^(__unused NSNotification *note) {
            FLPlatformRuntime *current = g_host_session_runtime;
            if (current == nil) return;
            const int rc = FLHostSessionAbortCurrent(current);
            if (getenv("CRPROBE_HOST_SESSION_TRACE") != NULL) {
                fprintf(stderr, "[flai-host] SESSION_PROTOCOL teardown abort pid=%d rc=%d source=WillTerminate\n",
                        (int)getpid(), rc);
                const char *status = FLHostSessionStatus(current);
                fprintf(stderr, "[flai-host] SESSION_STATUS after=teardown:%s\n", status ?: "null");
                const char *probe = FLHostSessionProbeStatus();
                fprintf(stderr, "[flai-host] SESSION_BOOT_STATE after=teardown:%s\n", probe ?: "null");
                fflush(stderr);
            }
        }];
    });
    return 0;
}

// ---- step 1: register the builtin modules (call BEFORE Py_Initialize) -------

int FLHostRegisterBuiltinModules(void) {
    if (PyImport_AppendInittab("_flort", PyInit__flort) < 0) return -1;
    if (PyImport_AppendInittab("_flai_runtime", PyInit__flai_runtime) < 0) return -1;
    return 0;
}

// ---- step 2: ORT session load -----------------------------------------------

int FLHostLoadOrt(const char *modelPath, const char *schemaJSON, const char *bindingJSON) {
    if (modelPath == NULL || schemaJSON == NULL || bindingJSON == NULL) return -1;
    PyObject *module = PyImport_ImportModule("_flort");
    if (module == NULL) { PyErr_Print(); return -1; }
    PyObject *result = PyObject_CallMethod(module, "load", "sss", modelPath, schemaJSON, bindingJSON);
    Py_DECREF(module);
    if (result == NULL) { PyErr_Print(); return -1; }
    Py_DECREF(result);
    return 0;
}

// ---- step 3: injected runtime / log -----------------------------------------

static PyObject *FLHostConstruct(const char *moduleName, const char *typeName, PyObject *kwargs) {
    PyObject *module = PyImport_ImportModule(moduleName);
    if (module == NULL) { PyErr_Print(); return NULL; }
    PyObject *type = PyObject_GetAttrString(module, typeName);
    Py_DECREF(module);
    if (type == NULL) { PyErr_Print(); return NULL; }
    PyObject *args = PyTuple_New(0);
    PyObject *object = PyObject_Call(type, args, kwargs);
    Py_DECREF(type);
    Py_DECREF(args);
    if (object == NULL) PyErr_Print();
    return object;
}

PyObject *FLHostCreateRuntime(const char *bindingJSON, int useControlProtocol, unsigned short port) {
    PyObject *kwargs = PyDict_New();
    if (kwargs == NULL) return NULL;
    if (bindingJSON != NULL) {
        PyObject *value = PyUnicode_FromString(bindingJSON);
        PyDict_SetItemString(kwargs, "binding_json", value);
        Py_DECREF(value);
    }
    if (useControlProtocol) {
        PyDict_SetItemString(kwargs, "control_protocol", Py_True);
        PyObject *value = PyLong_FromLong((long)port);
        PyDict_SetItemString(kwargs, "control_port", value);
        Py_DECREF(value);
    }
    PyObject *runtime = FLHostConstruct("_flai_runtime", "PlatformRuntime", kwargs);
    Py_DECREF(kwargs);
    // CU-000260: every host-created runtime registers the host's
    // FLLocalSessionObserver before the frame loop starts, through the
    // existing attach member (no second callback registry).
    if (runtime != NULL) {
        FLPlatformRuntime *platform = FLRuntimePlatformObject(runtime);
        if (platform != nil) {
            (void)FLHostAttachLocalSessionObserver(platform);
            // nativeSetForeground is driven by the real app lifecycle, not by a
            // synthetic carrier: the host forwards UIKit resume/pause-equivalent
            // active/inactive transitions to the existing session member.
            (void)FLHostSessionInstallLifecycleRelay(platform);
        }
    }
    return runtime;
}

PyObject *FLHostCreateLog(void) {
    return FLHostConstruct("_flai_runtime", "Log", NULL);
}

// ---- step 4: run one device match -------------------------------------------

// Returns a malloc'd JSON string (caller frees) or NULL on failure.
//
// The opt-in harness entry runs the same begin/run/abort sequence as the
// production battle worker (java:104-123): acquire the published policy lease,
// begin the recurrent state on that lease, run, then abort the same generation.
// Without a lease no step is accepted (infer's GameOrtBootstrap.isCurrent gate).
char *FLHostRunDeviceMatch(long long generation, const char *schemaJSON, const char *matchJSON,
                           PyObject *runtime, PyObject *log) {
    FLPlatformRuntime *platform = FLRuntimePlatformObject(runtime);
    PyObject *flort = PyImport_ImportModule("_flort");
    if (flort == NULL) { PyErr_Print(); return NULL; }
    PyObject *lease = PyObject_CallMethod(flort, "acquire", NULL);
    PyObject *abi = lease != NULL ? PyObject_CallMethod(flort, "lease_abi", "O", lease) : NULL;
    Py_DECREF(flort);
    const char *binding = NULL, *policyId = NULL;
    if (abi == NULL || !PyArg_ParseTuple(abi, "ssz", &schemaJSON, &binding, &policyId) ||
        ![platform beginBattleForGeneration:generation lease:(void *)lease
                               bindingJSON:[NSString stringWithUTF8String:binding]]) {
        Py_XDECREF(abi);
        Py_XDECREF(lease);
        if (PyErr_Occurred()) PyErr_Print();
        return NULL;
    }

    char *text = NULL;
    PyObject *module = PyImport_ImportModule("mobile_fair_app");
    PyObject *function = module != NULL ? PyObject_GetAttrString(module, "run_device_match") : NULL;
    Py_XDECREF(module);
    PyObject *args = NULL;
    PyObject *kwargs = NULL;
    PyObject *result = NULL;
    if (function != NULL) {
        args = Py_BuildValue("(Lss)", generation, schemaJSON, matchJSON);
        kwargs = Py_BuildValue("{s:z}", "policy_id", policyId);
        if (args != NULL && kwargs != NULL) {
            PyDict_SetItemString(kwargs, "runtime", runtime);
            PyDict_SetItemString(kwargs, "log", log);
            result = PyObject_Call(function, args, kwargs);
        }
    }
    if (result == NULL) {
        if (PyErr_Occurred()) PyErr_Print();
    } else {
        const char *utf8 = PyUnicode_AsUTF8(result);
        if (utf8 != NULL) text = strdup(utf8);
    }
    Py_XDECREF(result);
    Py_XDECREF(kwargs);
    Py_XDECREF(args);
    Py_XDECREF(function);
    // java:121 finally: only this generation's abort clears the recurrent state
    // and releases the lease it was begun with.
    [platform abortBattleForGeneration:generation];
    Py_DECREF(abi);
    Py_DECREF(lease);
    return text;
}

// ---- one-shot convenience (host that owns the whole lifecycle) --------------

// Registers the builtins, initialises Python, loads ORT when `modelPath` is set,
// builds runtime/log and runs one match.  Returns a malloc'd result or NULL.
// NOTE: the caller must not have called Py_Initialize yet (AppendInittab is
// only honoured before initialisation).
char *FLHostBootstrapAndRunDeviceMatch(long long generation, const char *schemaJSON, const char *matchJSON,
                                       const char *bindingJSON, const char *modelPath,
                                       int useControlProtocol, unsigned short port) {
    if (FLHostRegisterBuiltinModules() != 0) return NULL;
    Py_Initialize();
    if (modelPath != NULL) {
        (void)FLHostLoadOrt(modelPath, schemaJSON, bindingJSON);
    }
    PyObject *runtime = FLHostCreateRuntime(bindingJSON, useControlProtocol, port);
    PyObject *log = FLHostCreateLog();
    char *result = NULL;
    if (runtime != NULL && log != NULL) {
        result = FLHostRunDeviceMatch(generation, schemaJSON, matchJSON, runtime, log);
    }
    Py_XDECREF(runtime);
    Py_XDECREF(log);
    Py_Finalize();
    return result;
}

// One serial worker owns all Python objects for a viewing.
void *FLHostOpenReview(const char *path, const char *digest) {
    if (!Py_IsInitialized()) return NULL;
    PyGILState_STATE gil = PyGILState_Ensure();
    NSString *assets = [NSBundle.mainBundle.resourcePath stringByAppendingPathComponent:@"firstlight"];
    PyObject *module = PyImport_ImportModule("replay_review");
    PyObject *backend = module ? PyObject_CallMethod(module, "ReviewBackend", "ssss",
        path, assets.fileSystemRepresentation, digest, FLHostPinnedModelSHA256("everlight")) : NULL;
    Py_XDECREF(module);
    if (PyErr_Occurred()) PyErr_PrintEx(0);
    PyGILState_Release(gil);
    return backend;
}

char *FLHostReviewCall(void *backend, const char *operation, const char *payload) {
    PyGILState_STATE gil = PyGILState_Ensure();
    PyObject *result = PyObject_CallMethod((PyObject *)backend, "call", "ss", operation, payload);
    const char *utf8 = result ? PyUnicode_AsUTF8(result) : NULL;
    char *text = utf8 ? strdup(utf8) : NULL;
    Py_XDECREF(result);
    if (PyErr_Occurred()) PyErr_PrintEx(0);
    PyGILState_Release(gil);
    return text;
}

void FLHostCloseReview(void *backend) {
    PyGILState_STATE gil = PyGILState_Ensure();
    PyObject *closed = PyObject_CallMethod((PyObject *)backend, "close", NULL);
    Py_XDECREF(closed);
    if (PyErr_Occurred()) PyErr_PrintEx(0);
    Py_DECREF((PyObject *)backend);
    PyGILState_Release(gil);
}
