// ============================================================================
// Cold-clone research runner -- iOS body.
//

//   FL-Royale/research/snapshot_bootstrap_review/cold_clone_diagnostic.cpp
//     anonymous-namespace helpers                          :8-103
//     Run(const Api&, const Request&)                      :105-210
//     stub when the diagnostic flag is off                 :211-214
//   FL-Royale/research/snapshot_bootstrap_review/cold_clone_diagnostic.h
//     Code/Stage/Report/Api/Request contract               :10-91
//
// ORIGINAL CALL EDGE. tools/build.py:73-82 compiles cold_clone_diagnostic.cpp
// into the same probe library as cold_clone_adapter.inc, so
// run_cold_clone_on_frame reaches `firstlight::cold_clone::Run(api, request)`
// directly at cold_clone_adapter.inc:249 (non-LOCAL_APP branch). The port keeps
// the call through RunFn (run_on_frame -> g_runner) because the adapter body is
// shared with translation units that do not compile this runner; the static
// link edge is restored by bind_research_runner(), called once from the probe
// bootstrap before the first frame (probe_bootstrap.cpp, owner-update carrier
// block). An unbound runner still fails closed rather than fabricating a
// report.
//
// INCLUDED ONCE, textually, from src/probe/src/probe_cold_clone_adapter.inc
// (which is itself included inside `namespace crprobe` in
// probe_engine_bridge.cpp). This file opens `namespace cold_clone`.
//
// Platform: no engine address, no hook, no socket, no JNI. Every engine effect
// goes through the Request/Api contract the adapter fills, exactly as in the
// original, so the body is platform-independent and only its providers differ
// (Android g_game_state_* globals vs iOS located anchors).
// ============================================================================

