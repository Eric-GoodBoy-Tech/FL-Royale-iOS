// The player publishes one immutable observation to both sides. Each side
// consumes its own ordered history and owns at most one outstanding request.
namespace {
struct BranchSample {
  int tick;
  std::string payload;
};
struct BranchRequest {
  int observed = -1;
  Task task;
  bool receipts = false;
};
struct BranchActor {
  BranchRequest request;
  std::deque<std::shared_ptr<const BranchSample>> samples;
};

struct ReplayBranch {
  void *controller = nullptr, *manager = nullptr, *hud = nullptr, *snapshot = nullptr;
  int start = 0, next = 0;
  BranchRequest opening;
  BranchActor actors[2];
  std::optional<ReviewPoint> latest;
  std::string choice = "null", plays;
  bool active = false, stopped = false, failed = false;
  bool can_advance() const {
    return active && !stopped && !failed &&
           actors[0].samples.size() < 2 && actors[1].samples.size() < 2;
  }
  ~ReplayBranch() { if (snapshot) native<void (*)(void *)>(0x70ECC0)(snapshot); }
};

std::unique_ptr<ReplayBranch> branch;

bool current_branch() {
  return branch && viewing.active() && field<void *>(viewing.owner, 0x20) == branch->controller &&
         field<void *>(branch->controller, 0x90) == branch->manager;
}

// Playback preloads all commands. At the pre-step boundary the queue already
// excludes consumed commands. Preserve replay order, including ties at tick.
void retain_submitted(void *queue, int tick, const unsigned *account = nullptr) {
  auto **items = field<void **>(queue, 8);
  auto &count = *reinterpret_cast<int *>(static_cast<char *>(queue) + 0x14);
  int kept = 0;
  for (int i = 0; i < count; ++i) {
    void *command = items[i];
    if (!command) continue;
    // t, not the execution tick t2. A one-seat handoff leaves the other
    // account's preloaded commands in their original order.
    if (field<int>(command, 0x10) <= tick ||
        (account && (field<unsigned>(command, 0x14) != account[0] ||
                     field<unsigned>(command, 0x18) != account[1]))) {
      items[kept++] = command;
      continue;
    }
    // Release exactly as the native queue reader does at 0x4898B4.
    using Release = void (*)(void *);
    field<const Release *>(command, 0)[0](command);
    field<const Release *>(command, 0)[2](command);
  }
  while (count > kept) items[--count] = nullptr;
}

bool receive(ReplayBranch &b, int side, int tick) {
  auto &job = b.active ? b.actors[side].request : b.opening;
  NSArray *reply = array(job.task->read());
  job.task.reset();
  if (!reply) return false;
  NSArray *commands = reply;
  if (!job.receipts) {
    if (reply.count != 3 || !array(reply[1]) || !array(reply[2])) return false;
    if (auto *score = number(reply[0])) {
      ReviewPoint point{job.observed, score.intValue};
      if (!decode_moves(array(reply[1]), point)) return false;
      b.latest = point;
    } else if (!b.active || reply[0] != [NSNull null]) return false;
    commands = array(reply[2]);
    if (!b.active) {
      auto *queue = field<void *>(b.manager, 0x38);
      if (!queue || !(b.snapshot = capture_return(b.manager))) return false;
      retain_submitted(queue, tick);
    }
  }
  job.receipts = commands.count != 0;
  if (job.receipts) {
    std::string receipts;
    for (id value in commands) {
      NSArray *row = array(value);
      if (row.count != 6) return false;
      for (id n in row) if (!number(n)) return false;
      const int owner = number(row[0]).intValue;
      const int delay = number(row[5]).intValue;
      if (owner < 0 || owner > 1 || (b.active && owner != side) ||
          delay <= 0 || delay > localstate::kLocalMaxDueAhead) return false;
      localstate::LocalAction request;
      request.hand = number(row[1]).intValue;
      request.expected_card = number(row[2]).intValue;
      request.ability = request.hand == -1;
      request.x = request.object_index = number(row[3]).intValue;
      request.y = request.secondary_index = number(row[4]).intValue;
      char receipt[768]{};
      // The current world validates the slot or caster. A stale decision
      // cannot invalidate the other side or silently change the first move.
      bool stale = false;
      const bool ok = submit_action(reinterpret_cast<std::uintptr_t>(b.manager), owner, request,
                                    tick, tick + delay, receipt, &stale);
      if (!ok && (!stale || !b.active)) return false;
      if (!receipts.empty()) receipts += ',';
      receipts += "[" + std::to_string(owner) + "," + (ok ? receipt : R"({"ok":false})") + "]";
    }
    job.task = predict(viewing.review->worker, "receipts", "[" + receipts + "]");
  } else if (!b.active) {
    b.next = b.start + 5;
    b.active = true;
    native<void (*)(void *, bool)>(0x128088)(b.hud, false);
  }
  return true;
}

void dispatch_sample(ReplayBranch &b, int side) {
  auto &actor = b.actors[side];
  if (actor.request.task || actor.samples.empty()) return;
  auto sample = actor.samples.front();
  actor.samples.pop_front();
  actor.request.observed = sample->tick;
  actor.request.task = predict(viewing.review->worker, "advance",
                       "[" + std::to_string(side) + "," + sample->payload + "]");
}

bool poll_decision(ReplayBranch &b) {
  auto &r = *viewing.review;
  if (b.failed || r.failed) return false;
  const bool playing = field<float>(b.controller, 0x74) > 0;
  // A native play tap can arrive while the opening is pending or after the result.
  if (playing && (!b.active || b.stopped))
    native<void (*)(void *, bool)>(0x128088)(b.hud, true);
  if (b.stopped || (b.active && !playing)) return true;
  const int tick = native<int (*)(void *)>(0x45624C)(b.manager);
  if (!b.active) {
    // Only takeover requires both first actions at exactly the selected tick.
    if (tick != b.start) return false;
    auto &opening = b.opening;
    if (opening.task) return !opening.task->ready.load() || receive(b, 0, tick);
    if (!r.covers(tick)) return !r.complete;
    std::string observation;
    if (!capture_branch(b.manager, r.generation, tick, observation)) return false;
    opening.observed = tick;
    opening.task = predict(r.worker, "start", "[" + observation + "," + b.choice + "]");
    return true;
  }
  for (int side : {0, 1}) {
    auto &actor = b.actors[side];
    if (actor.request.task && actor.request.task->ready.load() && !receive(b, side, tick)) return false;
    dispatch_sample(b, side);
  }
  return true;
}

void poll_branch() {
  if (!branch) return;
  if (!current_branch()) { exit_branch(false); return; }
  if (!poll_decision(*branch)) {
    CRPROBE_LOGE("replay branch failed at tick %d", branch->next);
    exit_branch(true);
  }
}
}  // namespace

