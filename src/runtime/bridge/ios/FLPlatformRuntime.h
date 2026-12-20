// FLPlatformRuntime.h — ObjC side of the mobile_fair platform-runtime contract.
//
// Implements, member for member, the two objects the pure-Python body


//
//   runtime.nextFrame(generation, tick)                        -> str | None
//   runtime.queueAction(generation, observed_tick, due_tick,
//                       hand_index, card_global_id, x, y,
//                       is_ability, object_index, secondary_index) -> str
//   runtime.infer(generation, tick, inputs)                    -> str
//   runtime.recordNativePlay(generation, owner, tick,
//                            card_global_id)                    -> None
//   log.i(tag, msg)                                            -> None
//
// Layering (G7 skeleton + real-runner wiring):
//   * the *native runner* half (nextFrame / queueAction / recordNativePlay) is an
//     `FLNativeRunner`. `FLProbeNativeRunner.nextFrame` waits on the in-process
//     native LocalSession queue through a build-time C export (worker only).
//     Actions retain `deploy-card` / `activate-ability` through FLProbeTransport;
//     frame requests never use observe-atomic, pump the scene or step the engine.
//     `FLNativeRunnerStub` remains the fail-closed fallback when no transport is
//     attached -- it never fabricates engine data.
//   * the *ORT* half (infer) is owned by `FLPlatformRuntime` and calls the
//     `_flort` builtin (the ORT session carrier exported by `libflai_ios.dylib`),
//     appending the three runtime-owned recurrent inputs (hidden / cell /
//     episode_start) exactly as `loop_driver.py:297-299` does.
//
// Fail-closed throughout: an unavailable transport, a non-JSON response, or an
// `ok:false` engine receipt is surfaced as `nextFrame -> nil` / a
// `{"ok":false,...}` receipt -- never a fabricated decision, frame or action.

#import <Foundation/Foundation.h>
#include <stddef.h>


NS_ASSUME_NONNULL_BEGIN

/// local_app_jni.inc:1-6 nativeAttach. Android caches the jclass and resolves
/// the three static method IDs of the client's `LocalBattleRuntime`; iOS has no
/// JVM, so the host implements the same three sinks. Each method is @optional
/// and an absent sink is a no-op -- no event is fabricated.
@protocol FLLocalSessionObserver <NSObject>
@optional
- (void)localSessionPrepareMatch:(int64_t)request
                            aiId:(NSString *)aiId
                          deckJSON:(NSString *)deckJSON;
- (void)localSessionBattleCreated:(int64_t)generation;
- (void)localSessionShowResult:(int64_t)generation code:(int)code;
@end


/// The platform "native runner" behind the runtime's frame/action/telemetry
/// members. Frames come from the native game-thread queue; actions retain the

@protocol FLNativeRunner <NSObject>

/// Atomic snapshot for an absolute tick: JSON text that parses to
/// `{"ordinary": <observation>, "rich": <telemetry>}`, or nil when the frame is
/// unavailable (caller raises RuntimeError, per interface §2.1). Worker only:
/// original 8-second foreground timeout / background retry; abort, owner change
/// and terminal delivery preserve the native generation/tick contract. UI/native
/// game-thread or EngineExecGuard callers are refused, never blocked.
- (nullable NSString *)nextFrameGeneration:(int64_t)generation tick:(int64_t)tick;

/// Enqueue one owner-1 native command; JSON receipt text with at least
/// `{"ok": bool, ...}` (interface §2.2).  nil is treated as a transport failure.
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
                              secondaryIndex:(int64_t)secondaryIndex;

/// Record one observed native play (telemetry/de-dup only; idempotent,
/// interface §2.4).
- (void)recordNativePlayGeneration:(int64_t)generation
                             owner:(int64_t)owner
                              tick:(int64_t)tick
                      cardGlobalId:(int64_t)cardGlobalId;

/// nativeAttach (local_app_jni.inc:1-6): registers the three local-session
/// callbacks. Android resolves JVM method IDs once; iOS stores the observer.
/// nil detaches. Registration is idempotent and the latest observer wins.
- (void)attachLocalSessionObserver:(nullable id<FLLocalSessionObserver>)observer;

/// nativeBootReady (local_app_jni.inc:7-13): stores the boot fixture and
/// latches boot-ready. Android returns void; this member returns void too.
- (void)setLocalSessionBootReady:(NSString *)fixture;

/// nativeSubmitMatch (local_app_jni.inc:14-19): retains the fixture only when
/// `request` equals the request the scene pump handed to prepareMatch; a stale
/// request is dropped exactly as Android drops it. Void, like the JNI entry.
- (void)submitLocalSessionMatch:(uint64_t)request fixture:(NSString *)fixture;

/// nativeRenamePlayer (local_app_jni.inc:20-28): stores a non-empty name of at
/// most 128 bytes as the pending rename; anything else is ignored. Void.
- (void)requestLocalSessionRename:(NSString *)name;

/// nativeReturnHome (local_app_jni.inc:64-66): requests the Home teardown the
/// scene pump performs at the next frame boundary. Void, like the JNI entry.
- (void)requestLocalSessionReturnHome;

