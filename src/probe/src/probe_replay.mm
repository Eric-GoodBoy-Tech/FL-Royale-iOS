#include "probe_review_scope.h"
#import <Foundation/Foundation.h>

#include "probe_replay.h"
#include "probe_simulation.h"
#include "probe_combat_eta.h"
#include <climits>
#include "probe_replay_timeline.h"
#include "probe_sha256.h"
#include "probe_attestation.h"
#include "probe_cold_home_scene.h"
#include "probe_engine_bridge.h"
#include "probe_local_session.h"
#include "probe_local_state.h"
#include "probe_log.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <dlfcn.h>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unistd.h>
#include <string_view>
#include <utility>

namespace crprobe::replay {
namespace {

constexpr std::uint64_t kReplayMagic = 0x313059414c504552; // REPLAY01
constexpr std::size_t kMaxBody = 2 * 1024 * 1024;
constexpr std::size_t kMaxRecord = 2 * kMaxBody;
constexpr std::size_t kManagerWriter = 0x10;
constexpr std::size_t kWriterRoot = 0x08;
constexpr int kHomeMode = 3;
constexpr int kReplayMode = 4;

std::uintptr_t image;

template <class T>
T native(std::uintptr_t offset) {
  return reinterpret_cast<T>(image + offset);
}

template <class T>
T field(const void *object, std::size_t offset) {
  return *reinterpret_cast<const T *>(static_cast<const char *>(object) + offset);
}

struct Recording {
  void *manager = nullptr;
  void *world = nullptr;
  std::uint64_t generation = 0;
  std::uint32_t epoch = 0;
  std::string compatibility;
};

struct ReplaySnapshotView {
  const unsigned char *data = nullptr;
  int size = 0;
};

ReplaySnapshotView snapshot_bytes(void *packet) {
  if (!packet) return {};
  auto *source = native<void *(*)(void *)>(0x1C65B8)(packet);
  if (!source) return {};
  const int size = native<int (*)(void *)>(0xE62274)(source);
  const auto *data = field<const unsigned char *>(source, 0x38);
  return {data, size};
}

ReplaySnapshotView replay_snapshot_at(void *controller, int anchor) {
  const int count = native<int (*)(void *)>(0x40EAE8)(controller);
  const auto at = native<int (*)(void *, int)>(0x40EB14);
  int index = count - 1;
  while (index >= 0 && at(controller, index) > anchor) --index;
  if (index < 0 || at(controller, index) != anchor) return {};
  auto *packet = field<void *>(field<void *>(controller, 0x170), 16 * index + 8);
  return snapshot_bytes(packet);
}

struct AnalysisWorld {
  mutable AnalysisContext context;
  void *root = nullptr, *summary = nullptr, *manager = nullptr;

  ~AnalysisWorld() {
    AnalysisScope scope(context);
    if (manager) {
      for (auto offset : {0x71107C, 0x1BE824, 0x116AC88})
        native<void (*)(void *)>(offset)(manager);
    }
    if (summary) release_analysis_root(summary);
    if (root) release_analysis_root(root);
  }

  bool construct(std::uint32_t generation) {
    auto *a = native<void *(*)()>(0x89390)();
    auto *b = native<void *(*)()>(0x5B8204)();
    manager = native<void *(*)(size_t)>(0x116ACC4)(0x230);
    if (!manager) return false;
    native<void (*)(void *, int, void *, void *, int)>(0x711078)(manager, 1, a, b, 0);
    native<void (*)(void *, int)>(0x710F90)(manager, 1);
    return begin_observation(manager, generation);
  }

  // Decode a borrowed snapshot with a private native stream. Neither the
  // player's stream position nor its active manager belongs to analysis.
  bool restore(ReplaySnapshotView snapshot, int anchor, std::uint32_t generation, std::string &output) {
    AnalysisScope scope(context);
    return decode(snapshot, anchor, generation) && capture_branch(manager, generation, anchor, output);
  }