bool can_branch() {
  return has_review() && viewing.review->initialized && !viewing.review->failed && !branch;
}

bool holds_battle_clock(const void *controller) {
  return branch && branch->controller == controller && current_branch() && !branch->can_advance();
}

bool in_branch() { return branch != nullptr; }

bool holds_branch_presentation(const void *controller) {
  return branch && branch->stopped && branch->controller == controller && current_branch();
}

bool start_branch(void *hud, const ReviewMove *choice) {
  if (!can_branch()) return false;
  auto *ctrl = field<void *>(viewing.owner, 0x20);
  auto *manager = ctrl ? field<void *>(ctrl, 0x90) : nullptr;
  if (!manager || !field<void *>(ctrl, 0x80)) return false;
  const int tick = native<int (*)(void *)>(0x45624C)(manager);
  auto review = viewing.review;
  if (tick < 0 || tick >= review->end_tick) return false;
  // AnalysisScope initialized only the detached world. Each takeover owns
  // a fresh live event window, including repeated forks at the same tick.
  if (!begin_observation(manager, review->generation)) return false;
  native<void (*)(void *, bool)>(0x128088)(hud, true);
  branch = std::make_unique<ReplayBranch>();
  branch->controller = ctrl;
  branch->manager = manager;
  branch->hud = hud;
  branch->start = branch->next = tick;
  if (choice) {
    char action[160];
    std::snprintf(action, sizeof(action), "[%d,%d,%d,%d,%d,%d,%d]", choice->card, choice->slot,
                  choice->x, choice->y, choice->form, choice->cost, choice->cell);
    branch->choice = action;
  }
  return true;
}