namespace cold_clone {
#if defined(FIRSTLIGHT_ENABLE_COLD_CLONE_DIAGNOSTIC) && FIRSTLIGHT_ENABLE_COLD_CLONE_DIAGNOSTIC

namespace {

// cold_clone_diagnostic.cpp:9-11: one admitted attempt per process, and the
// payload bound the snapshot digest accepts.
constexpr std::uint32_t kRunnerMaxPayload = 32u * 1024u * 1024u;
std::atomic<bool> g_runner_attempted{false};

// :13-17 Read
template <class T>
bool runner_read(const Api &api, const void *object, std::size_t offset, T &value) {
  return object != nullptr &&
         api.copy_readable(static_cast<const std::uint8_t *>(object) + offset, &value, sizeof(value));
}

// :19-29 Graph
struct RunnerGraph {
  void *queue = nullptr;
  void *world = nullptr;
  void *objects = nullptr;
  void *players[2]{};
  void *decks[2]{};
  void *slots[2]{};
  void *hands[2]{};
  std::int32_t state = -1;
  std::int32_t manager_state = -1;
  std::uint8_t ready = 0;
};

// :31-40 Vector
bool runner_vector(const Api &api, void *object, std::size_t off, std::int32_t expected,
                   std::size_t element_size, void *&data) {
  std::int32_t capacity = -1, count = -1;
  if (!runner_read(api, object, off, data) || !runner_read(api, object, off + 8, capacity) ||
      !runner_read(api, object, off + 12, count) || !data || count != expected ||
      capacity < count || capacity > 32) return false;
  std::uint8_t scratch[8 * sizeof(void *)]{};
  return api.copy_readable(data, scratch, element_size * static_cast<std::size_t>(count));
}

// :42-60 Inspect
bool runner_inspect(const Api &api, void *manager, RunnerGraph &graph) {
  void *backref = nullptr;
  std::int32_t owners = -1;
  if (!runner_read(api, manager, 0x38, graph.queue) || !runner_read(api, manager, 0x40, graph.objects) ||
      !runner_read(api, manager, 0xa8, graph.world) || !graph.objects || !graph.world ||
      !runner_read(api, manager, 0x24, graph.manager_state) ||
      !runner_read(api, manager, 0x1ec, graph.ready) ||
      !runner_read(api, graph.queue, 0x20, backref) || backref != manager ||
      !runner_read(api, graph.world, 0x18, graph.state) ||
      !runner_read(api, graph.world, 0x60, owners) || owners != 2) return false;
  for (unsigned owner = 0; owner != 2; ++owner) {
    if (!runner_read(api, graph.world, 0xe0 + owner * sizeof(void *), graph.players[owner]) ||
        !runner_read(api, graph.world, 0x88 + owner * sizeof(void *), graph.decks[owner]) ||
        !runner_vector(api, graph.decks[owner], 0x20, 8, sizeof(void *), graph.slots[owner]) ||
        !runner_vector(api, graph.players[owner], 0x220, 4, sizeof(std::int32_t), graph.hands[owner]))
      return false;
  }
  return true;
}

// :62-70 Distinct: root-level mutable graph check, not exhaustive alias
// analysis (the original comment says the same).
bool runner_distinct(const RunnerGraph &a, const RunnerGraph &b) {
  const void *first[]{a.queue, a.world, a.objects, a.players[0], a.players[1], a.decks[0],
                      a.decks[1], a.slots[0], a.slots[1], a.hands[0], a.hands[1]};
  const void *second[]{b.queue, b.world, b.objects, b.players[0], b.players[1], b.decks[0],
                       b.decks[1], b.slots[0], b.slots[1], b.hands[0], b.hands[1]};
  for (const void *x : first)
    for (const void *y : second)
      if (x == y) return false;
  return true;
}

// :72-88 SnapshotDigest
bool runner_snapshot_digest(const Api &api, void *packet, std::uint32_t &bytes, std::uint64_t &digest) {
  std::int32_t count = -1;
  const std::uint8_t *data = nullptr;
  if (!runner_read(api, packet, 0x1c, count) || !runner_read(api, packet, 0x40, data) ||
      count < 3 || static_cast<std::uint32_t>(count) > kRunnerMaxPayload || !data) return false;
  bytes = static_cast<std::uint32_t>(count);
  digest = 1469598103934665603ULL;  // Matches current probe diagnostic digest.
  std::uint8_t block[1024]{};
  for (std::uint32_t offset = 0; offset < bytes;) {
    const std::size_t size = bytes - offset < sizeof(block) ? bytes - offset : sizeof(block);
    if (!api.copy_readable(data + offset, block, size)) return false;
    for (std::size_t i = 0; i < size; ++i) {
      digest ^= block[i];
      digest *= 1099511628211ULL;
    }
    offset += static_cast<std::uint32_t>(size);
  }
  return true;
}

// :90-103 Owned
struct RunnerOwned {
  const Api &api;
  void *source = nullptr;
  void *destination = nullptr;
  void *packet = nullptr;
  void *verify = nullptr;
  void DropManager(void *&manager) {
    if (!manager) return;
    api.destroy(manager);
    api.destroy_base(manager);
    api.deallocate(manager);
    manager = nullptr;
  }
  void DropPacket(void *&wrapper) {
    if (wrapper) {
      api.delete_snapshot(wrapper);
      wrapper = nullptr;
    }
  }
  void Cleanup() {
    DropPacket(verify);
    DropPacket(packet);
    DropManager(destination);
    DropManager(source);
  }
};

}  // namespace

// ---------------------------------------------------------------------------
// cold_clone_diagnostic.cpp:105-210 Run
//
// The stage/checkpoint order, the one-shot admission, every failure code and
// the cleanup set are kept exactly; the only substitutions are the Api
// providers the adapter fills (located iOS anchors instead of the Android
// g_game_state_* globals). `request.steps_after_source_release` is bounded to
// 20 by the caller (cold_clone_adapter.inc) and re-checked here, as in :117.
// ---------------------------------------------------------------------------
Report Run(const Api &api, const Request &request) {
  Report report;
  if (!request.enabled) return report;
  if (!api.isolated || !api.copy_readable || !api.allocate || !api.construct || !api.setup ||
      !api.original_load || !api.destroy || !api.destroy_base || !api.deallocate ||
      !api.snapshot || !api.delete_snapshot || !api.flip_read || !api.rewind_read ||
      !api.read_byte || !api.read_boolean || !api.read_header || !api.read_body ||
      !api.tick || !api.original_step || !api.semantic_digest || !request.context_a ||
      !request.context_b || !request.parsed_match_json || request.steps_after_source_release > 20 ||
      (request.exercise_commands && !api.exercise_commands)) {
    report.code = Code::InvalidApi;
    return report;
  }
  if (!api.isolated()) {
    report.code = Code::IsolationLost;
    return report;
  }
  if (g_runner_attempted.exchange(true)) {
    report.code = Code::AlreadyAttempted;
    return report;
  }
  report.code = Code::Running;
  RunnerOwned owned{api};
  const auto checkpoint = [&](Stage stage) {
    report.stage = stage;
    if (api.progress) api.progress(report);
    return api.isolated();
  };
  const auto fail = [&](Code code) {
    report.code = code;
    // Report the first failed stage before any potentially faulting destructor.
    if (api.progress) api.progress(report);
    owned.Cleanup();
    report.cleaned_up = true;
    return report;
  };
  owned.source = api.allocate(0x230);
  if (!owned.source) return fail(Code::AllocationFailed);
  api.construct(owned.source, 1, request.context_a, request.context_b, 0);
  if (!checkpoint(Stage::SourceConstructed)) return fail(Code::IsolationLost);
  api.setup(owned.source, 1);
  api.original_load(owned.source, request.parsed_match_json, nullptr, nullptr);
  if (!checkpoint(Stage::SourceLoaded)) return fail(Code::IsolationLost);
  RunnerGraph source;
  std::uint64_t source_semantic = 0;
  report.source_tick = api.tick(owned.source);
  if (report.source_tick != 0 || !runner_inspect(api, owned.source, source) || source.state != 3 ||
      !api.semantic_digest(owned.source, &source_semantic))
    return fail(Code::SourceInvalid);
  report.source_manager_state = source.manager_state;
  report.world_state = source.state;
  api.snapshot(owned.source, &owned.packet);
  if (!runner_snapshot_digest(api, owned.packet, report.payload_bytes, report.source_digest))
    return fail(Code::SnapshotInvalid);
  if (!checkpoint(Stage::SnapshotWritten)) return fail(Code::IsolationLost);
  void *const stream = static_cast<std::uint8_t *>(owned.packet) + 8;
  api.flip_read(stream);
  owned.destination = api.allocate(0x230);
  if (!owned.destination) return fail(Code::AllocationFailed);
  api.construct(owned.destination, 1, request.context_a, request.context_b, 0);
  void *cold_world = nullptr;
  void *cold_location = nullptr;
  if (!runner_read(api, owned.destination, 0xa8, cold_world) || !cold_world ||
      !runner_read(api, cold_world, 0x10, cold_location) || cold_location)
    return fail(Code::DestinationNotCold);
  if (!checkpoint(Stage::DestinationConstructed)) return fail(Code::IsolationLost);
  api.rewind_read(stream);
  if ((api.read_byte(stream) & 255) != 0 || (api.read_byte(stream) & 255) != 0 ||
      (api.read_boolean(stream) & 1) == 0)
    return fail(Code::StreamInvalid);
  api.read_header(owned.destination, stream);
  if (!checkpoint(Stage::HeaderRead)) return fail(Code::IsolationLost);
  api.read_body(owned.destination, stream, 1, nullptr);
  if (!checkpoint(Stage::BodyRead)) return fail(Code::IsolationLost);
  if (!runner_read(api, stream, 0x14, report.consumed_bytes) ||
      !runner_read(api, stream, 0x1c, report.stream_aux_1c) ||
      report.consumed_bytes != static_cast<std::int32_t>(report.payload_bytes))
    return fail(Code::StreamInvalid);
  RunnerGraph destination;
  report.restored_tick = api.tick(owned.destination);
  if (!runner_inspect(api, owned.destination, destination) || !(destination.ready & 1) ||
      destination.state != source.state || report.restored_tick != report.source_tick)
    return fail(Code::RestoredGraphInvalid);
  report.restored_manager_state = destination.manager_state;
  if (!runner_distinct(source, destination)) return fail(Code::MutableAlias);
  std::uint64_t restored_semantic = 0;
  api.snapshot(owned.destination, &owned.verify);
  std::uint32_t restored_bytes = 0;
  if (!runner_snapshot_digest(api, owned.verify, restored_bytes, report.restored_digest) ||
      restored_bytes != report.payload_bytes || report.restored_digest != report.source_digest ||
      !api.semantic_digest(owned.destination, &restored_semantic) || restored_semantic != source_semantic)
    return fail(Code::StateMismatch);
  if (!checkpoint(Stage::Compared)) return fail(Code::IsolationLost);
  owned.DropPacket(owned.verify);
  owned.DropPacket(owned.packet);
  owned.DropManager(owned.source);
  report.source_destroyed = true;
  if (!checkpoint(Stage::SourceDestroyed)) return fail(Code::IsolationLost);
  RunnerGraph surviving;
  if (!runner_inspect(api, owned.destination, surviving) ||
      !api.semantic_digest(owned.destination, &restored_semantic) || restored_semantic != source_semantic)
    return fail(Code::SourceReleaseMismatch);
  for (std::uint32_t step = 0; step < request.steps_after_source_release; ++step) {
    if (!api.isolated()) return fail(Code::IsolationLost);
    api.original_step(owned.destination);
    if (api.tick(owned.destination) != report.source_tick + static_cast<std::int32_t>(step) + 1 ||
        !runner_inspect(api, owned.destination, surviving))
      return fail(Code::StepMismatch);
  }
  if (request.exercise_commands && !api.exercise_commands(owned.destination))
    return fail(Code::CommandMismatch);
  report.final_tick = api.tick(owned.destination);
  if (!checkpoint(Stage::Stepped)) return fail(Code::IsolationLost);
  if (!checkpoint(Stage::Cleanup)) return fail(Code::IsolationLost);
  owned.Cleanup();
  report.cleaned_up = true;
  report.stage = Stage::Finished;
  report.code = Code::Passed;
  if (api.progress) api.progress(report);
  return report;
}

#else

// cold_clone_diagnostic.cpp:211-214: with the diagnostic flag off the original
// still links a Run that reports the default (Disabled) report. Both build
// shapes define the flag today (src/probe/build.sh), so this branch is the
// original's fail-closed shape, not a port omission.
Report Run(const Api &, const Request &) { return {}; }

#endif

// The static link edge cold_clone_diagnostic.cpp has in the original binary:
// the adapter's RunFn slot receives this in-image body once, at bootstrap,
// before the first owner frame. bind_runner refuses a different second runner,
// so the one-shot admission owner cannot be replaced silently.
bool bind_research_runner() { return bind_runner(&Run); }

}  // namespace cold_clone
