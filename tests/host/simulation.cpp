// The host owns the fake GameState only. The code under test owns the
// lifecycle, restoration stream, handoff, request order and scheduling.
#include "probe_review_scope.h"
#include "probe_simulation.h"
#include "probe_rollout.h"
#include "probe_local_session.h"
#include <cassert>
#include <climits>
#include <cstring>

namespace crprobe {
struct ObservedPlayerStateView {
  unsigned account_id_high, account_id_low;
};
bool probe_read_observed_player(std::uint64_t, int seat, ObservedPlayerStateView *out) {
  *out = {0, unsigned(seat + 1)};
  return true;
}
namespace replay {
int image = 1, live = 0, packets = 0, reads = 0;
using Release = void (*)(void *);
const Release releases[] = {[](void*) {}, nullptr, [](void*) {}};
struct Command { const Release *table = releases; int flags = 0, due = 0, t = 0; unsigned hi = 0, lo = 0; };
struct Queue { void *pad = nullptr; void **items; int capacity = 8, count = 0; void *pad2 = nullptr; void *manager = nullptr; };
struct Scene { char pad[0x1e0]{}; unsigned char done = 0; };
struct Manager {
  char pad[0x38]{};
  Queue *queue = &owned;
  char gap[0x68]{};
  Scene *scene = &ownedScene;
  Scene ownedScene;
  Queue owned;
  Command commands[8];
  int allocated = 0;
  void *items[8];
  int tick = 0, value = 0;
  Manager() { ++live; owned.items = items; owned.manager = this; }
  ~Manager() { --live; }
  void append(int t, int due, unsigned seat) {
    auto i = owned.count++;
    assert(i < 8 && allocated < 8);
    commands[allocated] = {releases, 0, due, t, 0, seat};
    items[i] = &commands[allocated++];
  }
};
static_assert(offsetof(Manager, scene) == 0xa8 && offsetof(Command, lo) == 0x18);
struct Buffer { char pad[0x38]{}; unsigned char *data; int size; };
struct Packet { void *header; Buffer stream; };
struct Read { void **table; unsigned char data[64]; };
void *methods[44]{};
struct Log { void *manager = nullptr; bool failed = false; std::string plays; };
WorldLocal<Log> simulation_log;
WorldLocal<int> events;
struct Visible : Log { bool active = false; };
Visible visible;
Visible *branch = &visible;
std::string command_record(void *p) { return std::to_string(static_cast<Command*>(p)->lo); }
bool branch_recordable(void*,void*,bool (*)(void*));
bool eta_bind_analysis_world(void*, unsigned) { return false; }
bool begin_observation(void*, unsigned) { assert(detached); events.get() = 0; return true; }
bool capture_branch(void *ptr, unsigned, int tick, std::string &out) {
  auto &m = *static_cast<Manager*>(ptr);
  assert(detached && tick == m.tick);
  out = std::to_string(m.value) + "/" + std::to_string(events.get());
  return true;
}
bool submit_action(std::uintptr_t address, int seat, const localstate::LocalAction &a,
                   int tick, int due, char (&receipt)[768], bool *stale) {
  auto *m = reinterpret_cast<Manager*>(address);
  assert(detached && simulation_log.get().manager == m && m->tick == tick);
  if (a.expected_card == 999) { *stale = true; return false; }
  m->append(due - (a.ability ? 2 : 21), due, seat + 1);
  std::strcpy(receipt, R"({"ok":true})");
  return true;
}
void *capture_return(void *ptr) {
  auto &m = *static_cast<Manager*>(ptr);
  auto *packet = new Packet{};
  auto *p = &packet->stream;
  ++packets;
  p->data = new unsigned char[64]{0, 1, 1, (unsigned char)m.tick, (unsigned char)m.value,
                                   (unsigned char)m.owned.count};
  p->size = 6;
  for (int i = 0; i < m.owned.count; ++i) {
    auto &c = *static_cast<Command*>(m.items[i]);
    p->data[p->size++] = c.t;
    p->data[p->size++] = c.due;
    p->data[p->size++] = c.lo;
  }
  return packet;
}
void *analysis_root(const char *s) { return const_cast<char*>(s); }
void release_analysis_root(void*) {}
struct Controller {
  char pad[0x170]{};
  void *entries;
  int capacity, count;
  void *received = nullptr;
};
template<class T> T native(int offset) {
  switch (offset) {
    case 0x40EAE8: return (T)(void*)+[](void *p){return static_cast<Controller*>(p)->count;};
    case 0x40EB14: return (T)(void*)+[](void *p,int i){
      auto *table = static_cast<char*>(static_cast<Controller*>(p)->entries);
      return *reinterpret_cast<int*>(table + i*16);
    };
    case 0x40C65C: return (T)(void*)+[](void *p,int t){
      auto &ctrl = *static_cast<Controller*>(p);
      auto *table = static_cast<char*>(ctrl.entries);
      assert(!detached);
      for (int i = ctrl.count-1; i >= 0; --i) {
        if (*reinterpret_cast<int*>(table+i*16) > t) continue;
        ctrl.received = *reinterpret_cast<void**>(table+i*16+8);
        return;
      }
      std::abort();
    };
    case 0x89390: case 0x5B8204: return (T)(void*)+[]()->void*{return nullptr;};
    case 0x116ACC4: return (T)(void*)+[](size_t)->void*{return new Manager;};
    case 0x711078: return (T)(void*)+[](void*,int,void*,void*,int){};
    case 0x710F90: case 0x460EDC: return (T)(void*)+[](void*,int){};
    case 0x711808: return (T)(void*)+[](void*,void*,void*,void*){};
    case 0x1A7C0: return (T)(void*)+[]{return false;};
    case 0x45624C: return (T)(void*)+[](void *p){return static_cast<Manager*>(p)->tick;};
    case 0x71107C: case 0x1BE824: return (T)(void*)+[](void*){};
    case 0x116AC88: return (T)(void*)+[](void *p){assert(detached); delete static_cast<Manager*>(p);};
    case 0x70ECC0: return (T)(void*)+[](void *p){auto *s = static_cast<Packet*>(p); delete[] s->stream.data; delete s; --packets;};
    case 0x1C65B8: return (T)(void*)+[](void *p)->void*{return &static_cast<Packet*>(p)->stream;};
    case 0xE62274: return (T)(void*)+[](void *p){return static_cast<Buffer*>(p)->size;};
    case 0xE61E80: return (T)(void*)+[](void *p,const void *src,int n){
      auto *s = new (p) Read{};
      s->table = methods;
      methods[0x150/8] = (void*)+[](void*){return 0;};
      methods[0xE0/8] = (void*)+[](void *v){return int(static_cast<Read*>(v)->data[2]);};
      assert(n <= 64);
      std::memcpy(s->data, src, n);
      ++reads;
    };
    case 0x712C44: return (T)(void*)+[](void*,void*){};
    case 0x712D5C: return (T)(void*)+[](void *p,void *stream,int pending,void*){
      assert(pending == 1);
      auto &m = *static_cast<Manager*>(p);
      auto *data = static_cast<Read*>(stream)->data;
      m.tick = data[3]; m.value = data[4];
      for (int i = 0; i < data[5]; ++i)
        m.append(data[6+3*i], data[7+3*i], data[8+3*i]);
    };
    case 0xE634C4: return (T)(void*)+[](void*){};
    case 0xE62098: return (T)(void*)+[](void*){--reads;};
    case 0x711BAC: return (T)(void*)+[](void *p)->std::uint64_t{
      auto &m = *static_cast<Manager*>(p);
      assert(detached);
      ++m.tick;
      auto &q = m.owned;
      int keep = 0;
      for (int i = 0; i < q.count; ++i) {
        auto *c = static_cast<Command*>(q.items[i]);
        if (c->due == m.tick) {
          m.value += c->lo; ++events.get();
          // Model the replay's post-execution recordability predicate.
          assert(branch_recordable(c, &q, [](void *cmd) {
            return static_cast<Command *>(cmd)->lo != 3;
          }) == (c->lo != 3));
        } else q.items[keep++] = c;
      }
      q.count = keep;
      m.scene->done = m.tick == 200;
      return 0;
    };
    default: std::abort();
  }
}
// WORLD IMPLEMENTATION
namespace strip {
template<class T> T &field(void *p, size_t n) {
  return *reinterpret_cast<T*>(static_cast<char*>(p) + n);
}
#include "probe_replay_seek.inc"
}

}  // namespace replay
}  // namespace crprobe
#include "probe_simulation.inc"