void exit_branch(bool restore) {
  if (!branch) return;
  if (restore && current_branch() && branch->snapshot) {
    auto &b = *branch;
    native<void (*)(void *, bool)>(0x128088)(b.hud, true);
    void *presenter = field<void *>(b.controller, 0x50);
    if (presenter) {
      const int now = native<int (*)(void *)>(0x45624C)(b.manager);
      const auto table = field<const std::uintptr_t *>(presenter, 0);
      reinterpret_cast<void (*)(void *, float)>(table[0x9E0 / 8])(presenter, (b.start - now) / 20.f);
    }
    native<void (*)(void *, void *)>(0x40DC6C)(b.controller, b.snapshot);
    void *restored = field<void *>(b.controller, 0x90);
    if (!restored || native<int (*)(void *)>(0x45624C)(restored) != b.start) {
      CRPROBE_LOGE("replay branch did not restore tick %d", b.start);
      localstate::session_request_home();
    } else {
      native<void (*)(void *)>(0x12893C)(b.hud);
      native<void (*)(void *, bool)>(0x1280FC)(b.hud, true);
    }
  }
  if (viewing.review) predict(viewing.review->worker, "exit", "null");
  branch.reset();
}

bool branch_step(void *manager, int tick) {
  if (!branch || manager != branch->manager || !current_branch()) return true;
  auto &b = *branch;
  // A single native clock update can reach the queue limit between ticks.
  if (!b.can_advance()) return false;
  if (tick < b.next) return true;
  std::string observation;
  if (tick != b.next || !capture_branch(manager, viewing.review->generation, tick, observation)) {
    b.failed = true;
    return false;
  }
  auto sample = std::make_shared<BranchSample>();
  sample->tick = tick;
  sample->payload = std::move(observation);
  sample->payload += ",[" + b.plays + "]";
  b.plays.clear();
  b.next += 5;
  // Alternate dispatch order on the single prediction queue.
  const int first = ((tick - b.start) / 5) % 2;
  for (int side : {first, 1 - first}) {
    b.actors[side].samples.push_back(sample);
    dispatch_sample(b, side);
  }
  return true;
}

void branch_advanced(void *manager) {
  if (!branch || branch->manager != manager || !branch->active || branch->stopped) return;
  auto *world = field<void *>(manager, 0xA8);
  if (world && field<unsigned char>(world, 0x1E0)) {
    branch->stopped = true;
    native<void (*)(void *, bool)>(0x128088)(branch->hud, true);
  }
}

namespace {
struct SimulationLog {
  void *manager = nullptr;
  bool failed = false;
  std::string plays;
};
WorldLocal<SimulationLog> simulation_log;

std::string command_record(void *command) {
  void *object = native<void *(*)(std::size_t)>(0x116ACC4)(0x50);
  if (!object) return {};
  native<void (*)(void *)>(0xE66E68)(object);
  native<void (*)(void *, void *)>(0x48A480)(object, command);
  auto json = write_native_json(object);
  reinterpret_cast<void (*)(void *)>(field<const std::uintptr_t *>(object, 0)[1])(object);
  return json;
}
}  // namespace

bool branch_recordable(void *command, void *queue, bool (*forward)(void *)) {
  const bool accepted = forward(command);
  if (!accepted || !queue) return accepted;
  void *manager = field<void *>(queue, 0x20);
  auto record = [&](auto &target) {
    auto json = command_record(command);
    if (json.empty()) { target.failed = true; return; }
    if (!target.plays.empty()) target.plays += ',';
    target.plays += json;
  };
  if (detached) {
    auto &log = simulation_log.get();
    if (manager && manager == log.manager) record(log);
  } else if (branch && branch->active && manager == branch->manager) {
    record(*branch);
  }
  return accepted;
}
