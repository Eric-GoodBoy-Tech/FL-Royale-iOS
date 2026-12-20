// probe_local_session.inc — implementation of probe_local_session.h.
//
// Included at the end of probe_local_state.cpp (same translation unit, same
// namespace crprobe::localstate). It is a .inc and not a .cpp because the
// probe-ios build.sh source list is part of the frozen build contract; adding
// a translation unit would require editing it, and probe_local_state.cpp is
// already the designated local-state module.

// (Included inside namespace crprobe::localstate: the definitions below use
// the store's own LockGuard/g_state helpers directly, exactly as the rest of
// this translation unit does.)

namespace {

// The session state below is the direct iOS mirror of the Android globals in
// local_runtime_bridge.inc:11-26. All members are guarded by g_mutex (the same
// mutex the local store uses), which is the role g_local_mutex plays there.
struct LocalSession {
  std::uint64_t generation = 0;
  // Two independent counters. `revision` is the capture-claim fence: every
  // identity move (bind, epoch fence, reset) bumps it so an encode or claim
  // that started on the old identity cannot commit. `stream_revision` is the
  // consumer-stream identity: it moves only where the reference nextFrame
  // stream ends or is replaced (generation change, battle start, Home/stop,
  // abort, teardown). A pure epoch/world re-bind and the re-arm fence must
  // NOT move it, or a live host consumer turns a restore into
  // "Native frame stream ended" (local_app_jni.inc:29-41 has no such predicate).
  std::uint64_t native_controller = 0, native_manager = 0, native_world = 0;
  std::uint64_t revision = 1, stream_revision = 1;
  std::uint32_t native_epoch = 0;
  bool running = false;
  bool awaiting_scene_commit = false;
  bool boot_ready = false;
  bool foreground = true;  // g_local_foreground{true}
  bool home_requested = false;
  bool result_shown = false;
  int terminal_tick = kLocalTerminalTickNone;
  int last_capture = -1;
  std::uint64_t expected_request = 0;
  std::uint64_t action_sequence = 0;
  std::string boot_fixture;
  std::string pending_fixture;
  std::uint64_t pending_fixture_request = 0;
  std::deque<LocalFrame> frames;
  std::deque<std::shared_ptr<LocalAction>> commands;
  LocalEventDelta event_delta;
  LocalSessionCallbacks callbacks;
  bool callbacks_attached = false;
};

LocalSession g_session;

// The native producer and both frame consumers share the existing store lock.
// condition_variable_any releases that pthread mutex while the AI worker waits.
struct SessionWaitMutex {
  void lock() { pthread_mutex_lock(&g_mutex); }
  void unlock() { pthread_mutex_unlock(&g_mutex); }
};
SessionWaitMutex g_session_wait_mutex;
std::condition_variable_any g_session_condition;

thread_local LocalEventDelta *g_event_delta_capture = nullptr;

const char *kInactiveBattle = "{\"ok\":false,\"error\":\"inactive battle\"}";

std::string terminal_canceled_receipt(int tick) {
  std::string json = "{\"ok\":true,\"terminalCanceled\":true,\"executeTick\":";
  appendf(&json, "%d", tick);
  json.push_back('}');
  return json;
}

}  // namespace

// ---------------------------------------------------------------------------
// Lifecycle
// ---------------------------------------------------------------------------

std::uint64_t session_generation() {
  LockGuard lock;
  return g_session.generation;
}

void session_set_generation(std::uint64_t generation) {
  LockGuard lock;
  if (g_session.generation != generation) {
    ++g_session.revision;
    ++g_session.stream_revision;
    g_session.frames.clear();
    g_session.commands.clear();
    g_session.event_delta = LocalEventDelta{};
    g_session.last_capture = -1;
    g_session.terminal_tick = kLocalTerminalTickNone;
    g_session.result_shown = false;
    g_session.awaiting_scene_commit = false;
    g_session.native_controller = g_session.native_manager = g_session.native_world = 0;
    g_session.native_epoch = 0;
  }
  g_session.generation = generation;
  g_session_condition.notify_all();
}

// The native carrier already owns/validates this epoch. Bind BEFORE arming it,
// not on a consumer request (which could invent a generation or miss tick5).
//
// Two reference transitions reach this binding:
//  - a battle start (cold scene / visible-play supply / resident slot bind):
//    local_app_scene.inc:229-243 increments the local generation, clears both
//    queues, the terminal marker and the capture cursor, and marks the
//    session running;
//  - an epoch-only re-bind of the same manager/generation (snapshot restore:
//    Android cr_replay_probe.cpp:2907 `++g_state_epoch`): the reference local
//    runtime keeps running and never touches its frames/commands/terminal.
// Only the identity and the claim revision move there, so an in-flight capture
// from the old epoch cannot commit while the queued observations survive. The
// consumer-stream counter is left alone: the reference wait keeps sleeping.
std::uint64_t session_bind_native_owner(std::uint64_t manager, std::uint64_t world,
                               std::uint64_t generation, std::uint32_t epoch) {
  LockGuard lock;
  if (!manager || !world || !generation || !epoch) return 0;
  if (g_session.awaiting_scene_commit && g_session.generation != generation) return 0;
  if (g_session.native_manager == manager && g_session.native_world == world &&
      g_session.generation == generation && g_session.native_epoch == epoch) return g_session.revision;
  // A stopped session or a different manager/generation is the reference battle
  // start reset; a same-battle epoch/world change is a pure re-bind.
  const bool battle_start = !g_session.running || g_session.native_manager != manager ||
                            g_session.generation != generation;
  ++g_session.revision;
  g_session.native_manager = manager;
  g_session.native_world = world;
  g_session.native_epoch = epoch;
  g_session.generation = generation;
  if (battle_start) {
    g_session.native_controller = 0;
    ++g_session.stream_revision;
    g_session.frames.clear();
    g_session.commands.clear();
    g_session.event_delta = LocalEventDelta{};
    g_session.last_capture = -1;
    g_session.terminal_tick = kLocalTerminalTickNone;
    g_session.result_shown = false;
    // local_app_scene.inc:155 exchanges the Home flag at the top of the pump; a
    // request arriving during the scene start stays pending for the next frame.
    // Clearing it here would drop a valid return-home request.
    // The step owner may bind during decode. The local consumer starts only
    // when the scene pump reports the accepted start (local_app_scene.inc:239-244).
    if (!g_session.awaiting_scene_commit) g_session.running = true;
  }
  g_session_condition.notify_all();
  return g_session.revision;
}