  bool decode(ReplaySnapshotView snapshot, int anchor, std::uint32_t generation) {
    const auto *data = snapshot.data;
    const int size = snapshot.size;
    if (!data || size < 3 || data[0] != 0 || !construct(generation)) return false;
    // 444810 constructs a copying read stream; 444714 consumes two bytes
    // before the full-state bit. 712D5C flag 1 includes pending commands.
    alignas(16) unsigned char stream[0x80]{};
    native<void (*)(void *, const void *, int)>(0xE61E80)(stream, data, size);
    auto *table = field<void *>(stream, 0);
    auto readByte = field<int (*)(void *)>(table, 0x150);
    readByte(stream);
    readByte(stream);
    const bool full = field<int (*)(void *)>(table, 0xE0)(stream) & 1;
    if (full) {
      native<void (*)(void *, void *)>(0x712C44)(manager, stream);
      native<void (*)(void *, void *, int, void *)>(0x712D5C)(manager, stream, 1, nullptr);
    }
    native<void (*)(void *)>(0xE634C4)(stream);
    native<void (*)(void *)>(0xE62098)(stream);
    if (!full || current_tick() != anchor) return false;
    eta_bind_analysis_world(manager, generation);
    return true;
  }

  bool open(const std::string &body, const std::string &summary_json, std::uint32_t generation) {
    // 40C208 and 40C464 pass the complete replay (+0x78) and summary (+0x80).
    // The loader reads rndSeed, battle and cmd from the first object itself.
    root = analysis_root(body.c_str());
    summary = analysis_root(summary_json.c_str());
    if (!root || !summary) return false;
    // Same construction, load and replay mode as the stock simulator at 40C41C.
    if (!construct(generation)) return false;
    native<void (*)(void *, void *, void *, void *)>(0x711808)(manager, root, summary, nullptr);
    if (native<bool (*)()>(0x1A7C0)())
      native<void (*)(void *)>(0x48A624)(field<void *>(manager, 0x38));
    auto *world = field<void *>(manager, 0xA8);
    if (!world) return false;
    native<void (*)(void *, int)>(0x460EDC)(world, 3);
    eta_bind_analysis_world(manager, generation);
    return true;
  }

  int current_tick() const { return native<int (*)(void *)>(0x45624C)(manager); }

  bool ended() const {
    auto *world = field<void *>(manager, 0xA8);
    return world && field<unsigned char>(world, 0x1E0);
  }

  bool step_once(int start) {
    native<std::uint64_t (*)(void *)>(0x711BAC)(manager);
    return current_tick() == start + 1;
  }

  bool sample(const std::string &body, const std::string &summary_json, std::uint32_t generation, std::string &output) {
    AnalysisScope scope(context);
    if (!manager) {
      if (!open(body, summary_json, generation) || current_tick() != 0) return false;
    } else {
      const int start = current_tick();
      for (int i = 0; i < 5; ++i) {
        if (!step_once(start + i)) return false;
        if (ended()) break;
      }
    }
    return capture_branch(manager, generation, current_tick(), output);
  }
};

dispatch_queue_t prediction_queue() {
  static dispatch_queue_t queue = dispatch_queue_create("dev.firstlight.review", DISPATCH_QUEUE_SERIAL);
  return queue;
}

struct Prediction {
  std::atomic<bool> ready{false};
  std::string json;
  NSArray *read() const {
    if (json.empty()) return nil;
    NSData *data = [NSData dataWithBytes:json.data() length:json.size()];
    return (NSArray *)[NSJSONSerialization JSONObjectWithData:data options:0 error:nullptr];
  }
};

struct Worker {
  void *backend = nullptr;
  std::string path, digest;
  ~Worker() {
    if (auto *owned = backend) dispatch_async(prediction_queue(), ^{
      auto close = reinterpret_cast<void (*)(void *)>(dlsym(RTLD_DEFAULT, "FLHostCloseReview"));
      if (close) close(owned);
    });
  }
};

using Task = std::shared_ptr<Prediction>;
Task predict(std::shared_ptr<Worker> worker, const char *op, std::string payload) {
  auto task = std::make_shared<Prediction>();
  dispatch_async(prediction_queue(), ^{
    @autoreleasepool {
      using Open = void *(*)(const char *, const char *);
      using Call = char *(*)(void *, const char *, const char *);
      static auto open = reinterpret_cast<Open>(dlsym(RTLD_DEFAULT, "FLHostOpenReview"));
      static auto call = reinterpret_cast<Call>(dlsym(RTLD_DEFAULT, "FLHostReviewCall"));
      if (!worker->backend && open) worker->backend = open(worker->path.c_str(), worker->digest.c_str());
      if (worker->backend && call) {
        if (char *result = call(worker->backend, op, payload.c_str())) {
          task->json = result;
          std::free(result);
        }
      }
      task->ready.store(true);
    }
  });
  return task;
}

std::uint32_t next_generation() {
  static std::uint32_t generation = 1u << 30;
  return ++generation;
}

struct Review {
  std::shared_ptr<Worker> worker = std::make_shared<Worker>();
  std::unique_ptr<AnalysisWorld> world;
  std::string body, summary;
  std::vector<ReviewPoint> points;
  std::optional<ReviewPoint> focus;
  Task main, demand;
  int interval = 0, first = 0;
  bool covers(int tick) const {
    const int sample = tick - tick % 5;
    return first <= sample && sample <= prepared;
  }
  int prepared = -1, end_tick = 0, requested = -1;
  bool initialized = false, cached = false, complete = false, failed = false, expanded = false;
  std::uint32_t generation = 0;
};

struct Viewing {
  void *activity = nullptr;
  std::string body;
  void *owner = nullptr;
  void *root = nullptr;
  std::shared_ptr<Review> review;