/// nativeAbort (local_app_jni.inc:67-70): stops the session only when the
/// generation is still current. Void, like the JNI entry.
- (void)abortLocalSessionForGeneration:(uint64_t)generation;

/// nativeSetForeground (local_app_jni.inc:71-75).  Records the foreground flag
/// through the runner's existing session body.  Android returns void; this
/// member returns void too. Updating it notifies the native frame waiter.
- (void)setForeground:(BOOL)foreground;

/// Read-only projection of the authoritative probe LocalSession: ok,
/// foreground, running, generation, terminalTick, frames, commands, bootReady,
/// homeRequested, resultShown and existing scene/fixture diagnostics. The former
/// C20-B stepper frame receipts are retired with the duplicate frame queue;
/// publication/consumption no longer occurs at the consumer's sampling call.
/// Frame/action wire values are unchanged. Missing native export returns nil.
- (nullable NSString *)sessionStatus;

@end

/// Fail-closed native runner used when no game engine is attached.
///
/// Defaults: `nextFrame` -> nil (stream ended), `queueAction` -> `{"ok":false}`,
/// `recordNativePlay` -> no-op.  `fixtureEnabled` swaps in structural fixture
/// answers for wiring/compile tests only; it is NEVER engine data.
@interface FLNativeRunnerStub : NSObject <FLNativeRunner>

@property(nonatomic, assign) BOOL fixtureEnabled;
/// Snapshot text returned by `nextFrame` while `fixtureEnabled` is YES.
@property(nonatomic, copy, nullable) NSString *fixtureSnapshotJSON;

- (instancetype)init;

@end

/// C signature of the probe's single engine dispatch point

/// `command` is the verb plus its text arguments; a complete JSON object is
/// written into `response` and YES is returned on success.  The platform never
/// calls a missing / null dispatcher.
typedef BOOL (*FLProbeDispatchFunction)(const char *command, char *response, size_t responseSize);

/// Transport behind `FLProbeNativeRunner`: one verb command -> one JSON line.
/// `nil` is a transport failure (connection refused, no engine attached, ...).
@protocol FLProbeTransport <NSObject>

- (nullable NSString *)dispatchCommand:(NSString *)command;

@end

/// In-process transport: the host links the probe (or exports the entry) and
/// passes `crprobe::engine_dispatch`.  A null function fails closed.
@interface FLInProcessProbeTransport : NSObject <FLProbeTransport>

- (instancetype)initWithDispatchFunction:(nullable FLProbeDispatchFunction)function;

/// Binds `crprobe::engine_dispatch` from the loaded image
/// (`dlsym(RTLD_DEFAULT, "_ZN7crprobe15engine_dispatchEPKcPcm")`).  Returns nil
/// when the symbol is absent (the probe currently keeps it local, so this is
/// nil until the probe exports it -- see the G7 plan's remaining-verification
/// list).  nil is not an error: the caller then fails closed.
+ (nullable instancetype)transportWithLoadedEngineDispatch;

@end

/// Callable transport: a block that answers a verb command with a JSON line.
/// Used by the CPython binding to forward to a host-provided dispatcher and by
/// the host smoke test; a nil block fails closed.
@interface FLCallableProbeTransport : NSObject <FLProbeTransport>

- (instancetype)initWithBlock:(nullable NSString *(^)(NSString *command))block;

@end

/// cr-native-control.v1 transport: one newline-terminated command per connection
/// to the probe control server (default `127.0.0.1:26789`, cr_native_env.py:34),
/// reading one newline-terminated JSON response (bounded at 16 MiB,
/// cr_native_env.py:56).  Every socket error fails closed (nil).
@interface FLControlProtocolTransport : NSObject <FLProbeTransport>

- (instancetype)initWithHost:(NSString *)host
                         port:(uint16_t)port
                      timeout:(NSTimeInterval)timeout;

+ (instancetype)defaultTransport;

@end

/// The real native runner: a thin wrapper that maps the contract members to the
/// probe verb surface and returns the engine's own JSON answers verbatim.
///
///   nextFrame        -> "observe-atomic"                (interface §2.1)
///   queueAction hand -> "deploy-card --slot= --owner= --px= --py= --age="  (§2.2)
///   queueAction abil -> "activate-ability OWNER OBJECT SECONDARY DELAY"     (§2.2)
///   recordNativePlay -> local idempotent telemetry (no engine call)         (§2.4)
///
/// Hand vs. deck slot: the contract carries a hand index, but the engine's ct=86
/// selection builder resolves a battle-deck slot; the two coincide only while the
/// hand is unmoved, which is a remaining verification item (see the G7 plan).
@interface FLProbeNativeRunner : NSObject <FLNativeRunner>

- (instancetype)initWithTransport:(id<FLProbeTransport>)transport;

@property(nonatomic, readonly) id<FLProbeTransport> transport;

@end