// The owner epoch ended while the session stays alive (snapshot restore begin,
// Home release). Fence only the in-flight captures; never clear the queues.
// The reference restores on the step thread, the port restores on a worker, so
// the old epoch's encoder must not commit after the identity moved. This is a
// claim fence only: the consumer stream keeps waiting (stream_revision is
// untouched), because a restored same-battle stream has not ended.
void session_fence_native_capture() {
  LockGuard lock;
  ++g_session.revision;
  g_session_condition.notify_all();
}

void session_end_native_owner() {
  LockGuard lock;
  ++g_session.revision;
  ++g_session.stream_revision;
  g_session.native_controller = g_session.native_manager = g_session.native_world = 0;
  g_session.native_epoch = 0;
  g_session.running = false;
  g_session.frames.clear();
  g_session.commands.clear();
  g_session.event_delta = LocalEventDelta{};
  g_session.last_capture = -1;
  g_session.terminal_tick = kLocalTerminalTickNone;
  g_session.result_shown = false;
  g_session_condition.notify_all();
}

// local_app_jni.inc:1-6 nativeAttach. Android caches the jclass and resolves
// prepareMatch/onNativeBattleCreated/showResult; the iOS host installs the same
// three sinks once. Registering is idempotent and the latest table wins.
bool session_attach_callbacks(const LocalSessionCallbacks &callbacks) {
  LockGuard lock;
  g_session.callbacks = callbacks;
  g_session.callbacks_attached = true;
  return true;
}

bool session_callbacks_attached() {
  LockGuard lock;
  return g_session.callbacks_attached;
}

void session_detach_callbacks() {
  LockGuard lock;
  g_session.callbacks = LocalSessionCallbacks{};
  g_session.callbacks_attached = false;
}

// local_app_scene.inc:229-235: ++generation, clear both queues, drop the
// terminal marker and the last-capture cursor. `g_cold_scene_generation` and
// the manager pointers are engine-side and stay with the caller.
std::uint64_t session_begin_generation() {
  std::uint64_t generation = 0;
  {
    LockGuard lock;
    ++g_session.generation;
    ++g_session.revision;
    ++g_session.stream_revision;
    g_session.running = false;
    g_session.awaiting_scene_commit = true;
    g_session.native_controller = g_session.native_manager = g_session.native_world = 0;
    g_session.native_epoch = 0;
    g_session.frames.clear();
    g_session.commands.clear();
    g_session.result_shown = false;
    g_session.last_capture = -1;
    g_session.terminal_tick = kLocalTerminalTickNone;
    g_session.event_delta = LocalEventDelta{};
    generation = g_session.generation;
    g_session_condition.notify_all();
  }
  // local_app_scene.inc:229-235 has no picker reset on the battle-start
  // branch; only the return-Home branch (:168) forgets the request. The
  // caller owns that single Forget after a successful Home rebuild.
  return generation;
}

bool session_running() {
  LockGuard lock;
  return g_session.running;
}

// g_local_native_manager: the manager the committed native owner bound. A
// consumer only drains the mailbox while it addresses this manager.
std::uint64_t session_native_manager() {
  LockGuard lock;
  return g_session.native_manager;
}

std::uint64_t session_native_world() {
  LockGuard lock;
  return g_session.native_world;
}

std::uint64_t session_native_epoch() {
  LockGuard lock;
  return g_session.native_epoch;
}

bool session_accepts_recorded_command(std::uintptr_t manager, std::uintptr_t world,
                                     std::uint64_t generation, std::uint32_t epoch) {
  LockGuard lock;
  return g_session.running && !g_session.result_shown && g_session.native_manager == manager &&
         g_session.native_world == world && g_session.generation == generation &&
         g_session.native_epoch == epoch;
}

void session_set_running(bool running) {
  LockGuard lock;
  g_session.running = running;
  if (!running) {
    g_session.commands.clear();
    ++g_session.stream_revision;
  }
  g_session_condition.notify_all();
}

bool session_boot_ready() {
  LockGuard lock;
  return g_session.boot_ready;
}

void session_set_boot_ready(bool ready) {
  LockGuard lock;
  g_session.boot_ready = ready;
}

bool session_foreground() {
  LockGuard lock;
  return g_session.foreground;
}

// local_app_jni.inc:71-75: foreground changes notify the same frame waiter.
// A background timeout retries while the session remains running.
void session_set_foreground(bool foreground) {
  LockGuard lock;
  g_session.foreground = foreground;
  g_session_condition.notify_all();
}

// local_app_jni.inc:67-70: only the generation that is still current can be
// aborted, and an abort stops the session without touching the scene objects.
bool session_abort(std::uint64_t generation, bool preserve_native_result) {
  LockGuard lock;
  if (g_session.generation != generation || (preserve_native_result && g_session.result_shown))
    return false;
  g_session.running = false;
  g_session.native_controller = 0;
  ++g_session.revision;
  ++g_session.stream_revision;
  g_session.frames.clear();
  g_session.commands.clear();
  g_session_condition.notify_all();
  return true;
}

// local_app_jni.inc:64-66: request only. The game-thread scene pump owns stop
// and teardown; the picker is forgotten after Home recreation by its caller.
bool session_request_home() {
  LockGuard lock;
  g_session.home_requested = true;
  return true;
}

bool session_consume_home_request() {
  LockGuard lock;
  if (!g_session.home_requested) return false;
  g_session.home_requested = false;
  return true;
}

int session_terminal_tick() {
  LockGuard lock;
  return g_session.terminal_tick;
}

bool session_result_shown() {
  LockGuard lock;
  return g_session.result_shown;
}

void session_mark_result_shown(bool shown) {
  LockGuard lock;
  g_session.result_shown = shown;
}

// ---------------------------------------------------------------------------
// Boot fixture / match submission
// ---------------------------------------------------------------------------

bool session_set_boot_fixture(const std::string &fixture) {
  LockGuard lock;
  g_session.boot_fixture = fixture;
  return true;
}

std::string session_take_boot_fixture() {
  LockGuard lock;
  std::string fixture;
  fixture.swap(g_session.boot_fixture);
  return fixture;
}

// cold_clone_adapter.inc:206-233 copies g_local_boot_fixture for the one-shot
// product Home boot; the fixture stays live for later Home rebuilds.
std::string session_boot_fixture() {
  LockGuard lock;
  return g_session.boot_fixture;
}

std::uint64_t session_expected_request() {
  LockGuard lock;
  return g_session.expected_request;
}