  // Watch and Play Again share the replay root. The controller is replaced
  // during the transition and isn't published until after construction.
  bool active() const {
    if (!owner || !root || field<void *>(owner, 0x78) != root) return false;
    const int pending = field<int>(owner, 0x34);
    return (pending ? pending : field<int>(owner, 0x30)) == kReplayMode;
  }
};

// Both bindings belong to the engine frame thread. The session fences publish.
Recording recording;
Viewing viewing;

NSDictionary *dictionary(id value) {
  return [value isKindOfClass:[NSDictionary class]] ? value : nil;
}

NSArray *array(id value) {
  return [value isKindOfClass:[NSArray class]] ? value : nil;
}

NSString *string(id value) {
  return [value isKindOfClass:[NSString class]] ? value : nil;
}

NSNumber *number(id value) {
  return [value isKindOfClass:[NSNumber class]] ? value : nil;
}

NSNumber *avatar_account_word(NSDictionary *avatar, NSString *key) {
  // The native avatar writer omits zero words, and its reader defaults them to zero.
  id value = avatar[key];
  return value ? number(value) : @0;
}

std::string bytes(NSString *text) {
  NSData *data = [text dataUsingEncoding:NSUTF8StringEncoding];
  return data.length ? std::string(static_cast<const char *>(data.bytes), data.length) : std::string{};
}

NSDictionary *parse(std::string_view json) {
  if (json.empty()) return nil;
  NSData *data = [NSData dataWithBytes:json.data() length:json.size()];
  return dictionary([NSJSONSerialization JSONObjectWithData:data options:0 error:nullptr]);
}

std::string encode(NSDictionary *object) {
  if (object == nil) return {};
  NSData *data = [NSJSONSerialization dataWithJSONObject:object options:0 error:nullptr];
  return data.length ? std::string(static_cast<const char *>(data.bytes), data.length) : std::string{};
}

NSString *text(const std::string &value) {
  return [NSString stringWithUTF8String:value.c_str()];
}

std::string compatibility() {
  EngineIdentity identity{};
  if (!engine_content_identity(&identity) || !identity.content_fingerprint_sha256[0] ||
      !identity.content_assets_sha256[0]) return {};
  return std::string("15.535.13/") + identity.content_fingerprint_sha256 + "/" +
         identity.content_assets_sha256;
}

NSDictionary *log_player(NSDictionary *battle, NSString *avatar_key, NSString *deck_key, int crowns) {
  NSDictionary *avatar = dictionary(battle[avatar_key]);
  NSDictionary *deck = dictionary(battle[deck_key]);
  NSString *name = string(avatar[@"name"]);
  NSNumber *high = avatar_account_word(avatar, @"accountID.hi");
  NSNumber *low = avatar_account_word(avatar, @"accountID.lo");
  NSNumber *arena = number(avatar[@"arena"]) ?: number(battle[@"arena"]);
  if (!name || !high || !low || !arena || array(deck[@"sp"]).count != 8) return nil;
  return @{@"name": name, @"acc_hi": high, @"acc_lo": low, @"stars": @(crowns),
           @"arena": arena, @"spells": deck};
}

std::string battle_summary(NSDictionary *battle, const int (&crowns)[2]) {
  NSDictionary *first = log_player(battle, @"avatar0", @"deck0", crowns[0]);
  NSDictionary *second = log_player(battle, @"avatar1", @"deck1", crowns[1]);
  NSNumber *arena = number(battle[@"arena"]);
  NSNumber *mode = number(battle[@"gamemode"]);
  if (!first || !second || !arena || !mode) return {};
  return encode(@{@"arena": arena, @"player0": first, @"player1": second,
                  @"game_config": @{@"gmt": number(battle[@"gmt"]) ?: @1,
                                    @"plt": number(battle[@"plt"]) ?: @1,
                                    @"gamemode": mode}});
}

bool same_account(NSDictionary *player, NSDictionary *avatar) {
  return avatar &&
         [number(player[@"acc_hi"]) isEqual:avatar_account_word(avatar, @"accountID.hi")] &&
         [number(player[@"acc_lo"]) isEqual:avatar_account_word(avatar, @"accountID.lo")];
}

bool has_replay_streams(NSDictionary *document) {
  return number(document[@"rndSeed"]) && array(document[@"cmd"]) && array(document[@"evt"]);
}

bool valid_body(NSDictionary *document, NSDictionary *summary) {
  NSDictionary *battle = dictionary(document[@"battle"]);
  return has_replay_streams(document) &&
         same_account(dictionary(summary[@"player0"]), dictionary(battle[@"avatar0"])) &&
         same_account(dictionary(summary[@"player1"]), dictionary(battle[@"avatar1"]));
}

std::string write_native_json(void *root) {
  if (!root) return {};
  struct {
    std::int32_t length = 1;
    std::int32_t capacity = 0;
    char *data = nullptr;
  } builder;
  native<void (*)(void *, void *)>(0xE67214)(root, &builder);
  std::string result;
  if (builder.data && builder.length > 1 && std::size_t(builder.length) <= kMaxBody)
    result.assign(builder.data, builder.length - 1);
  if (builder.data) native<void (*)(void *)>(0x116AC7C)(builder.data);
  return result;
}

constexpr std::string_view kPrefix = "battle-";
constexpr std::string_view kSuffix = ".bin";

bool valid_id(std::string_view id) {
  return id.size() == 36 && id.find_first_not_of("0123456789ABCDEF-") == std::string_view::npos;
}

std::string file_name(const std::string &id) {
  return std::string(kPrefix) + id + std::string(kSuffix);
}

std::string load(const std::string &id) {
  std::string payload, error;
  if (valid_id(id))
    localstate::read_state_envelope(file_name(id).c_str(), kReplayMagic, 2, kMaxRecord,
                                   &payload, nullptr, &error);
  return payload;
}

bool decode_moves(NSArray *sides, ReviewPoint &point) {
  if (!sides || (sides.count && sides.count != 2)) return false;
  for (NSUInteger i = 0; i < sides.count; ++i) {
    NSArray *moves = array(sides[i]);
    if (!moves || moves.count > 3) return false;
    for (NSUInteger j = 0; j < moves.count; ++j) {
      NSArray *m = array(moves[j]);
      if (m.count != 8) return false;
      for (id item in m) if (!number(item)) return false;
      auto &move = point.moves[i][j];
      move = {number(m[0]).floatValue, number(m[1]).intValue, number(m[2]).intValue,
              number(m[3]).intValue, number(m[4]).intValue, number(m[5]).intValue,
              number(m[6]).intValue, number(m[7]).intValue};
      if (!(move.strength > 0 && move.strength <= 1) || move.slot < -1 || move.slot > 3 ||
          (move.skill() && (move.form < 1 || move.form > 2 || move.cell != -1)) ||
          (move.slot >= 0 && (move.card <= 0 || move.x < 0 || move.x >= 18000 ||
                              move.y < 0 || move.y >= 32000))) return false;
    }
  }
  return true;
}

Record read_header(const std::string &id, NSDictionary *file, const std::string &format) {
  Record result;
  NSString *summary = string(file[@"summary"]);
  NSNumber *finished = number(file[@"finishedAt"]);
  NSNumber *outcome = number(file[@"result"]);
  if (!summary.length || finished.longLongValue <= 0 || !outcome) return result;
  result.id = id;
  result.finished_at = finished.longLongValue;
  result.result = outcome.intValue;
  result.summary = bytes(summary);
  result.playable = !format.empty() && [string(file[@"compatibility"]) isEqualToString:text(format)] &&
                    string(file[@"body"]).length > 0;
  return result;
}

}  // namespace

void set_image(std::uintptr_t base) {
  image = base;
}

void begin(void *manager, void *world, std::uint64_t generation, std::uint32_t epoch) {
  recording = {};
  if (!image || !manager || !world || !generation || !epoch) return;
  recording = {manager, world, generation, epoch, compatibility()};
  if (!field<void *>(manager, kManagerWriter))
    native<void (*)(void *)>(0x7143D4)(manager);
}

void end_session() {
  recording = {};
}

void command_succeeded(void *listener, void **command, void *queue, CommandListener forward) {
  void *manager = field<void *>(queue, 0x20);
  if (manager && manager == recording.manager &&
      localstate::session_accepts_recorded_command(reinterpret_cast<std::uintptr_t>(manager),
                                                 reinterpret_cast<std::uintptr_t>(recording.world),
                                                 recording.generation, recording.epoch)) {
    void *writer = field<void *>(manager, kManagerWriter);
    void *value = *command;
    if (writer && value) {
      auto vtable = field<const std::uintptr_t *>(value, 0);
      auto recordable = reinterpret_cast<bool (*)(void *)>(vtable[0x68 / 8]);
      if (recordable(value)) native<void (*)(void *, void *)>(0x7BAE70)(writer, value);
    }
  }
  forward(listener, command);
}

std::optional<CompletedBattle> seal(void *manager, void *world, std::uint64_t generation,
                                    std::uint32_t epoch, int result, const int (&crowns)[2]) {
  if (recording.generation != generation || recording.manager != manager) return std::nullopt;
  Recording source = std::exchange(recording, {});
  void *writer = field<void *>(manager, kManagerWriter);
  if (!writer) return std::nullopt;
  @autoreleasepool {
    // The native writer captured this configuration and these players at start.
    // The log's summary and replay therefore use the same account and deck data.
    auto body = write_native_json(field<void *>(writer, kWriterRoot));
    NSDictionary *document = parse(body);
    CompletedBattle battle;
    battle.summary = battle_summary(dictionary(document[@"battle"]), crowns);
    if (battle.summary.empty()) return std::nullopt;
    battle.id = bytes([NSUUID UUID].UUIDString);
    battle.finished_at = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    battle.result = result;
    if (world == source.world && epoch == source.epoch && !source.compatibility.empty() &&
        has_replay_streams(document)) {
      battle.body = std::move(body);
      battle.compatibility = std::move(source.compatibility);
    }
    return battle;
  }
}

void publish(const CompletedBattle &battle) {
  @autoreleasepool {
    const auto payload = encode(@{@"finishedAt": @(battle.finished_at), @"result": @(battle.result),
                                  @"summary": text(battle.summary), @"body": text(battle.body),
                                  @"compatibility": text(battle.compatibility)});
    std::uint64_t digest = 0;
    std::string error;
    if (!valid_id(battle.id) || payload.empty() || payload.size() > kMaxRecord ||
        !localstate::write_state_envelope(file_name(battle.id).c_str(), kReplayMagic, payload,
                                         &digest, nullptr, &error)) {
      CRPROBE_LOGE("battle replay could not be saved: %s", error.c_str());
    }
  }
}

std::vector<Record> records() {
  std::vector<Record> result;
  DIR *directory = opendir(localstate::local_state_path(nullptr).c_str());
  if (!directory) return result;
  const auto format = compatibility();
  while (const auto *entry = readdir(directory)) {
    const std::string_view name(entry->d_name);
    if (name.size() != kPrefix.size() + 36 + kSuffix.size() ||
        name.substr(0, kPrefix.size()) != kPrefix || name.substr(name.size() - kSuffix.size()) != kSuffix)
      continue;
    @autoreleasepool {
      const std::string id(name.substr(kPrefix.size(), 36));
      Record record = read_header(id, parse(load(id)), format);
      if (!record.id.empty()) result.push_back(std::move(record));
    }
  }
  closedir(directory);
  return result;
}

bool prepare_local_request(void *activity, const Record &record) {
  if (!record.playable || viewing.owner || viewing.activity) return false;
  @autoreleasepool {
    const auto payload = load(record.id);
    NSDictionary *file = parse(payload);
    std::string body = bytes(string(file[@"body"]));
    if (body.size() > kMaxBody || !read_header(record.id, file, compatibility()).playable ||
        !valid_body(parse(body), parse(record.summary))) return false;
    viewing.activity = activity;
    viewing.body = std::move(body);
    char digest[65];
    if (sha256_bytes(payload.data(), payload.size(), digest)) {
      auto review = std::make_shared<Review>();
      review->worker->path = localstate::local_state_path(file_name(record.id).c_str());
      review->worker->digest = digest;
      review->generation = next_generation();
      review->body = viewing.body;
      review->summary = record.summary;
      viewing.review = std::move(review);
    }
    return true;
  }
}

bool supply_local_response(void *activity, void *owner) {
  if (!viewing.activity || viewing.activity != activity) return false;
  // The original request already handed off its summary. Deliver our body at
  // the owner frame so the native request can finish before its response.
  viewing.activity = nullptr;
  viewing.owner = owner;
  return true;
}

void cancel_local_request(void *activity) {
  if (viewing.activity == activity) viewing = {};
}

bool owns_native_prerun(const void *controller) {
  if (!viewing.active()) return false;
  return field<int>(viewing.owner, 0x34) == kReplayMode ||
         field<void *>(viewing.owner, 0x20) == controller;
}

void request_candidates(bool expanded) {
  auto *review = viewing.review.get();
  if (!review || review->expanded == expanded) return;
  review->expanded = expanded;
  if (expanded) predict(review->worker, "prepare_policy", "null");
}

bool has_review() { return viewing.review && viewing.active(); }

#include "probe_replay_branch.inc"

namespace {
// Index and streaming replies share the same trailing delta/comparison pair.
ReviewPoint analysis_point(NSArray *row) {
  ReviewPoint p{number(row[0]).intValue, number(row[1]).intValue,
                number(row[row.count-2]).floatValue};
  if (NSArray *pair = array(row.lastObject); pair.count == 2) {
    for (int i = 0; i < 2; ++i) {
      NSArray *item = array(pair[i]);
      if (item.count == 2)
        p.prior_pair[i] = {number(item[0]).intValue, number(item[1]).unsignedIntValue};
    }
  }
  return p;
}

void pump_analysis(Review &r, void *ctrl, void *manager) {
  if (!r.initialized) {
    const int last = native<int (*)(void *)>(0x40EAE8)(ctrl) - 1;
    if (last < 0) return;
    r.end_tick = native<int (*)(void *, int)>(0x40EB14)(ctrl, last);
    if (r.end_tick <= 0) return;
    r.initialized = true;
    r.main = predict(r.worker, "index", "null");
    return;
  }
  if (r.main && r.main->ready.load()) {
    NSArray *reply = array(r.main->read());
    r.main.reset();
    if (!reply) {
      CRPROBE_LOGE("review worker failed after tick %d", r.prepared);
      r.world.reset();
      r.failed = true;
      return;
    }
    if (!r.world) {
      r.interval = number(reply[1]).intValue;
      for (NSArray *row in array(reply[0]))
        r.points.push_back(analysis_point(row));
      r.cached = !r.points.empty();
      if (r.cached) r.end_tick = r.points.back().tick;
    } else {
      r.prepared = number(reply[0]).intValue;
      if (!r.cached)
        r.points.push_back(analysis_point(reply));
      if (!r.interval && number(reply[2]).boolValue) {
        r.complete = true;
        r.end_tick = r.prepared;
        r.world.reset();
      }
    }
  }
  const int tick = native<int (*)(void *)>(0x45624C)(manager);
  const int target = tick - tick % 5;
  if (r.demand && r.demand->ready.load()) {
    NSArray *reply = array(r.demand->read());
    r.demand.reset();
    if (reply.count == 2 && r.expanded && !branch && target >= r.requested && target <= r.requested + 5) {
      ReviewPoint point{r.requested, number(reply[0]).intValue};
      if (decode_moves(array(reply[1]), point)) r.focus = point;
    }
  }
  if (!r.expanded || branch || (r.focus && (r.focus->tick > target || r.focus->tick + 5 < target)))
    r.focus.reset();
  if (r.failed || (branch && r.covers(branch->start))) return;
  if (!branch && r.expanded && !r.demand && target >= 0 && target < r.end_tick &&
      r.covers(target) && (!r.focus || r.focus->tick != target)) {
    r.requested = target;
    r.demand = predict(r.worker, "focus", std::to_string(target));
  }
  if (!r.main && !r.complete && (!r.interval || r.expanded || branch)) {
    std::string frame;
    if (r.interval) {
      if (r.covers(target) || target >= r.end_tick) return;
      const int anchor = target - target % r.interval;
      // Always capture tick zero once for the static episode configuration.
      if (r.world && (target < r.first || anchor > r.prepared + 5)) {
        r.world.reset();
        r.prepared = -1;
        r.first = anchor;
        if (anchor) {
          r.world = std::make_unique<AnalysisWorld>();
          bool restored = false;
          {
            AnalysisScope scope(r.world->context);
            const ReplaySnapshotView snapshot = replay_snapshot_at(ctrl, anchor);
            restored = r.world->restore(snapshot, anchor, r.generation, frame);
          }
          if (restored) {
            r.main = predict(r.worker, "window", std::move(frame));
            return;
          }
          CRPROBE_LOGE("review snapshot unavailable at %d, rebuilding sequentially", anchor);
          r.interval = r.first = 0;
          r.world.reset();
        }
      }
    }
    if (!r.world) r.world = std::make_unique<AnalysisWorld>();
    if (!r.world->sample(r.body, r.summary, r.generation, frame)) {
      CRPROBE_LOGE("independent replay observation failed after %d", r.prepared);
      r.world.reset();
      r.failed = true;
      return;
    }
    r.main = predict(r.worker, r.interval ? "sample" : "append", std::move(frame));
  }
}
}  // namespace

bool read_review_frame(void *owner, ReviewFrame &frame) {
  if (owner != viewing.owner || !has_review() ||
      field<int>(owner, 0x34) != 0) return false;
  const void *controller = field<void *>(owner, 0x20);
  const void *manager = controller ? field<void *>(controller, 0x90) : nullptr;
  if (!manager) return false;
  frame.tick = native<int (*)(const void *)>(0x45624C)(manager);
  auto &review = *viewing.review;
  frame.end_tick = review.end_tick;
  if (branch) {
    frame.live = branch->latest;
    return true;
  }
  frame.live = review.focus;
  if (frame.points.size() > review.points.size()) frame.points.clear();
  frame.points.insert(frame.points.end(), review.points.begin() + frame.points.size(), review.points.end());
  return true;
}

void *advance_replay_packet(void *packet, int anchor, int target) {
  // Use the same private engine as World::restore/step, without recording
  // policy observations or copying the native result into a byte vector.
  AnalysisWorld world;
  AnalysisScope scope(world.context);
  if (!world.decode(snapshot_bytes(packet), anchor, next_generation())) return nullptr;
  for (int tick = anchor; tick < target; ++tick) {
    if (world.ended() || !world.step_once(tick)) return nullptr;
  }
  return capture_return(world.manager);
}

void before_owner_update(void *owner) {
  if (!viewing.owner || owner != viewing.owner) return;
  const auto mode = field<int>(owner, 0x30);
  const auto pending = field<int>(owner, 0x34);
  if (!viewing.body.empty()) {
    if (mode != kHomeMode || pending != 0) {
      viewing = {};
      return;
    }
    const std::string body = std::exchange(viewing.body, {});
    void *native_text = native<void *(*)(std::size_t)>(0x116ACC4)(0x10);
    native<void (*)(void *, const char *, int)>(0xFE38C0)(
        native_text, body.data(), static_cast<int>(body.size()));
    native<void (*)(void *, void *)>(0x4117DC)(owner, native_text);
    // The receiver schedules mode 4. Retire Home's borrowed references
    // before this frame's scene pump and the native controller swap.
    cold_home::clear_cold_home_bindings();
    viewing.root = field<void *>(owner, 0x78);
    if (!viewing.root) viewing = {};
    return;
  }
  @autoreleasepool { poll_branch(); }
  if (viewing.active()) {
    if (viewing.review && !pending) {
      auto *ctrl = field<void *>(owner, 0x20);
      auto *manager = ctrl ? field<void *>(ctrl, 0x90) : nullptr;
      if (manager) { @autoreleasepool { pump_analysis(*viewing.review, ctrl, manager); } }
    }
    return;
  }
  // Native exit releases the root before requesting Home.
  if (mode == kReplayMode && pending == kHomeMode) localstate::session_request_home();
  viewing = {};
}

}  // namespace crprobe::replay

#include "probe_simulation.inc"