using namespace crprobe::simulation;
using namespace crprobe::replay;
struct Slow : Stream {
  int &calls;
  explicit Slow(int &n) : calls(n) {}
  Result poll(int, Action &) override { return ++calls == 1 ? pending : finished; }
};

struct Burst : Stream {
  int polls = 0, receipts = 0;
  Result poll(int tick, Action &out) override {
    assert(tick == 123);
    ++polls;
    if (polls == 2) return pending;
    assert(polls == 1 || (polls == 3 && receipts == 1));
    out = {1,52,1,1,40};
    return action;
  }
  bool receive(const Receipt &r) override {
    assert(r.status == Receipt::accepted);
    return ++receipts == 1;
  }
};

void switching(const Snapshot &seed) {
  auto w = World::restore(seed);
  const Action card{1,52,1,1,40};
  assert(w->submit(0,card).status == Receipt::rejected);
  assert(w->release_preload(Seats::blue));
  assert(w->submit(0,card).status == Receipt::accepted && w->tick() == 123);
  assert(w->step() && w->tick() == 124);
  Snapshot snapshot;
  assert(w->save(snapshot) && snapshot.preloaded == Seats::red);
  auto fork = World::restore(snapshot);
  {
    Rollout driver(*fork);
    assert(driver.takeover(idle(),idle()));
    assert(driver.advance_to(130) == Rollout::reached);
  }
  while (fork->tick() < 170) assert(fork->step());
  Frame frame;
  assert(fork->observe(frame) && frame.observation == "2/2");
  assert(w->tick() == 124);
  {
    Rollout driver(*w);
    assert(driver.takeover(first_action({1,999,1,1,12}),{}));
    assert(driver.advance_to(125) == Rollout::stale && w->tick() == 124);
  }
  assert(w->step());
  auto b = World::restore(seed);
  Rollout both(*b);
  assert(both.takeover([](int,int){return std::make_unique<Burst>();},first_action(card)));
  assert(both.advance_to(124) == Rollout::waiting && b->tick() == 123);
  assert(both.advance_to(124) == Rollout::reached);
  assert(b->save(snapshot) && snapshot.preloaded == Seats::none);
  auto resumed = World::restore(snapshot);
  assert(resumed->release_preload(Seats::both));
  while (resumed->tick() < 170) assert(resumed->step());
  assert(resumed->observe(frame) && frame.observation == "5/4");
  // Replace a stream while it is waiting for its second same-tick action.
  // Keep the accepted prefix and the other seat's staged decision exactly once.
  auto changed = World::restore(seed);
  {
    Rollout r(*changed);
    assert(r.takeover([](int,int){return std::make_unique<Burst>();}, first_action(card)));
    assert(r.advance_to(124) == Rollout::waiting);
    assert(r.takeover(idle(), {}));
    assert(r.advance_to(124) == Rollout::reached);
  }
  while (changed->tick() < 170) assert(changed->step());
  assert(changed->observe(frame) && frame.observation == "4/3");
  Manager liveSource;
  liveSource.tick = 123;
  liveSource.append(142,163,3);
  auto liveCopy = World::fork_current(&liveSource, Seats::none);
  assert(liveCopy->release_preload(Seats::both));
  while (liveCopy->tick() < 163) assert(liveCopy->step());
  PlayCursor cursor;
  std::string plays;
  assert(liveCopy->observe(frame) && frame.observation == "3/1");
  assert(liveCopy->read_plays(cursor,plays) && plays == "[]");
}