// battle that was presenting; a newly accepted match releases it before the
// fixture becomes visible to the frame pump.
//
// Android cr_replay_probe.cpp:6955 runs set_render_suppressed(false) inside the
// `configure-native` control command, after the match body validates and
// BEFORE the JSON is queued for the frame shim (:6956+); handle_control_command
// is invoked by run_control_server, i.e. never on the frame thread. The release
// therefore belongs to the accepting control/worker thread and to the
// pre-submission side of the handoff.
//
// The iOS port accepts the same handoff in session_submit_match (the host
// worker's nativeSubmitMatch, local_app_jni.inc:14-19) and in the
// `local-scene-requests fixture` control verb. Both validate, call this before
// publishing the fixture, and only then let the pump submit it. Releasing on
// the frame side cannot work: a suppressed gate parks the frame thread inside
// -[CAMetalLayer nextDrawable] (probe_render_gate.mm:132-139), so that thread
// can never reach its own release. An unsuppressed gate is untouched (the
// original set_render_suppressed(false) is an unchanged-state no-op there).
void session_release_present_hold() {
  if (crprobe_render_gate_suppressed() != 0) (void)crprobe_render_gate_set(0);
}

// local_app_jni.inc:14-19: a submission is retained only while its request id
// equals the request the scene pump stored when it handed the deck to
// prepareMatch. A stale id is silently dropped, exactly like the Android code,
// and it is not an accepted submission, so it releases nothing (the original
// control command releases only after its validation passes).
bool session_submit_match(std::uint64_t request, const std::string &fixture) {
  LockGuard lock;
  if (request != g_session.expected_request) return false;
  // Release under the same lock the pump takes for take_pending_fixture, so the
  // fixture can never be submitted while the previous battle's hold is still
  // armed. The gate call takes its own mutex; the frame thread only waits on
  // it, so this order cannot deadlock.
  session_release_present_hold();
  g_session.pending_fixture = fixture;
  g_session.pending_fixture_request = request;
  return true;
}

std::string session_take_pending_fixture(std::uint64_t *request) {
  LockGuard lock;
  std::string fixture;
  fixture.swap(g_session.pending_fixture);
  if (request != nullptr) *request = g_session.pending_fixture_request;
  g_session.pending_fixture_request = 0;
  return fixture;
}

// ---------------------------------------------------------------------------
// Frames
// ---------------------------------------------------------------------------

// local_runtime_bridge.inc:89-108. The order of the guards is the Android
// order: result shown, same tick, cadence (unless terminal), tick zero.
static bool session_should_capture_locked(int tick, bool terminal, bool *first_capture) {
  if (first_capture != nullptr) *first_capture = false;
  if (g_session.result_shown) return false;
  if (tick == g_session.last_capture) return false;
  if (!terminal && tick % kLocalCaptureIntervalTicks != 0) return false;
  // local_runtime_bridge.inc:99-101: restored towers create their actions in
  // the first native step, so tick zero is never observed.
  if (tick == 0) return false;
  if (g_session.last_capture < 0) {
    g_session.event_delta = LocalEventDelta{};
    if (first_capture != nullptr) *first_capture = true;
  }
  // :106 sets the cursor before building the document, so a failed capture is
  // not retried on the same tick.
  g_session.last_capture = tick;
  return true;
}

bool session_should_capture(int tick, bool terminal, bool *first_capture) {
  LockGuard lock;
  return session_should_capture_locked(tick, terminal, first_capture);
}

std::uint64_t session_claim_native_capture(std::uint64_t manager, std::uint64_t world,
    std::uint64_t generation, std::uint32_t epoch, int tick, bool terminal, LocalEventDelta *delta,
    std::uint64_t expected_revision) {
  LockGuard lock;
  if ((expected_revision && expected_revision != g_session.revision) ||
      !g_session.running || g_session.native_manager != manager ||
      g_session.native_world != world || g_session.generation != generation ||
      g_session.native_epoch != epoch || !manager || !world) return 0;
  if (!session_should_capture_locked(tick, terminal, nullptr)) return 0;
  if (delta) *delta = g_session.event_delta;
  return g_session.revision;
}

// local_runtime_bridge.inc:118-143. Returns the tick of a stored terminal
// frame, else -1. Even when capture stops, the winner still belongs to the
// active battle and is delivered once.
int session_capture_frame(int tick, bool terminal, const std::string &json, int result_code,
                          std::uint64_t revision, const LocalEventDelta *delta, TerminalCommit commit) {
  LocalSessionCallbacks callbacks;
  std::uint64_t generation = 0;
  bool stored = false;
  {
    LockGuard lock;
    if (revision && (revision != g_session.revision || !g_session.running)) return -1;
    if (terminal && g_session.result_shown) return -1;
    stored = !json.empty() && g_session.frames.size() < kLocalMaxFrames;
    if (!stored) {
      g_session.running = false;
    } else {
      if (delta) g_session.event_delta = *delta;
      LocalFrame frame;
      frame.tick = tick;
      frame.terminal = terminal;
      frame.json = json;
      g_session.frames.push_back(std::move(frame));
      if (terminal) {
        g_session.terminal_tick = tick;
        for (auto &request : g_session.commands) {
          request->result = terminal_canceled_receipt(tick);
          request->complete = true;
          request->cancelled.store(true);
        }
        g_session.commands.clear();
      }
    }
    if (stored || !terminal) g_session_condition.notify_all();
    if (!terminal) return -1;
    g_session.result_shown = true;
    generation = g_session.generation;
    callbacks = g_session.callbacks;
  }
  // The callback runs without the session lock. On capture failure publish the
  // winner before waking a waiter that would otherwise see only inactivity.
  if (commit.publish) commit.publish(commit.context);
  if (callbacks.show_result != nullptr) {
    callbacks.show_result(callbacks.context, generation, result_code);
  }
  if (!stored) g_session_condition.notify_all();
  return stored ? tick : -1;
}

