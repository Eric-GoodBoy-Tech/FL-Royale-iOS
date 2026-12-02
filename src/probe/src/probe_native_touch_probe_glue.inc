// Integration shim for cr_replay_probe.cpp -> probe_engine_bridge.cpp.
//
// Android counterpart: native_runner/probe/native_touch_probe_glue.inc, which
// cr_replay_probe.cpp includes immediately after native_replay_runner_hook()
// and before install_inline_hook().  On iOS the same five units live in the
// engine bridge, so this file must be included from probe_engine_bridge.cpp
// inside `namespace crprobe {`, after probe_engine_bridge.h / probe_native_touch.h
// and after the status helpers it mirrors.  It intentionally uses the same names
// as the Android glue so the two ports can be diffed line by line.
//
// G-10: probe_engine_bridge.cpp includes this file (D1 landed), so the bodies
// below are compiled into the product dylib.  The install wrapper is defined
// once in probe_engine_bridge.cpp next to bind_probe_native_touch(); it binds
// the three callbacks below, so there is no second install path here.
//
// Required prior includes (android glue relies on the includer for the same
// set): probe_engine_bridge.h, probe_native_touch.h, <cstddef>, <cstdint>,
// <cstdio>, <cstring>.
//
// The callbacks/formatter are `inline`: the bridge includes this file into its
// own TU, so no external symbol is needed for them.

// ---------------------------------------------------------------------------

//
// Android native_touch_probe_glue.inc:8-26
//   runner mode must be NativeRender, submitted != 0, loaded == submitted,
//   manager != nullptr, tick >= 0 and the ReplayBattleController must not be
//   finalized (its result screen still owns a readable manager).
//
// Each condition reads its real ported producer, not a substitute:
//   mode       -> probe_native_render_mode() (configure-native flips
//                 NativeRender at probe_engine_bridge.cpp:3739; configure
//                 flips Headless again at :2847).
//   sequences  -> g_native_render_submitted_sequence, published when the stock
//                 replay setter consumes the queued JSON (crprobe_native_render_frame_tick
//                 :20509), and g_native_render_loaded_sequence, published by
//                 the stock ReplayBattleController lifecycle body at state 8
//                 (:20565).
//   manager    -> g_native_render_manager, captured by the stock load hook
//                 (:20812).
//   tick       -> g_native_render_tick, an int32 atomic published after every
//                 stock step (probe_native_render_publish_step :7376).
//   finalized  -> read_battle_result(read_field(manager, kManagerWorldFieldOffset,

//
// A cold/local player scene is RunnerMode::Headless: its owner is published
// through g_match, never through the native lane, so it fails the mode gate and
// its touches pass through to the stock UI exactly as in the reference.
// Gating on a published match instead would hand the local scene's taps to the
// replay hit boxes over a live stock HUD.
//
// Call site: NativeTouchBindings::is_ready, bound by
// install_probe_native_touch() and bind_probe_native_touch() in
// probe_engine_bridge.cpp, and invoked from native_touch_event through
// native_render_ready on every real UIKit touch (probe_native_touch.cpp:48-51
// -> :252).  Lifecycle: per event, stateless; the finalized guard is what keeps
// result-screen taps out of the conduit.
// ---------------------------------------------------------------------------
inline bool probe_native_touch_ready(void *) {
  if (!probe_native_render_mode()) return false;
  const std::uint64_t submitted = g_native_render_submitted_sequence.load(std::memory_order_acquire);
  const std::uint64_t loaded = g_native_render_loaded_sequence.load(std::memory_order_acquire);
  const std::uint64_t manager = g_native_render_manager.load(std::memory_order_acquire);
  if (submitted == 0 || loaded != submitted || manager == 0 ||
      g_native_render_tick.load(std::memory_order_acquire) < 0) {
    return false;
  }
  // A finalized ReplayBattleController still owns a readable manager while its
  // result screen is visible.  Do not steal result-screen taps merely because
  // the native lane remains loaded.
  std::uint64_t world = 0;
  BattleResultRead result = {};
  const bool readable =
      read_field(manager, kAnchorManagerWorld, 8, &world, nullptr) && read_battle_result(world, &result);
  return !readable || !result.finalized;
}

// ---------------------------------------------------------------------------

//
// Android native_touch_probe_glue.inc:28-30 returns the loaded sequence, the
// exact token readiness accepts above.  The selection is scoped to this value,
// so it cannot leak into the next native load; returning the published match
// generation instead would name a different owner than the ready lane and
// invalidate every captured gesture between two touches of the same match.
// ---------------------------------------------------------------------------
inline std::uint64_t probe_native_touch_generation(void *) {
  return g_native_render_loaded_sequence.load(std::memory_order_acquire);
}

// ---------------------------------------------------------------------------

