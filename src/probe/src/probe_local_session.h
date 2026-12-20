#pragma once

// ============================================================================
// Local battle session runtime (iOS counterpart of the Android local-app lane).
//
// Android sources this module is the body for (all in
// FL-Royale/baseline/native_runner/probe):
//
//   local_runtime_bridge.inc:1-26   frame/command/session state (LocalFrame,
//                                   LocalCommand, g_local_* atomics)
//   local_runtime_bridge.inc:56-87  process_local_commands (mailbox drain,
//                                   generation/observed/due validation)
//   local_runtime_bridge.inc:89-145 local_runtime_before_step (capture cadence,
//                                   terminal handling, result callback)
//   local_app_jni.inc:1-75          the JNI entry points behind nextFrame /
//                                   queueAction / returnHome / abort /
//                                   setForeground plus the attach/boot/fixture
//                                   hand-off
//   local_app_scene.inc:154-246     process_local_scene_requests (per-frame
//                                   home/rename/publish/ready/fixture pump)
//   local_event_delta.inc:1-26      per-consumer ring cursor
//
// What is preserved exactly:
//   * mailbox cap 4, `{"ok":false,"error":"inactive battle"}` on an inactive
//     generation, `terminalCanceled` receipt with the terminal tick;
//   * observed/due validation window (observed <= tick, tick-observed <= 40,
//     due <= tick+40) and due = max(requested due, tick+1);
//   * frame backlog cap 32, terminal-frame retention, the `tick == 0` skip and
//     the first-capture reset of the event delta, the tick%5 cadence, and the
//     `tick == 0 && frame.tick == 5` initial-frame exemption;
//   * boot-ready gating of the offline indicator and of the reload guard;
//   * the scene pump order (home -> rename -> 30-frame publish -> ready ->
//     fixture) and the generation/terminal/frame reset that starts a battle.
//
// What is platform-adapted (and why):
//   * The nonblocking frame API remains available for probe-owned stepping.
//     session_wait_next_frame preserves the original nextFrame condition wait
//     for an AI/control worker while the native game thread produces frames.
//     It must not run on the native game/UI thread or while holding an engine
//     lock needed by that producer.
//   * queueAction uses that same condition object: the submitter enqueues, then
//     blocks (releasing the session lock) until the engine thread's
//     process_local_commands body completes its receipt (local_app_jni.inc:55-62).
//     Both waiters share one generation/foreground authority and neither
//     consumes the other's payload.
//   * Android reads engine objects directly. This module never touches an
//     engine object: it owns only the local session state. The engine half of
//     each row lives in probe_local_engine_hooks.h and the bridge anchor table.
//
// No JNI, no /data/data path, no engine symbol: the iOS dylib is scanned for
// those (src/probe/check.sh step 10) and must stay clean.
// ============================================================================

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace crprobe {
namespace localstate {

// ---- limits (local_runtime_bridge.inc:3-26, :56-87, :120-124) --------------
constexpr std::size_t kLocalMaxFrames = 32;      // g_local_frames.size()>=32
constexpr std::size_t kLocalMaxCommands = 4;     // g_local_commands.size()>=4
constexpr int kLocalCaptureIntervalTicks = 5;    // tick%5!=0
constexpr int kLocalInitialFrameTick = 5;        // nextFrame: tick==0 && frame.tick==5
constexpr int kLocalMaxObservedAge = 40;         // tick-observed<=40
constexpr int kLocalMaxDueAhead = 40;            // due<=tick+40
constexpr int kLocalTerminalTickNone = -1;       // g_local_terminal_tick{-1}
constexpr unsigned kLocalPublishFrames = 30;     // local_app_scene.inc:187

// ---- frames ---------------------------------------------------------------

struct LocalFrame {
  int tick = -1;
  bool terminal = false;
  std::string json;
};

// local_app_jni.inc:29-41. Every early return of the Android method has its
// own status so a caller can tell "no frame yet" from "wrong generation".
enum class FrameStatus {
  delivered,           // returns the frame JSON (Android: NewStringUTF(frame.json))
  empty,               // g_local_frames.empty() -> nullptr
  inactive,            // !g_local_running -> nullptr
  generation_changed,  // g_local_generation != generation -> nullptr
  tick_mismatch,       // tick!=wanted and not terminal and not initial -> nullptr + LOGE
  backgrounded,        // !g_local_foreground while empty: Android's wait keeps sleeping

};

struct FrameDelivery {
  FrameStatus status = FrameStatus::empty;
  int tick = -1;
  bool terminal = false;
  bool initial = false;
  std::string json;
  const char *detail = "";
};

// ---- commands (local_runtime_bridge.inc:4-10, :56-87) ---------------------

struct LocalAction {
  std::uint64_t generation = 0;
  int observed = -1;
  int due = -1;
  int execute_after = 0;
  int hand = -1;
  int expected_card = 0;
  int x = 0;
  int y = 0;
  bool ability = false;
  int object_index = 0;
  int secondary_index = 0;
  bool complete = false;
  // local_runtime_bridge.inc:8: the submitter sets this under the session lock
  // on timeout; the engine thread reads it outside the lock at dequeue.
  std::atomic<bool> cancelled{false};
  std::string result;
  std::uint64_t sequence = 0;
};

struct ActionReceipt {
  bool accepted = false;
  bool terminalCanceled = false;
  int executeTick = -1;
  std::string json;              // exactly the string Android hands back
  const char *detail = "";
};

// ---- scene pump (local_app_scene.inc:154-246) -----------------------------

struct ScenePumpResult {
  // 155-170: consume the home request, tear the session down, re-enter Home.
  bool home = false;
  std::string home_fixture;      // boot fixture handed to start_cold_home_scene
  // 172-184: pending rename applied to the client profile.
  bool rename = false;
  std::string rename_to;
  // 185-202: every 30th frame, publish the deck when it changed.
  bool publish = false;
  std::string publish_deck;
  // 203-218: ready request -> prepareMatch, or showResult(-3) without a deck.
  bool prepare_match = false;
  bool show_result = false;
  int result_code = 0;
  std::uint64_t request = 0;
  std::string ai_id;
  std::string deck_json;
  // 219-245: validated fixture -> start_cold_player_scene.
  bool start_battle = false;
  std::string fixture;
  int location = 0;
  // :229-235: the generation the battle is being started under.
  std::uint64_t generation = 0;
  // :244: start failed -> g_local_home_requested = true.
  bool home_fallback = false;
};

// ---- attach callbacks (local_app_jni.inc:1-6) ------------------------------

// Android nativeAttach caches the jclass and resolves the three static method
// IDs the local lane calls back into. iOS has no JVM: the host installs the
// same three sinks once. A null sink is a no-op; no event is ever fabricated.
struct LocalSessionCallbacks {
  void *context = nullptr;
  // prepareMatch(request, ai_id, deck_json) — local_app_scene.inc:214.
  void (*prepare_match)(void *context, std::uint64_t request, const char *ai_id,
                        const char *deck_json) = nullptr;
  // onNativeBattleCreated(generation) — local_app_scene.inc:243.
  void (*battle_created)(void *context, std::uint64_t generation) = nullptr;
  // showResult(generation, code) — local_app_scene.inc:208 and
  // local_runtime_bridge.inc:141-143.
  void (*show_result)(void *context, std::uint64_t generation, int result_code) = nullptr;
};

// The nativeAttach equivalent: the latest registration wins and is idempotent.
bool session_attach_callbacks(const LocalSessionCallbacks &callbacks);
bool session_callbacks_attached();
void session_detach_callbacks();

// ---- lifecycle ------------------------------------------------------------

std::uint64_t session_generation();
void session_set_generation(std::uint64_t generation);
std::uint64_t session_begin_generation();          // local_app_scene.inc:229-235

bool session_running();
void session_set_running(bool running);            // local_app_jni.inc:69,240

bool session_boot_ready();                         // local_app_jni.inc:7-13
void session_set_boot_ready(bool ready);

bool session_foreground();                         // local_app_jni.inc:71-75
void session_set_foreground(bool foreground);

bool session_abort(std::uint64_t generation, bool preserve_native_result = false);  // local_app_jni.inc:67-70

bool session_request_home();                       // local_app_jni.inc:64-66
bool session_consume_home_request();               // local_app_scene.inc:155

int session_terminal_tick();
bool session_result_shown();
void session_mark_result_shown(bool shown);

// ---- boot fixture / match submission -------------------------------------

bool session_set_boot_fixture(const std::string &fixture);  // local_app_jni.inc:7-13
std::string session_take_boot_fixture();
// cold_clone_adapter.inc:206-233 copies g_local_boot_fixture for the one-shot
// product Home boot; the fixture stays live for later Home rebuilds.
std::string session_boot_fixture();
std::uint64_t session_expected_request();
// E20: release the previous battle's presentation hold because a new match was
// accepted. Called by the submission handoffs (session_submit_match and the
// `local-scene-requests fixture` control verb) after their validation and
// before the fixture is published to the frame pump; a suppressed gate parks
// the frame thread, so the frame side can never be the release edge.
void session_release_present_hold();
// local_app_jni.inc:14-19: the fixture is retained only for the request the
// scene pump handed to prepareMatch.
bool session_submit_match(std::uint64_t request, const std::string &fixture);
std::string session_take_pending_fixture(std::uint64_t *request);

// ---- frames ---------------------------------------------------------------

// local_runtime_bridge.inc:89-145. Returns true when this tick must be
// captured; `first_capture` is true when the event delta has to be reset.
bool session_should_capture(int tick, bool terminal, bool *first_capture);
// Records the captured frame, applies the backlog/terminal rules and returns
// the terminal tick when this frame finalised the battle, else -1.
// `result_code` is engine-side terminal payload (world_result_raw); it is
// forwarded to the showResult sink exactly where local_runtime_bridge.inc:142
// passes result.world_result_raw.
struct LocalEventDelta;
// Native step ownership is installed only by the verified committed-owner arm.
// A new manager/generation (battle start) or a stopped session resets the
// local queues exactly where the reference battle start does; a same-battle
// epoch/world re-bind (snapshot restore, scene re-supply of the same
// generation) moves only the identity and the claim revision, keeping
// frames/commands and leaving a blocked nextFrame consumer asleep.
std::uint64_t session_bind_native_owner(std::uint64_t manager, std::uint64_t world,
                               std::uint64_t generation, std::uint32_t epoch);
// The owner epoch ended but the local session continues (snapshot restore begin,
// Home release). Fences in-flight captures so a pre-transition encode cannot
// commit after the identity moved; queued frames/commands are untouched and
// the consumer stream keeps waiting (this is a claim fence, not a stream end).
void session_fence_native_capture();
void session_end_native_owner();
std::uint64_t session_claim_native_capture(std::uint64_t manager, std::uint64_t world,
    std::uint64_t generation, std::uint32_t epoch, int tick, bool terminal, LocalEventDelta *delta,
    std::uint64_t expected_revision = 0);
// A nonzero revision commits only to the same still-running native owner. Delta
// and frame publication are atomic; an in-flight old encoder cannot poison reset.
struct TerminalCommit {
  void (*publish)(const void *) = nullptr;
  const void *context = nullptr;
};
int session_capture_frame(int tick, bool terminal, const std::string &json, int result_code = 0,
                          std::uint64_t revision = 0, const LocalEventDelta *delta = nullptr,
                          TerminalCommit commit = {});
// local_app_jni.inc:29-41 without the condition_variable wait.
FrameDelivery session_next_frame(std::uint64_t generation, int wanted_tick);
// Original 8-second wait/retry semantics, worker thread only. Uses the same
// queue and delivery predicates and the consumer-stream identity; a new
// generation/manager, Home/stop, abort or teardown wakes it, while an epoch
// re-bind or a capture fence does not.
FrameDelivery session_wait_next_frame(std::uint64_t generation, int wanted_tick);
std::size_t session_frame_backlog();
void session_clear_frames();

// ---- commands -------------------------------------------------------------

// local_app_jni.inc:43-63. Enqueues under the session lock, then blocks on the
// same condition object as nextFrame until the engine-thread drain completes that
// shared request. The 2 s deadline and the background retry loop are the
// original's; a timeout marks the request cancelled and returns its receipt.
ActionReceipt session_submit_action(std::uint64_t generation, int observed, int due, int hand,
                                    int expected_card, int x, int y, bool ability,
                                    int object_index, int secondary_index, bool relative_to_queue = false);
// local_runtime_bridge.inc:56-58: swap the mailbox out. The dequeued requests stay
// owned together with their submitter, so a reset cannot drop an in-flight receipt.
std::vector<std::shared_ptr<LocalAction>> session_take_actions();
void session_complete_action(const std::shared_ptr<LocalAction> &request, const std::string &result,
                             int scheduled_tick = -1);
std::size_t session_pending_commands();
void session_clear_commands();
// g_local_native_manager: the manager the committed native owner bound.
std::uint64_t session_native_manager();
// The rest of the bound local owner (g_local_native_manager's object): the
// frame consumer reads the battle/world/identity through this binding, not
// through the telemetry/arm publication.
std::uint64_t session_native_world();
std::uint64_t session_native_epoch();
bool session_accepts_recorded_command(std::uintptr_t manager, std::uintptr_t world,
                                     std::uint64_t generation, std::uint32_t epoch);

// ---- event delta (local_event_delta.inc:1-26) ----------------------------

struct LocalEventCursor {
  std::uint64_t generation = 0;
  std::uint64_t epoch = 0;
  std::uint64_t next = 0;
};

struct LocalEventDelta {
  LocalEventCursor rings[4];
};

// Ring index bounds match the four observed rings (local_event_delta.inc:7).
constexpr int kLocalEventRings = 4;

std::uint64_t session_event_transmit_from(LocalEventDelta *delta, int ring, std::uint64_t generation,
                                          std::uint64_t epoch, std::uint64_t oldest, std::uint64_t next);

// local_event_delta.inc:20-26: the scope installs the delta for one capture.
struct LocalEventDeltaScope {
  explicit LocalEventDeltaScope(LocalEventDelta &value);
  ~LocalEventDeltaScope();
  LocalEventDeltaScope(const LocalEventDeltaScope &) = delete;
  LocalEventDeltaScope &operator=(const LocalEventDeltaScope &) = delete;

 private:
  LocalEventDelta *previous_;
};

LocalEventDelta *session_event_delta_capture();
LocalEventDelta session_event_delta();
void session_set_event_delta(const LocalEventDelta &delta);

// ---- scene pump -----------------------------------------------------------

// `deck_json` is the document current_deck_json() produced for the selected
// slot, or empty when it could not be serialised. `scene_bound` is the
// Android `g_local_deck_storage != nullptr` gate at local_app_scene.inc:171;
// the caller reads it from the engine Home bindings before the pump runs.
// Home is always consumed first, exactly like the original `exchange(false)`
// at :155. The caller executes the returned steps in field order.
ScenePumpResult session_pump_scene(const std::string &deck_json, bool scene_bound);

// local_app_scene.inc:172-245. Runs the post-Home half of the same pump when
// the boot fixture rebuilt Home successfully (deck storage bound). The
// caller invokes it in the same frame, so no second per-frame pump exists.
ScenePumpResult session_pump_scene_continue(const std::string &deck_json);

// local_app_scene.inc:168-169: after the engine-side teardown of the Home
// request (cold-scene manager/deck/cosmetic unbind and combat epoch end), the
// original wakes the waiters. The pump only stops and clears the session half,
// so the caller signals here once the engine half has completed.
void session_notify_home_teardown();

// local_app_scene.inc:236-244: called with the result of the scene start. A
// success commits the manager, starts the clock and owes the client one
// onNativeBattleCreated; a failure asks for Home again.
bool session_battle_started(bool started, std::uint64_t manager, std::uint64_t world,
                            std::uint32_t epoch, std::uint64_t controller = 0,
                            std::uint64_t expected_generation = 0);

// Host-side consumption of the original onNativeBattleCreated commit
// (local_app_scene.inc:236-244). The per-frame carrier's pump is the only
// producer: session_battle_started() publishes controller/manager/world/epoch and marks
// the session running. The product host receives that commit as the original
// callback and hands the generation to this read, which returns the committed
// identity without waiting, cancelling or retrying anything. It starts
// nothing: no sample, pump, Home or configure.
struct BattleStartCommit {
  bool committed = false;
  bool home_requested = false;
  bool stale = false;    // the announced generation is no longer current
  bool pending = false;  // the accepted fixture has not resolved yet
  std::uint64_t controller = 0;
  std::uint64_t manager = 0;
  std::uint64_t world = 0;
  std::uint64_t generation = 0;
  std::uint32_t epoch = 0;
  const char *detail = "";
};
// 0 reads the current session; any other value must still be the session
// generation, so an older announcement can never return a newer owner.
BattleStartCommit session_battle_commit(std::uint64_t expected_generation);

}  // namespace localstate
}  // namespace crprobe
