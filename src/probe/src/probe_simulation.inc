// Included in the native replay translation unit. No UIView, controller,
// player clock, or review backend is retained by an independent world.
namespace crprobe::simulation {
namespace {

class IndependentWorld final : public World {
  bool retired = false;
  mutable int observed = -1;
  mutable Frame frame;

 public:
  Seats preloaded = Seats::both;
  replay::AnalysisWorld state;
  const std::uint32_t generation = replay::next_generation();

  int tick() const override {
    replay::AnalysisScope scope(state.context);
    return state.current_tick();
  }

  bool terminal() const override {
    replay::AnalysisScope scope(state.context);
    return state.ended();
  }

  bool save(Snapshot &out) const override {
    replay::AnalysisScope scope(state.context);
    return !retired && capture(state.manager, preloaded, out);
  }

  bool observe(Frame &out) const override {
    if (retired) return false;
    replay::AnalysisScope scope(state.context);
    auto &log = replay::simulation_log.get();
    if (log.failed) return false;
    const int now = state.current_tick();
    if (observed != now) {
      if (!replay::capture_branch(state.manager, generation, now, frame.observation)) return false;
      frame.tick = observed = now;
      frame.terminal = state.ended();
      frame.combat_bound = state.context.combat_bound;
    }
    out = frame;
    return true;
  }

  bool read_plays(PlayCursor &reader, std::string &out) const override {
    if (retired || (reader.generation && reader.generation != generation)) return false;
    replay::AnalysisScope scope(state.context);
    const auto &log = replay::simulation_log.get();
    const auto &plays = log.plays;
    if (log.failed || reader.offset > plays.size()) return false;
    auto start = reader.offset;
    if (start && start < plays.size()) {
      if (plays[start] != ',') return false;
      ++start;
    }
    out = "[";
    out.append(plays, start, std::string::npos);
    out += "]";
    reader = {generation, plays.size()};
    return true;
  }

  bool release_preload(Seats seats) override {
    const auto mask = static_cast<unsigned>(seats);
    if (retired || terminal() || mask > 3) return false;
    const int now = tick();
    const unsigned trim = mask & static_cast<unsigned>(preloaded);
    if (trim) {
      replay::AnalysisScope scope(state.context);
      auto *queue = replay::field<void *>(state.manager, 0x38);
      if (!queue) return false;
      if (trim == 3) {
        replay::retain_submitted(queue, now);
      } else {
        const auto world = replay::field<std::uint64_t>(state.manager, 0xA8);
        ObservedPlayerStateView player{}, peer{};
        const int seat = trim == 1 ? 0 : 1;
        if (!world || !probe_read_observed_player(world, seat, &player) ||
            !probe_read_observed_player(world, 1 - seat, &peer) ||
            (player.account_id_high == peer.account_id_high &&
             player.account_id_low == peer.account_id_low)) return false;
        const unsigned account[] = {player.account_id_high, player.account_id_low};
        replay::retain_submitted(queue, now, account);
      }
      preloaded = static_cast<Seats>(static_cast<unsigned>(preloaded) & ~trim);
    }
    return true;
  }

  Receipt submit(int seat, const Action &move) override {
    Receipt result{Receipt::rejected, R"({"ok":false})"};
    if (retired || terminal() || seat < 0 || seat > 1 ||
        (static_cast<unsigned>(preloaded) & (1u << seat))) return result;
    const int now = tick();
    if (move.delay <= 0 || move.delay > localstate::kLocalMaxDueAhead ||
        now > INT_MAX - move.delay || move.hand < -1) return result;
    localstate::LocalAction request;
    request.hand = move.hand;
    request.expected_card = move.expected_card;
    request.ability = move.hand == -1;
    request.x = request.object_index = move.x;
    request.y = request.secondary_index = move.y;
    char response[768]{};
    bool stale = false;
    replay::AnalysisScope scope(state.context);
    if (replay::submit_action(reinterpret_cast<std::uintptr_t>(state.manager), seat,
                              request, now, now + move.delay, response, &stale))
      return {Receipt::accepted, response};
    if (stale) result.status = Receipt::stale;
    return result;
  }

  bool step() override {
    if (retired || terminal()) return false;
    replay::AnalysisScope scope(state.context);
    const int now = state.current_tick();
    if (now == INT_MAX || !state.step_once(now)) retired = true;
    return !retired;
  }
};

}  // namespace

bool World::capture(void *manager, Seats preloaded, Snapshot &out) {
  if (!manager || !replay::image || static_cast<unsigned>(preloaded) > 3) return false;
  const int now = replay::native<int (*)(void *)>(0x45624C)(manager);
  if (now < 0) return false;
  std::unique_ptr<void, void (*)(void *)> packet(
      replay::capture_return(manager), replay::native<void (*)(void *)>(0x70ECC0));
  if (!packet) return false;
  const auto view = replay::snapshot_bytes(packet.get());
  if (!view.data || view.size < 3 || view.data[0] != 0) return false;
  out = Snapshot{now, {view.data, view.data + view.size}, preloaded};
  return true;
}

std::unique_ptr<World> World::restore(const Snapshot &snapshot) {
  if (static_cast<unsigned>(snapshot.preloaded) > 3) return {};
  if (!replay::image || snapshot.tick < 0 || snapshot.bytes.size() > INT_MAX) return {};
  auto w = std::make_unique<IndependentWorld>();
  replay::AnalysisScope scope(w->state.context);
  w->preloaded = snapshot.preloaded;
  if (!w->state.decode({snapshot.bytes.data(), static_cast<int>(snapshot.bytes.size())},
                       snapshot.tick, w->generation)) return {};
  replay::simulation_log.get().manager = w->state.manager;
  return w;
}

std::unique_ptr<World> World::fork_current(void *manager, Seats preloaded) {
  Snapshot s;
  return capture(manager, preloaded, s) ? restore(s) : nullptr;
}

std::unique_ptr<World> World::open(const std::string &body, const std::string &summary) {
  if (!replay::image) return {};
  auto w = std::make_unique<IndependentWorld>();
  replay::AnalysisScope scope(w->state.context);
  if (!w->state.open(body, summary, w->generation) || w->state.current_tick() != 0) return {};
  replay::simulation_log.get().manager = w->state.manager;
  return w;
}

Check check_continuation(const std::string &body, const std::string &summary,
                         int start, int through) {
  auto line = World::open(body, summary);
  if (!line) return {Check::open_failed, 0};
  if (start < 0 || through < start) return {Check::step_failed, line->tick()};
  while (line->tick() < start)
    if (!line->step()) return {Check::step_failed, line->tick()};
  Snapshot expected, actual;
  if (!line->save(expected)) return {Check::snapshot_failed, start};
  auto copy = World::restore(expected);
  if (!copy) return {Check::restore_failed, start};
  for (;;) {
    const int now = line->tick();
    if (!copy->save(actual)) return {Check::snapshot_failed, now};
    if (actual.tick != expected.tick || actual.bytes != expected.bytes ||
        line->terminal() != copy->terminal()) return {Check::different, now};
    if (now == through || line->terminal()) return {Check::matched, now};
    if (!line->step() || !copy->step()) return {Check::step_failed, now + 1};
    if (!line->save(expected)) return {Check::snapshot_failed, now + 1};
  }
}
}  // namespace crprobe::simulation