/// Platform runtime: the injected `runtime` object.
///
/// `infer` owns the ORT session access (through the `_flort` builtin) and the
/// per-generation recurrent state (`hidden`, `cell`, `episode_start`).  The
/// decision JSON it returns carries the six integer tensors `MobileFair.decode`
/// consumes; `next_hidden` / `next_cell` are retained as state, not returned.
@interface FLPlatformRuntime : NSObject

/// `bindingJSON` is `abi/binding_fullshape_uint8.json` (output name/dtype/shape
/// order).  nil selects the built-in 8-output table that matches the on-disk ABI.
- (instancetype)initWithNativeRunner:(id<FLNativeRunner>)runner
                         bindingJSON:(nullable NSString *)bindingJSON;

#pragma mark platform-runtime-interface.md members

- (nullable NSString *)nextFrameGeneration:(int64_t)generation tick:(int64_t)tick;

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
                              secondaryIndex:(int64_t)secondaryIndex;

/// Recurrent state owner for one battle generation (Android
/// LocalBattleRuntime.onNativeBattleCreated + RecurrentPolicySession.beginBattle,
/// LocalBattleRuntime.java:104-111 / RecurrentPolicySession.java:44-105):
/// retains the battle's policy lease, invalidates older steps immediately,
/// resets hidden/cell and episode_start, and makes the first accepted decision
/// tick 90. The caller runs it before `run_device_match`; Android's reset task
/// must complete before the first step, which this synchronous member
/// preserves. `lease` is the opaque `_flort` lease acquired for this battle
/// (borrowed: the recurrent owner retains its own reference, and the matching
/// abortBattleForGeneration releases it under the GIL).
- (void)beginBattleForGeneration:(int64_t)generation lease:(void *_Nullable)lease;
- (BOOL)beginBattleForGeneration:(int64_t)generation
                         lease:(void *_Nullable)lease
                   bindingJSON:(nullable NSString *)bindingJSON;

/// Android RecurrentPolicySession.abortBattle (RecurrentPolicySession.java:206-217):
/// only the generation that is still current is aborted; a superseded task
/// never clears the newer generation's state. After the abort the recurrent
/// state is not usable until the next beginBattle.
- (void)abortBattleForGeneration:(int64_t)generation;

/// Runs the 92-input / 8-output ONNX graph through `_flort`: `inputs` are the 89
/// ordered decision tensors (`mobile_fair_app.ordered_inputs`); the runtime
/// appends hidden / cell / episode_start, runs, updates recurrent state, and
/// returns the six-key decision dict as JSON.  nil + `error` on failure.
///
/// Carries the RecurrentPolicySession step contract (java:107-227): a step is
/// accepted only for the active battle generation and only at the expected tick
/// (90, 95, 100, ... with no skipped step); a decision computed for an epoch
/// that a begin/abort already invalidated is refused instead of committed.
///
/// Every step runs against the lease this battle began with, exactly as
/// LocalBattleRuntime.infer (java:125-139) checks GameOrtBootstrap.isCurrent:
/// `_flort.run` receives that lease and re-validates it (policy identity and
/// model generation) per step, so a policy switched mid-battle refuses the step
/// instead of silently continuing on the newly published model. A step with no
/// battle lease is refused for the same reason.
- (nullable NSString *)inferGeneration:(int64_t)generation
                                  tick:(int64_t)tick
                                inputs:(NSArray<NSData *> *)inputs
                                 error:(NSError *_Nullable *_Nullable)error;

- (void)recordNativePlayGeneration:(int64_t)generation
                             owner:(int64_t)owner
                              tick:(int64_t)tick
                      cardGlobalId:(int64_t)cardGlobalId;

/// nativeAttach forwarded to the native runner (see
/// `FLNativeRunner.attachLocalSessionObserver:`).
- (void)attachLocalSessionObserver:(nullable id<FLLocalSessionObserver>)observer;

/// nativeBootReady forwarded to the native runner.
- (void)setLocalSessionBootReady:(NSString *)fixture;

/// nativeSubmitMatch forwarded to the native runner.
- (void)submitLocalSessionMatch:(uint64_t)request fixture:(NSString *)fixture;

/// nativeRenamePlayer forwarded to the native runner.
- (void)requestLocalSessionRename:(NSString *)name;

/// nativeReturnHome forwarded to the native runner.
- (void)requestLocalSessionReturnHome;

/// nativeAbort forwarded to the native runner.
- (void)abortLocalSessionForGeneration:(uint64_t)generation;

/// nativeSetForeground forwarded to the native runner (see
/// `FLNativeRunner.setForeground:`).
- (void)setForeground:(BOOL)foreground;

/// Local-session state projected by the native runner; nil when the runner
/// owns no session (see `FLNativeRunner.sessionStatus`).
- (nullable NSString *)sessionStatus;

@end

/// Platform log: the injected `log` object (interface §3).  `i` maps to

/// changes control flow.
@interface FLPlatformLog : NSObject

- (void)i:(NSString *)tag message:(NSString *)message;

@end

/// Error domain used by the ObjC layer (surfaced to Python as RuntimeError).
extern NSString *const FLPlatformRuntimeErrorDomain;

NS_ASSUME_NONNULL_END