// Shared locked delivery body: the nonblocking caller and original-style
// waiting caller must use identical generation, initial-frame and tick rules.
static FrameDelivery session_next_frame_locked(std::uint64_t generation, int wanted_tick) {
  FrameDelivery delivery;
  if (!g_session.running) {
    delivery.status = FrameStatus::inactive;
    delivery.detail = "local-app session is not running";
    return delivery;
  }
  if (g_session.generation != generation) {
    delivery.status = FrameStatus::generation_changed;
    delivery.detail = "local-app generation changed";
    return delivery;
  }
  if (g_session.frames.empty()) {
    // The nonblocking API reports why no frame is currently available.
    if (!g_session.foreground) {
      delivery.status = FrameStatus::backgrounded;
      delivery.detail = "local-app backgrounded";
      return delivery;
    }
    delivery.status = FrameStatus::empty;
    delivery.detail = "local-app no captured frame";
    return delivery;
  }
  LocalFrame frame = std::move(g_session.frames.front());
  g_session.frames.pop_front();
  const bool initial = wanted_tick == 0 && frame.tick == kLocalInitialFrameTick;
  // :38 pops the frame before the mismatch check and drops it, exactly here.
  if (!frame.terminal && !initial && frame.tick != wanted_tick) {
    CRPROBE_LOGE("local-app missing capture wanted=%d actual=%d", wanted_tick, frame.tick);
    delivery.status = FrameStatus::tick_mismatch;
    delivery.detail = "local-app missing capture";
    delivery.tick = frame.tick;
    delivery.terminal = frame.terminal;
    delivery.initial = initial;
    return delivery;
  }
  delivery.status = FrameStatus::delivered;
  delivery.tick = frame.tick;
  delivery.terminal = frame.terminal;
  delivery.initial = initial;
  delivery.json = std::move(frame.json);
  delivery.detail = "";
  return delivery;
}

FrameDelivery session_next_frame(std::uint64_t generation, int wanted_tick) {
  LockGuard lock;
  return session_next_frame_locked(generation, wanted_tick);
}

// local_app_jni.inc:29-41. Only an AI/control worker may block here; the native
// game thread continues to publish through session_capture_frame.
//
// The reference predicate is `!running || generation changed || frames non-empty`:
// an owner/epoch re-bind does not end the stream. The port additionally listens
// to the consumer-stream counter, which moves only where the reference stream
// really ends or is replaced (new generation/manager, Home/stop, abort,
// teardown). The capture-claim revision is deliberately NOT a wake/return cause:
// a snapshot restore fences its in-flight encode and keeps this waiter asleep
// for the restored epoch's next frame, exactly like the reference restore that
// never touches the local app loop.
FrameDelivery session_wait_next_frame(std::uint64_t generation, int wanted_tick) {
  std::unique_lock<SessionWaitMutex> lock(g_session_wait_mutex);
  const auto stream = g_session.stream_revision;
  bool ready = false;
  do {
    ready = g_session_condition.wait_for(lock, std::chrono::seconds(8), [&] {
      return !g_session.running || g_session.generation != generation ||
             g_session.stream_revision != stream || !g_session.frames.empty();
    });
  } while (!ready && !g_session.foreground && g_session.running);
  if (!ready) {
    FrameDelivery delivery;
    delivery.detail = "local-app frame wait timed out";
    return delivery;
  }
  if (g_session.running && g_session.stream_revision != stream) {
    // The scene ended or was replaced while this consumer waited. The queued
    // frames belong to the replacement and are never handed to this waiter.
    FrameDelivery delivery;
    delivery.status = FrameStatus::generation_changed;
    delivery.detail = g_session.generation != generation ? "local-app generation changed"
                                                         : "local-app session replaced";
    return delivery;
  }
  return session_next_frame_locked(generation, wanted_tick);
}

std::size_t session_frame_backlog() {
  LockGuard lock;
  return g_session.frames.size();
}