void exercise() {
  auto check = check_continuation("body", "summary", 123, 183);
  assert(check.result == Check::matched && check.tick == 183 && !live);
  Manager original;
  original.tick = 123;
  original.append(107,128,1);
  original.append(124,145,1);
  original.append(125,146,2);
  Snapshot seed;
  assert(World::capture(&original,Seats::both,seed));
  switching(seed);
  auto bytes = seed.bytes;
  assert(!World::restore({123,{}}) && !World::restore({123,{0,1}}));
  assert(!World::restore({123,{0,1,0}}) && !World::restore({121,bytes}));
  assert(live == 1 && packets == 0 && reads == 0);
  auto reference = World::restore(seed);
  auto wait = World::fork_current(&original,Seats::both);
  auto one = World::restore(seed);
  auto move = World::restore(seed);
  assert(seed.bytes == bytes && !detached && live == 5);
  Rollout ref(*reference), idleRun(*wait), single(*one), trial(*move);
  assert(ref.takeover({}, {}));
  assert(!ref.takeover(idle(), [](int,int){return nullptr;}));
  assert(idleRun.takeover(idle(), idle()));
  assert(single.takeover(idle(), {}));
  int calls = 0;
  Action card{1, 52, 1000, 3000, 12};
  assert(trial.takeover(first_action(card), [&](int seat,int t){
    assert(seat == 1 && t == 123); return std::make_unique<Slow>(calls);
  }));
  assert(trial.advance_to(128) == Rollout::waiting && move->tick() == 123);
  Frame a,b;
  PlayCursor early, late;
  std::string events_json;
  assert(trial.advance_to(124) == Rollout::reached);
  assert(move->observe(a) && a.observation == "0/0");
  assert(move->read_plays(early, events_json) && events_json == "[]");
  for (int t = 128; t <= 183; t += 5) {
    for (auto *driver : {&trial, &ref, &idleRun, &single})
      assert(driver->advance_to(t) == Rollout::reached);
    for (auto *w : {move.get(), reference.get(), wait.get(), one.get()}) {
      assert(w->tick() == t);
      assert(w->observe(a) && w->observe(b) && a.observation == b.observation);
      if (t == 128 && w == move.get()) {
        assert(a.observation == "1/1" && !a.combat_bound); // accepted at 123, due at 135
        assert(w->read_plays(early, events_json) && events_json == "[1]");
      }
      if (t == 138 && w == move.get()) {
        assert(w->read_plays(early, events_json) && events_json == "[1]");
      }
    }
    assert(!detached && events.get() == 0);
  }
  assert(!reference->read_plays(early, events_json));
  assert(move->read_plays(early, events_json) && events_json == "[]");
  assert(move->read_plays(late, events_json) && events_json == "[1,1]");
  PlayCursor recorded;
  assert(reference->read_plays(recorded, events_json) && events_json == "[1,1,2]");
  assert(visible.plays.empty());
  assert(reference->observe(a) && a.observation == "4/3");
  assert(wait->observe(a) && a.observation == "1/1");
  assert(one->observe(a) && a.observation == "3/2");
  assert(move->observe(a) && a.observation == "2/2");
  assert(move->save(seed) && seed.tick == 183);
  auto again = World::restore(seed);
  assert(Rollout(*again).advance_to(212) == Rollout::ended && again->tick() == 200);
  assert(original.tick == 123 && original.owned.count == 3 && !original.value);
  auto opening = World::open("body","summary");
  assert(opening);
  Rollout start(*opening);
  assert(start.advance_to(123) == Rollout::reached);
  assert(start.advance_to(122) == Rollout::failed);
  assert(start.takeover(first_action({}),idle()));
  assert(start.advance_to(124) == Rollout::failed);
  assert(opening->observe(a) && opening->tick() == 123);
}
void strip_seek() {
  using strip::StripCheckpoint;
  Manager start, expected, end;
  start.tick = 120;
  start.append(110, 128, 1);
  start.append(121, 135, 2);
  start.append(134, 155, 1);
  expected.tick = 140;
  expected.value = 3;
  expected.append(134, 155, 1);
  end.tick = 220;
  StripCheckpoint::Entry entries[] = {{120,0,capture_return(&start)},
      {140,0,capture_return(&expected)}, {220,0,capture_return(&end)}};
  Controller ctrl{{},entries,3,3};
  auto jump = [&](int target, int value, int pending, bool hit) {
    StripCheckpoint cp;
    assert(cp.prepare(&ctrl,target));
    assert(bool(cp.owned) != hit);
    StripCheckpoint::seek(&ctrl,target,&cp);
    assert(ctrl.entries == entries && entries[0].tick == 120 && packets == 3 + !hit);
    auto view = snapshot_bytes(ctrl.received);
    assert(view.data[3] == target && view.data[4] == value && view.data[5] == pending);
    if (target == 140) {
      auto direct = snapshot_bytes(entries[1].packet);
      assert(view.size == direct.size && !std::memcmp(view.data,direct.data,view.size));
    }
  };
  jump(140,3,1,true);
  jump(135,3,1,false);
  jump(125,0,3,false);
  jump(130,1,2,false);
  entries[1].tick = 141; // force the same target to come from the previous checkpoint
  jump(140,3,1,false);
  entries[1].tick = 140;
  for (int target : {119,201,221}) {
    StripCheckpoint cp;
    assert(!cp.prepare(&ctrl,target) && !cp.owned && ctrl.entries == entries);
  }
  assert(packets == 3 && !reads && !detached);
  for (auto &entry : entries) native<Release>(0x70ECC0)(entry.packet);
}
int main() {
  strip_seek();
  exercise();
  assert(!live && !reads && !packets && !detached);
}