//
// Android native_touch_probe_glue.inc:33-65 resolves+formats the ct=86 command
// at current_tick+2 (format_deploy_command adds kLiveCommandAgeTicks=20 inside
// the JSON), writes the ONE native command mailbox and returns without waiting
// on the touch thread.
//
// The iOS body is the same shape on the same lane: it reads g_native_render_manager
// / the submitted+loaded pair / g_native_render_tick (the producers readiness
// accepts) and writes g_pending_native_command_sequence +
// g_pending_native_command_json under g_native_render_mutex.  That is the stock
// drain's mailbox: probe_native_render_process_pending_command is entered from
// the controller full/alternate update bodies (probe_engine_bridge.cpp:20594 /
// :20702, Android :8387/:8476) and from the native step branch (Android :8666,
// port :7549).
// The engine parse/append runs there, never on the UIKit delivery thread.
// ---------------------------------------------------------------------------
//
// Call site: NativeTouchBindings::submit_hand_action, bound by
// install_probe_native_touch() / bind_probe_native_touch() in
// probe_engine_bridge.cpp and invoked from the real UIKit arena-tap path
// (native_touch_event -> probe_native_touch.cpp:343-345).  Lifecycle: a
// queue-time admission under the native lane mutex; the drain consumes the
// sequence on the step thread and the next load retires a superseded command.
// ---------------------------------------------------------------------------
inline bool probe_submit_native_touch_hand_action(void *, std::int32_t owner, std::int32_t hand_index,
                                                  std::int32_t world_x, std::int32_t world_y) {
  constexpr std::int32_t kTouchCommandDelayTicks = 2;
  char command_json[768] = {};

  pthread_mutex_lock(&g_native_render_mutex);
  const std::uint64_t manager = g_native_render_manager.load(std::memory_order_acquire);
  const std::uint64_t submitted = g_native_render_submitted_sequence.load(std::memory_order_acquire);
  const bool ready = probe_native_render_mode() && submitted != 0 &&
                     g_native_render_loaded_sequence.load(std::memory_order_acquire) == submitted &&
                     manager != 0;
  const std::int32_t current_tick = g_native_render_tick.load(std::memory_order_acquire);

  // Never wait on the UIKit delivery thread.  If a host action currently
  // occupies the one-command mailbox, reject this click and leave its card
  // selected so the user can tap the arena again.
  const bool mailbox_available = g_pending_native_command_sequence == g_processed_native_command_sequence;
  ProbeDeployRequest request = {};
  const bool resolved =
      ready && mailbox_available && current_tick >= 0 &&
      current_tick <= INT32_MAX - kTouchCommandDelayTicks &&
      probe_resolve_hand_request(manager, owner, hand_index, world_x, world_y, &request, nullptr);
  const bool formatted = resolved && probe_format_deploy(request, current_tick + kTouchCommandDelayTicks,
                                                         command_json, sizeof(command_json));

  if (formatted) {
    ++g_pending_native_command_sequence;
    std::memcpy(g_pending_native_command_json, command_json, std::strlen(command_json) + 1);
    g_last_native_injection_succeeded = false;
    pthread_cond_broadcast(&g_native_render_cond);
  }
  pthread_mutex_unlock(&g_native_render_mutex);
  return formatted;
}

// ---------------------------------------------------------------------------

//
// Android native_touch_probe_glue.inc:67-73 fills the bindings and calls
// install_native_touch_interceptor(libg_base), returning the real install
// status (cr_replay_probe.cpp:9282-9283 folds it into success).  iOS has no
// libg base for a UIKit anchor: install_native_touch_interceptor() binds the
// callbacks and arms -[UIApplication sendEvent:].
//
// G-10 reconciliation: the single definition is install_probe_native_touch()
// in probe_engine_bridge.cpp (bound to probe_native_touch_ready /
// probe_native_touch_generation / probe_submit_native_touch_hand_action below).
// This fragment deliberately defines no second wrapper, so nm has one
// definition and there is one install path (probe_bootstrap.cpp bootstrap_once
// -> crprobe::install_probe_native_touch).
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

//
// Android native_touch_probe_glue.inc:75-89.  Field-for-field identical,
// including the Android mode string "native-render-touch" (the bridge's
// native-touch-status branch now calls this formatter directly).
// ---------------------------------------------------------------------------
//
// Call site: the live native-touch-status verb
// (engine_native_touch_json in probe_engine_bridge.cpp) calls this formatter
// directly, so the reply carries the Android mode string field for field.
inline bool format_probe_native_touch_status(char *response, std::size_t response_size) {
  if (response == nullptr || response_size == 0) {
    return false;
  }
  const NativeTouchSelectionSnapshot selection = native_touch_selection_snapshot();
  const int written = std::snprintf(
      response, response_size,
      "{\"ok\":true,\"mode\":\"native-render-touch\","
      "\"selectedOwner\":%d,\"selectedHandIndex\":%d,"
      "\"selectionRevision\":%llu,\"generation\":%llu,"
      "\"gestureCaptured\":%s}",
      selection.owner, selection.hand_index, static_cast<unsigned long long>(selection.revision),
      static_cast<unsigned long long>(selection.generation), selection.gesture_captured ? "true" : "false");
  return written > 0 && static_cast<std::size_t>(written) < response_size;
}

// Conduit diagnostics: not an Android unit.  Separate from the parity status
// above so the parity JSON keeps exactly the Android field set; this one is the
// evidence surface for the UIKit install/hook/forward counters.
inline bool format_probe_native_touch_conduit_status(char *response, std::size_t response_size) {
  if (response == nullptr || response_size == 0) {
    return false;
  }
  const NativeTouchConduitStats stats = native_touch_conduit_stats();
  const int written = std::snprintf(
      response, response_size,
      "{\"ok\":true,\"stockPlayerInput\":%s,\"installed\":%s,\"installAttempts\":%llu,\"installFailures\":%llu,"
      "\"events\":%llu,\"touches\":%llu,\"consumed\":%llu,\"forwarded\":%llu,"
      "\"suppressedEvents\":%llu,\"unmappedTouches\":%llu}",
      g_stock_player_touch_active.load(std::memory_order_acquire) ? "true" : "false",
      native_touch_hook_installed() ? "true" : "false",
      static_cast<unsigned long long>(stats.install_attempts),
      static_cast<unsigned long long>(stats.install_failures), static_cast<unsigned long long>(stats.events),
      static_cast<unsigned long long>(stats.touches), static_cast<unsigned long long>(stats.consumed),
      static_cast<unsigned long long>(stats.forwarded), static_cast<unsigned long long>(stats.suppressed_events),
      static_cast<unsigned long long>(stats.unmapped_touches));
  return written > 0 && static_cast<std::size_t>(written) < response_size;
}