void session_clear_frames() {
  LockGuard lock;
  g_session.frames.clear();
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------

// local_app_jni.inc:43-63. Enqueue under the session lock, then block on the
// same condition object nextFrame waits on until the engine-thread drain
// (local_runtime_bridge.inc:56-87) completes this request. The 2 s deadline, the
// background retry loop and the timeout receipt are the original's.
ActionReceipt session_submit_action(std::uint64_t generation, int observed, int due, int hand,
                                    int expected_card, int x, int y, bool ability,
                                    int object_index, int secondary_index, bool relative_to_queue) {
  std::unique_lock<SessionWaitMutex> lock(g_session_wait_mutex);
  ActionReceipt receipt;
  // :48-52: a battle that already produced its terminal frame cancels new
  // commands with the terminal tick.
  if (g_session.generation == generation && g_session.terminal_tick >= 0) {
    receipt.accepted = false;
    receipt.terminalCanceled = true;
    receipt.executeTick = g_session.terminal_tick;
    receipt.json = terminal_canceled_receipt(g_session.terminal_tick);
    receipt.detail = "battle is already terminal";
    return receipt;
  }
  // :53-54: inactive battle, stale generation, or a full four-command mailbox.
  if (!g_session.running || g_session.generation != generation ||
      g_session.commands.size() >= kLocalMaxCommands) {
    receipt.accepted = false;
    receipt.json = kInactiveBattle;
    receipt.detail = "inactive battle";
    return receipt;
  }
  if (relative_to_queue && (due < 1 || due > kLocalMaxDueAhead)) {
    receipt.json = "{\"ok\":false,\"error\":\"native action delay out of range\"}";
    receipt.detail = "native action delay out of range";
    return receipt;
  }
  auto stored = std::make_shared<LocalAction>();
  stored->generation = generation;
  stored->observed = observed;
  if (relative_to_queue) {
    stored->execute_after = due;
  } else {
    stored->due = due;
  }
  stored->hand = hand;
  stored->expected_card = expected_card;
  stored->x = x;
  stored->y = y;
  stored->ability = ability;
  stored->object_index = object_index;
  stored->secondary_index = secondary_index;
  stored->sequence = ++g_session.action_sequence;
  g_session.commands.push_back(stored);
  // :55-58: block until the engine thread completes this request. The wait
  // releases the session lock; it never holds an engine lock or the GIL.
  bool done = false;
  do {
    done = g_session_condition.wait_for(lock, std::chrono::seconds(2), [&] {
      return stored->complete || !g_session.running;
    });
  } while (!done && !g_session.foreground && g_session.running);
  if (!done || !stored->complete) {
    // :59: a timed-out request may still be owned by the engine thread; a late
    // completion is written into this same shared object and never re-queued.
    stored->cancelled.store(true);
    receipt.accepted = false;
    receipt.json = "{\"ok\":false,\"error\":\"action mailbox timed out\"}";
    receipt.detail = "action mailbox timed out";
    return receipt;
  }
  receipt.accepted = true;
  receipt.executeTick = stored->due;
  receipt.json = stored->result;
  receipt.detail = "";
  return receipt;
}

// local_runtime_bridge.inc:57-58: swap the mailbox out so the engine thread owns
// the requests it executes while their submitters still hold them.
std::vector<std::shared_ptr<LocalAction>> session_take_actions() {
  std::vector<std::shared_ptr<LocalAction>> requests;
  {
    LockGuard lock;
    requests.assign(g_session.commands.begin(), g_session.commands.end());
    g_session.commands.clear();
  }
  return requests;
}

// :84-85: publish the receipt into the request the submitter still owns.
void session_complete_action(const std::shared_ptr<LocalAction> &request, const std::string &result,
                             int scheduled_tick) {
  if (!request) return;
  {
    LockGuard lock;
    if (request->execute_after > 0) request->due = scheduled_tick;
    request->result = result;
    request->complete = true;
  }
  // local_runtime_bridge.inc:85 notifies after releasing g_local_mutex.
  g_session_condition.notify_all();
}

std::size_t session_pending_commands() {
  LockGuard lock;
  return g_session.commands.size();
}

void session_clear_commands() {
  LockGuard lock;
  g_session.commands.clear();
}

// ---------------------------------------------------------------------------
// Event delta
// ---------------------------------------------------------------------------

std::uint64_t session_event_transmit_from(LocalEventDelta *delta, int ring, std::uint64_t generation,
                                          std::uint64_t epoch, std::uint64_t oldest, std::uint64_t next) {
  if (delta == nullptr || ring < 0 || ring >= kLocalEventRings) return oldest;
  LocalEventCursor &cursor = delta->rings[ring];
  const bool same = cursor.next != 0 && cursor.generation == generation && cursor.epoch == epoch;
  const std::uint64_t from = same ? (cursor.next > oldest ? cursor.next : oldest) : oldest;
  cursor.generation = generation;
  cursor.epoch = epoch;
  cursor.next = next;
  return from <= next ? from : oldest;
}

LocalEventDeltaScope::LocalEventDeltaScope(LocalEventDelta &value) : previous_(g_event_delta_capture) {
  g_event_delta_capture = &value;
}

LocalEventDeltaScope::~LocalEventDeltaScope() { g_event_delta_capture = previous_; }

LocalEventDelta *session_event_delta_capture() { return g_event_delta_capture; }

LocalEventDelta session_event_delta() {
  LockGuard lock;
  return g_session.event_delta;
}

void session_set_event_delta(const LocalEventDelta &delta) {
  LockGuard lock;
  g_session.event_delta = delta;
}

// ---------------------------------------------------------------------------
// Scene pump
// ---------------------------------------------------------------------------

// local_app_scene.inc:222-224. An invalid fixture is logged and dropped while the
// current Home stays bound: the original does not ask for Home (:244), and the
// ready/active tokens were already consumed, so the next Battle click starts a
// new picker request. The port keeps that silent drop, but the product start
// attempt still needs its terminal. Project it on the same ordered channel as
// the other start terminals, carrying the dropped fixture's picker request so a
// stale drop cannot end a newer attempt.
static void session_report_fixture_drop(std::uint64_t request) {
  std::uint64_t request_id = 0;
  if (!queue_host_request(LocalHostRequestKind::battle_start_dropped, 0, &request_id,
                          nullptr, request)) {
    CRPROBE_LOGE("battle_start_dropped host request queue full");
  }
  crprobe_notify_host_request_available();
}

// local_app_scene.inc:172-245, in field order.
//
// This is the post-Home half of the one pump body. The caller invokes it once
// per frame, or once after a successful boot-fixture Home rebuild in the same
// frame (local_app_scene.inc:155-171). It only decides and mutates the store;
// the caller owns the engine objects.
ScenePumpResult session_pump_scene_continue(const std::string &deck_json) {
  ScenePumpResult result;
  LocalSessionCallbacks callbacks;
  {
    LockGuard lock;
    result.generation = g_session.generation;
    callbacks = g_session.callbacks;
  }

  // :172-184. Swap the pending name out first, then apply it to the live
  // client profile in this same frame, in the original order (the engine
  // write precedes the 30-frame publish and the ready drain). The host-facing
  // result keeps the value for the persist/fixture half of the rename.
  {
    std::string name = take_rename();
    if (!name.empty()) {
      cold_home::apply_player_name(name);
      result.rename = true;
      result.rename_to = std::move(name);
    }
  }

  // :185-202. Publish every 30th frame and only when the document changed.
  // The original compares the serialised document and calls updatePlayerDeck
  // for any change, including an empty document (that clears the in-memory
  
  if (publish_boundary()) {
    std::string error;
    if (note_published_deck(deck_json, &error)) {
      result.publish = true;
      result.publish_deck = deck_json;
      // local_app_scene.inc:190-202 hands the changed document to the Java
      // static updatePlayerDeck. The iOS host owns the same store value.
      crprobe_deliver_update_player_deck(deck_json.c_str());
      CRPROBE_LOGI("local-app selected deck bytes=%zu", deck_json.size());
    }
  }

  // :203-218. The picker mailbox (battle_picker_bridge.cpp:115-123) either
  // hands the deck to prepareMatch or reports showResult(0,-3) when no deck
  // serialised; Android drains exactly this one mailbox.
  {
    battlepicker::ReadyBattleRequest ready{};
    bool have_ready = battlepicker::TakeReadyBattleRequest(&ready);
    if (!have_ready) {
      // local_app_scene.inc:203-218: the bridge's ready op queues through the
      // probe-local store; the JNI-equivalent queues through the picker.
      // Both are drained here, in this order.
      const Ready store_ready = take_ready();
      if (store_ready.pending) {
        ready.request_id = store_ready.request_id;
        std::snprintf(ready.ai_id, sizeof(ready.ai_id), "%s", store_ready.ai_id.c_str());
        have_ready = true;
      }
    }
    if (have_ready) {
      const std::string ready_deck = current_local_deck_json();
      if (ready_deck.empty()) {
        result.show_result = true;
        result.result_code = -3;
        // local_app_scene.inc:208 calls showResult(0,-3) — generation 0.
        if (callbacks.show_result != nullptr) {
          callbacks.show_result(callbacks.context, 0, -3);
        }
      } else {
        result.prepare_match = true;
        result.request = ready.request_id;
        result.ai_id = ready.ai_id;
        result.deck_json = ready_deck;
        {
          LockGuard lock;
          // :210 stores the expected request on this branch only.
          g_session.expected_request = ready.request_id;
        }
        // local_app_scene.inc:213-215: prepareMatch(request, ai_id, deck).
        if (callbacks.prepare_match != nullptr) {
          callbacks.prepare_match(callbacks.context, ready.request_id, ready.ai_id,
                                  ready_deck.c_str());
        }
      }
    }
  }

  // :219-245. Only a validated fixture starts a battle; an invalid one is
  // logged and dropped without leaving the current scene.
  {
    std::uint64_t request = 0;
    std::string fixture = session_take_pending_fixture(&request);
    // The bridge's local-scene-requests verb queues through queue_fixture()
    // (the probe-side store); the JNI-equivalent queues through
    // session_submit_match(). Both are drained here, in this order.
    if (fixture.empty()) fixture = take_fixture();
    if (!fixture.empty()) {
      const FixtureCheck check = check_fixture(fixture);
      if (check.ok) {
        // local_app_scene.inc:222-224: extract the location, prewarm its
        // tilemap, and drop the fixture when the prewarm cannot run -- all
        
        // bridge body; a failure leaves the current scene untouched, exactly
        // like the Android `invalid match fixture` return.
        if (!probe_prewarm_location_tilemap_context_a(check.location)) {
          session_report_fixture_drop(request);
          return result;
        }
        // :225-226: both stores are persisted before the scene swap, in the
        
        cold_home::save_local_decks();
        cold_home::save_local_cosmetics();
        result.start_battle = true;
        result.fixture = std::move(fixture);
        result.location = check.location;
        // :226-235: both stores are saved here; the caller unbinds the
        // engine deck/cosmetic storage and only then advances the generation
        // with session_begin_generation(), in that original order.
      } else {
        session_report_fixture_drop(request);
      }
    }
  }

  return result;
}

// local_app_scene.inc:154-171. The one per-frame entry: exchange the Home
// request first (always, even when no scene is bound), then apply the
// `g_local_deck_storage` gate before rename/publish/ready/fixture. After a
// successful boot-fixture rebuild the caller invokes the continuation above
// in the same frame; a failed rebuild leaves deck storage null and returns,
// exactly like :171.
ScenePumpResult session_pump_scene(const std::string &deck_json, bool scene_bound = true) {
  ScenePumpResult result;
  {
    LockGuard lock;
    result.generation = g_session.generation;
  }

  // :155-170. Android tears the session down and re-enters Home from the boot
  // fixture; :171 then continues only when that rebuild rebound the deck
  // storage. The bridge's local-scene-requests verb writes the probe-local
  // store; the JNI-equivalent writes g_session. Both are the same Android
  // global set, so the pump consumes either (never a second queue).
  const bool session_home = session_consume_home_request();
  const bool store_home = consume_home_request();
  if (session_home || store_home) {
    result.home = true;
    {
      LockGuard lock;
      result.home_fixture = g_session.boot_fixture;
      // local_app_scene.inc:156-168 order: stop, unbind the native and cold
      // scene managers, unbind deck/cosmetic storage, end the combat epoch,
      // then wake the waiters. The engine-side manager/deck/cosmetic/epoch
      // half runs in the caller before session_notify_home_teardown().
      // Frames, commands, terminal_tick, result_shown and last_capture stay
      // until the battle-start reset (:229-235); a Home after a terminal
      // battle must still answer an old-generation queueAction with
      // terminalCanceled instead of an inactive error.
      g_session.running = false;
      ++g_session.revision;
      ++g_session.stream_revision;
      g_session.native_controller = g_session.native_manager = g_session.native_world = 0;
      g_session.native_epoch = 0;
      result.generation = g_session.generation;
    }
    return result;
  }

  // :171: before the boot Home rebinds the deck storage the pump does not
  // process rename/publish/ready/fixture at all.
  if (!scene_bound) return result;
  return session_pump_scene_continue(deck_json);
}

// local_app_scene.inc:168-169: the engine half of the Home teardown completed
// (cold-scene manager/deck/cosmetic unbound and combat epoch ended); now wake
// the frame/action waiters that the stop in session_pump_scene must release.
void session_notify_home_teardown() {
  LockGuard lock;
  g_session_condition.notify_all();
}

// local_app_scene.inc:236-244. The caller reports the result of
// start_cold_player_scene(); a success commits the scene manager, starts the
// clock and owes the client an onNativeBattleCreated(generation), a failure
// asks for Home again.
bool session_battle_started(bool started, std::uint64_t manager, std::uint64_t world,
                            std::uint32_t epoch, std::uint64_t controller,
                            std::uint64_t expected_generation) {
  LocalSessionCallbacks callbacks;
  std::uint64_t generation = 0;
  if (!started) {
    {
      LockGuard lock;
      if (expected_generation && g_session.generation != expected_generation) return false;
      g_session.home_requested = true;
      // The original failure->Home edge is a state change; wake the frame/action
      // waiters that consume the session state.
      g_session_condition.notify_all();
    }
    // local_app_scene.inc:244: a failed start asks the next frame for Home.
    // Hand that state change to the product host on the same ordered channel
    // the pump uses for its other host-visible transitions. Nothing is
    // cancelled, retried or given a deadline here.
    std::uint64_t request_id = 0;
    if (!queue_host_request(LocalHostRequestKind::battle_abandoned, 0, &request_id, nullptr)) {
      // Fail-closed queue: a full queue means no host consumer drained the
      // previous requests.  Record it instead of losing the edge silently.
      CRPROBE_LOGE("battle_abandoned host request queue full");
    }
    crprobe_notify_host_request_available();
    return false;
  }
  {
    LockGuard lock;
    generation = g_session.generation;
    if (expected_generation && generation != expected_generation) return false;
    // :240-241: g_local_native_manager = g_cold_scene_manager, then running.
    // Same identity is idempotent and never drops an in-flight frame/request.
    const bool was_stopped = !g_session.running;
    bool rebound = false;
    if (manager && world && epoch) {
      rebound = g_session.native_manager != manager || g_session.native_world != world ||
                g_session.native_epoch != epoch || g_session.native_controller != controller;
      g_session.native_manager = manager;
      g_session.native_world = world;
      g_session.native_epoch = epoch;
      g_session.native_controller = controller;
    }
    // A scene commit or a stopped-to-running start replaces the consumer
    // stream; an idempotent re-commit does not.
    if (was_stopped || rebound) ++g_session.stream_revision;
    g_session.awaiting_scene_commit = false;
    g_session.running = true;
    callbacks = g_session.callbacks;
    g_session_condition.notify_all();
  }
  // E20: the presentation hold is released by session_release_present_hold()
  // at the accepted-match handoff (session_submit_match / the
  // local-scene-requests fixture verb), not here. This frame-side point runs
  // after the scene start on the thread a suppressed gate parks, so it cannot
  
  // local_app_scene.inc:242-243: onNativeBattleCreated(generation).
  if (callbacks.battle_created != nullptr) {
    callbacks.battle_created(callbacks.context, generation);
  }
  return true;
}

// ---------------------------------------------------------------------------
// Host session entries (S-C)
//
// Android's LocalBattleRuntime JNI surface (local_app_jni.inc) has no iOS
// counterpart. The host protocol (FLPlatformRuntime.h) forwards each entry to
// these ordinary C symbols as a direct call; they are build-time exports, not
// probe verbs and not an install mechanism. Each one calls the existing body
// above and the existing store body below; no predicate is re-implemented and
// no state is invented. A missing image is a no-op on the host side.
//
// Return shapes mirror the JNI entries (void). The one extra symbol,
// crprobe_host_local_session_status, is a read-only projection used to observe
// the same state; it changes nothing.
// ---------------------------------------------------------------------------
extern "C" {

__attribute__((visibility("default"))) void crprobe_host_local_boot_ready(const char *fixture) {
  if (fixture == nullptr) return;
  // local_app_jni.inc:7-13: store the UTF text, then latch boot-ready.
  session_set_boot_fixture(std::string(fixture));
  session_set_boot_ready(true);
}

__attribute__((visibility("default"))) void crprobe_host_local_submit_match(std::uint64_t request,
                                                                            const char *fixture) {
  if (fixture == nullptr) return;
  // local_app_jni.inc:14-19: retained only when request == expected request.
  (void)session_submit_match(request, std::string(fixture));
}

// The product face's BattlePickerRouter.requestFromNative equivalent when the
// face already owns the AI selection: the bridge allocates the request id and
// the host preloads/commits the model identity before writing the ready
// mailbox the pump drains.  No fixture is supplied here; prepareMatch builds
// it from the engine deck exactly as the Android picker's finishReady path.
//
// This is also the click edge of a click that originates in the shell: the
// product face's Battle button calls it synchronously (flshell_host_request_
// battle -> FLHostSessionRequestBattle), so the original observer gate
// (main_battle_button_observer.inc:17-18) is evaluated here at click time,
// before the request body -- the port's equivalent of "the click happened
// inside Home, before requestFromNative". The predicate has ONE definition
// (battlepicker::ClickRouteReady, bound into the native BattlePage observer);
// the request body below never evaluates it, so a non-click caller of the
// request unit is not gated on Home.
__attribute__((visibility("default"))) int crprobe_host_local_request_battle(const char *ai_id) {
  if (ai_id == nullptr || ai_id[0] == '\0') return 0;
  if (!battlepicker::ClickRouteReady()) {
    // Not owned: the original observer forwards this click to the stock path
    // and produces no terminal. Nothing is consumed here (no request id, no
    // host state), so a later click after Home binds the deck storage is
    // admitted instead of being permanently declined.
    CRPROBE_LOGI("battle-picker click not owned: local route not armed (boot=%d home-deck=%d)",
                 session_boot_ready() ? 1 : 0,
                 cold_home::home_deck_storage() != nullptr ? 1 : 0);
    return 0;
  }
  // Owned: the request body allocates the real id, applies the one-request
  // guard and rolls back on a decline. Every failure after the host takes the
  // request ends in nativeOnBattleCancelled (battle_start_cancelled).
  return battlepicker::RequestBattlePickerSelection(ai_id) ? 1 : 0;
}

__attribute__((visibility("default"))) void crprobe_host_local_rename_player(const char *name) {
  if (name == nullptr) return;
  // local_app_jni.inc:20-28: non-empty, <=128 bytes, otherwise ignored.
  std::string error;
  (void)submit_rename(std::string(name), &error);
}

__attribute__((visibility("default"))) void crprobe_host_local_return_home(void) {
  // local_app_jni.inc:64-66.
  (void)session_request_home();
}

__attribute__((visibility("default"))) void crprobe_host_local_abort(std::uint64_t generation) {
  // local_app_jni.inc:67-70: only the current generation can be aborted.
  (void)session_abort(generation);
}

// Arbitrate worker errors against the native terminal under the session lock.
__attribute__((visibility("default"))) int crprobe_host_local_abort_worker_failure(
    std::uint64_t generation) {
  return generation != 0 && session_abort(generation, true) ? 1 : 0;
}

__attribute__((visibility("default"))) void crprobe_host_local_set_foreground(int foreground) {
  // local_app_jni.inc:71-75: update the flag and notify the native waiter.
  session_set_foreground(foreground != 0);
}

// local_app_jni.inc:43-63 queueAction. The Python worker calls this build-time
// export through FLProbeNativeRunner; it enqueues and waits for the engine-thread
// drain's receipt. The returned text is owned by this thread and copied by the
// caller before it returns to Python.
__attribute__((visibility("default"))) const char *crprobe_host_local_queue_action(
    std::uint64_t generation, int observed, int due, int hand, int expected_card, int x, int y,
    int ability, int object_index, int secondary_index) {
  thread_local std::string owned_receipt;
  owned_receipt = session_submit_action(generation, observed, due, hand, expected_card, x, y,
                                        ability != 0, object_index, secondary_index)
                        .json;
  return owned_receipt.c_str();
}

// FirstLight yes-delay schedules a rendered AI touch from the native queue tick.
// The absolute and relative calls use the same generation-owned request mailbox.
__attribute__((visibility("default"))) const char *crprobe_host_local_queue_action_after(
    std::uint64_t generation, int observed, int execute_in_ticks, int hand, int expected_card, int x, int y,
    int ability, int object_index, int secondary_index) {
  thread_local std::string owned_receipt;
  owned_receipt = session_submit_action(generation, observed, execute_in_ticks, hand, expected_card, x, y,
                                        ability != 0, object_index, secondary_index, true)
                        .json;
  return owned_receipt.c_str();
}

// Read-only projection of the same LocalSession the pump consumes. Used by the
// host harness/evidence; it takes no action and adds no field.
__attribute__((visibility("default"))) bool crprobe_host_local_session_status(char *out,
                                                                              std::size_t capacity) {
  if (out == nullptr || capacity == 0) return false;
  std::uint64_t generation = 0;
  std::uint64_t expected_request = 0;
  bool running = false;
  bool boot_ready = false;
  bool foreground = false;
  bool home_requested = false;
  bool result_shown = false;
  int terminal_tick = kLocalTerminalTickNone;
  std::size_t frames = 0;
  std::size_t commands = 0;
  std::size_t boot_fixture_bytes = 0;
  std::size_t pending_fixture_bytes = 0;
  bool callbacks_attached = false;
  {
    LockGuard lock;
    generation = g_session.generation;
    expected_request = g_session.expected_request;
    running = g_session.running;
    boot_ready = g_session.boot_ready;
    foreground = g_session.foreground;
    home_requested = g_session.home_requested;
    result_shown = g_session.result_shown;
    terminal_tick = g_session.terminal_tick;
    frames = g_session.frames.size();
    commands = g_session.commands.size();
    boot_fixture_bytes = g_session.boot_fixture.size();
    pending_fixture_bytes = g_session.pending_fixture.size();
    callbacks_attached = g_session.callbacks_attached;
  }
  // Separate store mutex: never call this while holding g_mutex.
  const SceneState scene = scene_snapshot();
  const int written = std::snprintf(
      out, capacity,
      "{\"ok\":true,\"generation\":%llu,\"running\":%s,\"bootReady\":%s,"
      "\"foreground\":%s,\"homeRequested\":%s,\"resultShown\":%s,"
      "\"terminalTick\":%d,\"frames\":%llu,\"commands\":%llu,"
      "\"expectedRequest\":%llu,\"callbacksAttached\":%s,"
      "\"bootFixtureBytes\":%llu,\"pendingFixtureBytes\":%llu,"
      "\"renamePending\":%s,\"sceneHomeRequested\":%s,\"sceneRunning\":%s}",
      static_cast<unsigned long long>(generation), running ? "true" : "false",
      boot_ready ? "true" : "false", foreground ? "true" : "false",
      home_requested ? "true" : "false", result_shown ? "true" : "false", terminal_tick,
      static_cast<unsigned long long>(frames), static_cast<unsigned long long>(commands),
      static_cast<unsigned long long>(expected_request), callbacks_attached ? "true" : "false",
      static_cast<unsigned long long>(boot_fixture_bytes),
      static_cast<unsigned long long>(pending_fixture_bytes),
      scene.pending_name.empty() ? "false" : "true",
      scene.home_requested ? "true" : "false", scene.running ? "true" : "false");
  if (written < 0 || static_cast<std::size_t>(written) >= capacity) {
    out[0] = '\0';
    return false;
  }
  return true;
}



// updatePlayerDeck) are produced by the bodies above. The host module owns the
// consumer and reads them through these ordinary C exports; each copies under
// the store lock and changes nothing.
__attribute__((visibility("default"))) int crprobe_host_local_take_host_request(
    int *kind, int *arg, unsigned long long *request_id, unsigned long long *generation) {
  if (kind == nullptr || arg == nullptr || request_id == nullptr || generation == nullptr) return 0;
  LocalHostRequest request;
  if (!take_host_request(&request)) return 0;
  *kind = static_cast<int>(request.kind);
  *arg = request.arg;
  *request_id = static_cast<unsigned long long>(request.request_id);
  *generation = static_cast<unsigned long long>(request.generation);
  return 1;
}

// Extended take for the product host: the same FIFO entry plus the picker
// request it belongs to (0 when the kind carries none). The 4-argument export
// above keeps the compatibility shape.
__attribute__((visibility("default"))) int crprobe_host_local_take_host_request_ex(
    int *kind, int *arg, unsigned long long *request_id, unsigned long long *generation,
    unsigned long long *source_request) {
  if (kind == nullptr || arg == nullptr || request_id == nullptr || generation == nullptr ||
      source_request == nullptr) return 0;
  LocalHostRequest request;
  if (!take_host_request(&request)) return 0;
  *kind = static_cast<int>(request.kind);
  *arg = request.arg;
  *request_id = static_cast<unsigned long long>(request.request_id);
  *generation = static_cast<unsigned long long>(request.generation);
  *source_request = static_cast<unsigned long long>(request.source_request);
  return 1;
}

__attribute__((visibility("default"))) unsigned long long crprobe_host_local_host_request_pending(void) {
  return static_cast<unsigned long long>(host_request_pending());
}

// Ordering here is the picker's: the request ended without a ready, and the
// face must end its start state even if the host event FIFO is full.  The
// queue is the original state-store channel; the notify runs the drain now.
__attribute__((visibility("default"))) void crprobe_host_local_queue_battle_start_cancelled(void) {
  std::uint64_t request_id = 0;
  if (!queue_host_request(LocalHostRequestKind::battle_start_cancelled, 0, &request_id, nullptr)) {
    CRPROBE_LOGE("battle_start_cancelled host request queue full");
  }
  crprobe_notify_host_request_available();
}

// The deck the 30-frame boundary / AI button published. An empty string is a
// real publication (it clears the previous deck), so success is the copy result.
__attribute__((visibility("default"))) int crprobe_host_local_published_deck(char *out,
                                                                            std::size_t capacity) {
  if (out == nullptr || capacity == 0) return 0;
  const SceneState scene = scene_snapshot();
  const int written = std::snprintf(out, capacity, "%s", scene.published_deck.c_str());
  return written >= 0 && static_cast<std::size_t>(written) < capacity ? 1 : 0;
}

// Read-only owner generation the host compares a late rename request against.
__attribute__((visibility("default"))) unsigned long long crprobe_host_local_scene_generation(void) {
  return static_cast<unsigned long long>(scene_snapshot().generation);
}
}  // extern "C"

// Host-side consumption of the original onNativeBattleCreated commit
// (local_app_scene.inc:236-244). The product host receives the commit as the
// original callback and passes the announced generation here. The read is
// taken from the same session state the callback was made from, so the
// identity cannot drift; it returns the current state instead of waiting, and
// produces nothing.
BattleStartCommit session_battle_commit(std::uint64_t expected_generation) {
  BattleStartCommit commit;
  LockGuard lock;
  commit.generation = g_session.generation;
  if (expected_generation != 0 && expected_generation != g_session.generation) {
    commit.stale = true;
    commit.detail = "the announced generation is no longer the session generation";
    return commit;
  }
  if (g_session.running && g_session.native_controller && g_session.native_manager && g_session.native_world) {
    commit.committed = true;
    commit.controller = g_session.native_controller;
    commit.manager = g_session.native_manager;
    commit.world = g_session.native_world;
    commit.epoch = g_session.native_epoch;
    return commit;
  }
  if (g_session.home_requested) {
    commit.home_requested = true;
    commit.detail = "the frame pump asked for Home instead of starting the battle";
    return commit;
  }
  commit.pending = true;
  commit.detail = "the frame pump has not consumed the accepted fixture yet";
  return commit;
}
