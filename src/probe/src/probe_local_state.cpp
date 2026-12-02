#include "probe_host_delivery.h"
#include "probe_render_gate.h"
#include "probe_local_state.h"

// The local session runtime (frames/mailbox/lifecycle/scene pump) and the
// engine-observer bodies live in two include-only modules so no new
// translation unit is added to the frozen probe-ios build.sh source list.
// Both are implemented at the bottom of this file, in crprobe::localstate.
#include "probe_local_session.h"

// (local_app_scene.inc:222-224), so it calls the same bridge body the
// configure and cold-clone paths use.
#include "probe_engine_bridge.h"
#include "probe_local_engine_hooks.h"

#include "probe_buildtime_patch_generated.h"
#include "probe_battle_picker_bridge.h"

// live-frame entry and run_on_frame (probe_cold_clone_adapter.inc).
#include "probe_cold_clone_adapter.h"
// D18/E19: the engine deck-document builder implemented in the cold-home unit
// (the TU that owns the engine call gate).
#include "probe_cold_home_scene.h"
// C18-B: bounded vm reads for the offline-indicator driver's root/clip state
// and the probe log used when the driver suppresses a stock show. Both are
// file-scope includes: the .inc bodies below are inside the two crprobe
// namespaces, where a system/mach header must never be opened.
#include "probe_log.h"
#include "probe_offline_login_pointer_guard.h"
#include "probe_state_envelope.h"

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <pthread.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#ifndef CRPROBE_IOS_PACKAGE_NAME
#define CRPROBE_IOS_PACKAGE_NAME "org.example.flroyale-ios"
#endif

namespace crprobe {
namespace localstate {
namespace {

// ---------------------------------------------------------------------------
// Card catalog
//
// Copied verbatim from FL-Royale/baseline/native_runner/probe/local_card_catalog.inc
// (the pinned competitive set) plus the four support towers declared in
// local_cosmetics.inc:5. Names come from FirstLight_CR/native_runner/card_names.py
// (the bundled display table). Nothing here is inferred from the engine.
// ---------------------------------------------------------------------------
const CardEntry kCatalog[] = {
    {26000000, 10, 3},  // Knight
    {26000001, 10, 1},  // Archers
    {26000002, 10, 2},  // Goblins
    {26000003, 8, 2},  // Giant
    {26000004, 5, 1},  // P.E.K.K.A
    {26000005, 10, 0},  // Minions
    {26000006, 5, 2},  // Balloon
    {26000007, 5, 1},  // Witch
    {26000008, 10, 1},  // Barbarians
    {26000009, 5, 0},  // Golem
    {26000010, 10, 1},  // Skeletons
    {26000011, 8, 3},  // Valkyrie
    {26000012, 5, 1},  // Skeleton Army
    {26000013, 10, 1},  // Bomber
    {26000014, 8, 3},  // Musketeer
    {26000015, 5, 1},  // Baby Dragon
    {26000016, 5, 0},  // Prince
    {26000017, 8, 3},  // Wizard
    {26000018, 8, 2},  // Mini P.E.K.K.A
    {26000019, 10, 0},  // Spear Goblins
    {26000020, 5, 0},  // Giant Skeleton
    {26000021, 8, 0},  // Hog Rider
    {26000022, 10, 1},  // Minion Horde
    {26000023, 2, 0},  // Ice Wizard
    {26000024, 10, 1},  // Royal Giant
    {26000025, 5, 0},  // Guards
    {26000026, 2, 1},  // Princess
    {26000027, 5, 2},  // Dark Prince
    {26000028, 8, 0},  // Three Musketeers
    {26000029, 2, 0},  // Lava Hound
    {26000030, 10, 1},  // Ice Spirit
    {26000031, 10, 0},  // Fire Spirit
    {26000032, 2, 0},  // Miner
    {26000033, 2, 0},  // Sparky
    {26000034, 5, 2},  // Bowler
    {26000035, 2, 1},  // Lumberjack
    {26000036, 8, 1},  // Battle Ram
    {26000037, 2, 1},  // Inferno Dragon
    {26000038, 8, 2},  // Ice Golem
    {26000039, 8, 2},  // Mega Minion
    {26000040, 8, 1},  // Dart Goblin
    {26000041, 10, 0},  // Goblin Gang
    {26000042, 2, 0},  // Electro Wizard
    {26000043, 10, 1},  // Elite Barbarians
    {26000044, 5, 1},  // Hunter
    {26000045, 5, 1},  // Executioner
    {26000046, 2, 0},  // Bandit
    {26000047, 10, 1},  // Royal Recruits
    {26000048, 2, 0},  // Night Witch
    {26000049, 10, 1},  // Bats
    {26000050, 2, 1},  // Royal Ghost
    {26000051, 2, 0},  // Ram Rider
    {26000052, 8, 0},  // Zappies
    {26000053, 10, 0},  // Rascals
    {26000054, 5, 0},  // Cannon Cart
    {26000055, 2, 1},  // Mega Knight
    {26000056, 10, 1},  // Skeleton Barrel
    {26000057, 8, 0},  // Flying Machine
    {26000058, 5, 1},  // Wall Breakers
    {26000059, 8, 1},  // Royal Hogs
    {26000060, 5, 1},  // Goblin Giant
    {26000061, 2, 0},  // Fisherman
    {26000062, 2, 2},  // Magic Archer
    {26000063, 5, 1},  // Electro Dragon
    {26000064, 10, 1},  // Firecracker
    {26000065, 0, 2},  // Mighty Miner
    {26000067, 8, 0},  // Elixir Golem
    {26000068, 8, 0},  // Battle Healer
    {26000069, 0, 2},  // Skeleton King
    {26000072, 0, 2},  // Archer Queen
    {26000074, 0, 2},  // Golden Knight
    {26000077, 0, 2},  // Monk
    {26000080, 10, 0},  // Skeleton Dragons
    {26000083, 2, 0},  // Mother Witch
    {26000084, 10, 0},  // Electro Spirit
    {26000085, 5, 0},  // Electro Giant
    {26000087, 2, 0},  // Phoenix
    {26000093, 0, 2},  // Little Prince
    {26000095, 8, 0},  // Goblin Demolisher
    {26000096, 2, 0},  // Goblin Machine
    {26000097, 8, 0},  // Suspicious Bush
    {26000099, 0, 2},  // Goblinstein
    {26000101, 5, 0},  // Rune Giant
    {26000102, 10, 2},  // Berserker
    {26000103, 0, 2},  // Boss Bandit
    {26000106, 2, 0},  // Ronin
    {27000000, 10, 1},  // Cannon
    {27000001, 8, 0},  // Goblin Hut
    {27000002, 10, 1},  // Mortar
    {27000003, 8, 0},  // Inferno Tower
    {27000004, 8, 0},  // Bomb Tower
    {27000005, 8, 0},  // Barbarian Hut
    {27000006, 10, 1},  // Tesla
    {27000007, 8, 0},  // Elixir Collector
    {27000008, 5, 0},  // X-Bow
    {27000009, 8, 2},  // Tombstone
    {27000010, 8, 1},  // Furnace
    {27000012, 8, 1},  // Goblin Cage
    {27000013, 5, 1},  // Goblin Drill
    {28000000, 8, 0},  // Fireball
    {28000001, 10, 0},  // Arrows
    {28000002, 5, 0},  // Rage
    {28000003, 8, 0},  // Rocket
    {28000004, 5, 1},  // Goblin Barrel
    {28000005, 5, 0},  // Freeze
    {28000006, 5, 0},  // Mirror
    {28000007, 5, 0},  // Lightning
    {28000008, 10, 1},  // Zap
    {28000009, 5, 0},  // Poison
    {28000010, 2, 0},  // Graveyard
    {28000011, 2, 0},  // The Log
    {28000012, 5, 0},  // Tornado
    {28000013, 5, 0},  // Clone
    {28000014, 8, 0},  // Earthquake
    {28000015, 5, 2},  // Barbarian Barrel
    {28000016, 8, 0},  // Heal Spirit
    {28000017, 10, 1},  // Giant Snowball
    {28000018, 10, 0},  // Royal Delivery
    {28000023, 5, 0},  // Void
    {28000024, 5, 0},  // Goblin Curse
    {28000025, 2, 0},  // Spirit Empress
    {28000026, 5, 0},  // Vines
};

const CardEntry kSupport[] = {
    {159000000, 10, 0},
    {159000001, 5, 0},
    {159000002, 2, 0},
    {159000004, 2, 0},
};

constexpr int kDeckSize = 8;
constexpr std::size_t kMaxDeckModes = 64;
constexpr std::size_t kMaxOwned = 16;
constexpr std::size_t kEmoteSlots = 8;

// Probe-local envelope magics. These are deliberately distinct from the

// because the payload is this file's text codec, not a libg stream. The
// envelope *semantics* are the Android ones.
constexpr std::uint64_t kDeckMagic = 0x3153444B50434C31ull;      // probe-local decks
constexpr std::uint64_t kCosmeticMagic = 0x31534D4F50434C31ull;  // probe-local cosmetics
constexpr std::uint64_t kIdentityMagic = 0x3159444E50434C31ull;  // probe-local identity

// Android bounds: local_deck_storage.inc:17 (16..2097152),
// local_cosmetics.inc:42 (8..262144).
constexpr std::uint64_t kDeckMinBytes = 16;
constexpr std::uint64_t kDeckMaxBytes = 2097152;
constexpr std::uint64_t kCosmeticMinBytes = 8;
constexpr std::uint64_t kCosmeticMaxBytes = 262144;
constexpr std::uint64_t kIdentityMinBytes = 16;
constexpr std::uint64_t kIdentityMaxBytes = 262144;

constexpr const char *kCodecName = "probe-kv-v1";
// Probe-text-model file names. Deliberately distinct from the Android engine
// stream names (local_deck_storage.inc:1 / local_cosmetics.inc:5), which the
// engine persistence in the cold-home unit claims for the real codec bytes.
constexpr const char *kDeckFileName = "probe-local-decks-v1.bin";
constexpr const char *kCosmeticFileName = "probe-local-cosmetics-v1.bin";
constexpr const char *kIdentityFileName = "firstlight-identity-v1.bin";
constexpr const char *kFormatLine = "format=crprobe-local-state-v1";

const CardEntry *find_card(int id) {
  for (const auto &entry : kCatalog) {
    if (entry.id == id) return &entry;
  }
  return nullptr;
}

const CardEntry *find_support(int id) {
  for (const auto &entry : kSupport) {
    if (entry.id == id) return &entry;
  }
  return nullptr;
}

struct CardNameRow {
  int id;
  const char *name;
};

struct CardName { int id; const char *name; };
const CardName kCardNames[] = {
    {26000000, "Knight"},
    {26000001, "Archers"},
    {26000002, "Goblins"},
    {26000003, "Giant"},
    {26000004, "P.E.K.K.A"},
    {26000005, "Minions"},
    {26000006, "Balloon"},
    {26000007, "Witch"},
    {26000008, "Barbarians"},
    {26000009, "Golem"},
    {26000010, "Skeletons"},
    {26000011, "Valkyrie"},
    {26000012, "Skeleton Army"},
    {26000013, "Bomber"},
    {26000014, "Musketeer"},
    {26000015, "Baby Dragon"},
    {26000016, "Prince"},
    {26000017, "Wizard"},
    {26000018, "Mini P.E.K.K.A"},
    {26000019, "Spear Goblins"},
    {26000020, "Giant Skeleton"},
    {26000021, "Hog Rider"},
    {26000022, "Minion Horde"},
    {26000023, "Ice Wizard"},
    {26000024, "Royal Giant"},
    {26000025, "Guards"},
    {26000026, "Princess"},
    {26000027, "Dark Prince"},
    {26000028, "Three Musketeers"},
    {26000029, "Lava Hound"},
    {26000030, "Ice Spirit"},
    {26000031, "Fire Spirit"},
    {26000032, "Miner"},
    {26000033, "Sparky"},
    {26000034, "Bowler"},
    {26000035, "Lumberjack"},
    {26000036, "Battle Ram"},
    {26000037, "Inferno Dragon"},
    {26000038, "Ice Golem"},
    {26000039, "Mega Minion"},
    {26000040, "Dart Goblin"},
    {26000041, "Goblin Gang"},
    {26000042, "Electro Wizard"},
    {26000043, "Elite Barbarians"},
    {26000044, "Hunter"},
    {26000045, "Executioner"},
    {26000046, "Bandit"},
    {26000047, "Royal Recruits"},
    {26000048, "Night Witch"},
    {26000049, "Bats"},
    {26000050, "Royal Ghost"},
    {26000051, "Ram Rider"},
    {26000052, "Zappies"},
    {26000053, "Rascals"},
    {26000054, "Cannon Cart"},
    {26000055, "Mega Knight"},
    {26000056, "Skeleton Barrel"},
    {26000057, "Flying Machine"},
    {26000058, "Wall Breakers"},
    {26000059, "Royal Hogs"},
    {26000060, "Goblin Giant"},
    {26000061, "Fisherman"},
    {26000062, "Magic Archer"},
    {26000063, "Electro Dragon"},
    {26000064, "Firecracker"},
    {26000065, "Mighty Miner"},
    {26000067, "Elixir Golem"},
    {26000068, "Battle Healer"},
    {26000069, "Skeleton King"},
    {26000072, "Archer Queen"},
    {26000074, "Golden Knight"},
    {26000077, "Monk"},
    {26000080, "Skeleton Dragons"},
    {26000083, "Mother Witch"},
    {26000084, "Electro Spirit"},
    {26000085, "Electro Giant"},
    {26000087, "Phoenix"},
    {26000093, "Little Prince"},
    {26000095, "Goblin Demolisher"},
    {26000096, "Goblin Machine"},
    {26000097, "Suspicious Bush"},
    {26000099, "Goblinstein"},
    {26000101, "Rune Giant"},
    {26000102, "Berserker"},
    {26000103, "Boss Bandit"},
    {26000106, "Ronin"},
    {27000000, "Cannon"},
    {27000001, "Goblin Hut"},
    {27000002, "Mortar"},
    {27000003, "Inferno Tower"},
    {27000004, "Bomb Tower"},
    {27000005, "Barbarian Hut"},
    {27000006, "Tesla"},
    {27000007, "Elixir Collector"},
    {27000008, "X-Bow"},
    {27000009, "Tombstone"},
    {27000010, "Furnace"},
    {27000012, "Goblin Cage"},
    {27000013, "Goblin Drill"},
    {28000000, "Fireball"},
    {28000001, "Arrows"},
    {28000002, "Rage"},
    {28000003, "Rocket"},
    {28000004, "Goblin Barrel"},
    {28000005, "Freeze"},
    {28000006, "Mirror"},
    {28000007, "Lightning"},
    {28000008, "Zap"},
    {28000009, "Poison"},
    {28000010, "Graveyard"},
    {28000011, "The Log"},
    {28000012, "Tornado"},
    {28000013, "Clone"},
    {28000014, "Earthquake"},
    {28000015, "Barbarian Barrel"},
    {28000016, "Heal Spirit"},
    {28000017, "Giant Snowball"},
    {28000018, "Royal Delivery"},
    {28000023, "Void"},
    {28000024, "Goblin Curse"},
    {28000025, "Spirit Empress"},
    {28000026, "Vines"},
};

const char *name_for(int id) {
  for (const auto &row : kCardNames) {
    if (row.id == id) return row.name;
  }
  return "";
}

// ---------------------------------------------------------------------------
// Bounded helpers
// ---------------------------------------------------------------------------

void appendf(std::string *out, const char *format, ...) __attribute__((format(printf, 2, 3)));
void appendf(std::string *out, const char *format, ...) {
  char buffer[512];
  va_list arguments;
  va_start(arguments, format);
  const int written = std::vsnprintf(buffer, sizeof(buffer), format, arguments);
  va_end(arguments);
  if (written < 0) return;
  const std::size_t size = static_cast<std::size_t>(written);
  if (size < sizeof(buffer)) {
    out->append(buffer, size);
  } else {
    std::vector<char> large(size + 1);
    va_start(arguments, format);
    std::vsnprintf(large.data(), large.size(), format, arguments);
    va_end(arguments);
    out->append(large.data(), size);
  }
}

std::string json_quote(const std::string &value) {
  std::string out;
  out.reserve(value.size() + 2);
  out.push_back('"');
  for (unsigned char byte : value) {
    if (byte == '"' || byte == '\\') {
      out.push_back('\\');
      out.push_back(static_cast<char>(byte));
    } else if (byte < 0x20) {
      appendf(&out, "\\u%04x", static_cast<unsigned>(byte));
    } else {
      out.push_back(static_cast<char>(byte));
    }
  }
  out.push_back('"');
  return out;
}

std::string csv_ints(const int *values, std::size_t count) {
  std::string out;
  for (std::size_t index = 0; index < count; ++index) {
    if (index != 0) out.push_back(',');
    appendf(&out, "%d", values[index]);
  }
  return out;
}

std::vector<int> split_ints(const std::string &text) {
  std::vector<int> out;
  std::size_t cursor = 0;
  while (cursor < text.size()) {
    const std::size_t comma = text.find(',', cursor);
    const std::string token = text.substr(cursor, comma == std::string::npos ? std::string::npos : comma - cursor);
    if (!token.empty()) {
      char *end = nullptr;
      const long value = std::strtol(token.c_str(), &end, 10);
      if (end != nullptr && *end == '\0') out.push_back(static_cast<int>(value));
    }
    if (comma == std::string::npos) break;
    cursor = comma + 1;
  }
  return out;
}

std::string escape_value(const std::string &value) {
  std::string out;
  out.reserve(value.size());
  for (char byte : value) {
    if (byte == '\\') {
      out += "\\\\";
    } else if (byte == '\n') {
      out += "\\n";
    } else if (byte == '\r') {
      out += "\\r";
    } else {
      out.push_back(byte);
    }
  }
  return out;
}

std::string unescape_value(const std::string &value) {
  std::string out;
  out.reserve(value.size());
  for (std::size_t index = 0; index < value.size(); ++index) {
    if (value[index] == '\\' && index + 1 < value.size()) {
      const char next = value[++index];
      if (next == 'n') {
        out.push_back('\n');
      } else if (next == 'r') {
        out.push_back('\r');
      } else {
        out.push_back(next);
      }
    } else {
      out.push_back(value[index]);
    }
  }
  return out;
}

struct KvRow {
  std::string key;
  std::string value;
};

std::vector<KvRow> parse_kv(const std::string &payload) {
  std::vector<KvRow> rows;
  std::size_t cursor = 0;
  while (cursor <= payload.size()) {
    const std::size_t newline = payload.find('\n', cursor);
    const std::string line =
        payload.substr(cursor, newline == std::string::npos ? std::string::npos : newline - cursor);
    if (!line.empty()) {
      const std::size_t equals = line.find('=');
      if (equals != std::string::npos) {
        KvRow row;
        row.key = line.substr(0, equals);
        row.value = unescape_value(line.substr(equals + 1));
        rows.push_back(std::move(row));
      }
    }
    if (newline == std::string::npos) break;
    cursor = newline + 1;
  }
  return rows;
}

void kv_set(std::string *payload, const char *key, const std::string &value) {
  payload->append(key);
  payload->push_back('=');
  payload->append(escape_value(value));
  payload->push_back('\n');
}

void kv_set_int(std::string *payload, const char *key, long long value) {
  kv_set(payload, key, std::to_string(value));
}

const KvRow *kv_find(const std::vector<KvRow> &rows, const char *key) {
  for (const auto &row : rows) {
    if (row.key == key) return &row;
  }
  return nullptr;
}

int kv_int(const std::vector<KvRow> &rows, const char *key, int fallback) {
  const KvRow *row = kv_find(rows, key);
  if (row == nullptr || row->value.empty()) return fallback;
  char *end = nullptr;
  const long value = std::strtol(row->value.c_str(), &end, 10);
  if (end == nullptr || *end != '\0') return fallback;
  return static_cast<int>(value);
}


std::string kv_string(const std::vector<KvRow> &rows, const char *key, const std::string &fallback) {
  const KvRow *row = kv_find(rows, key);
  return row == nullptr ? fallback : row->value;
}

// ---------------------------------------------------------------------------
// Envelope (local_deck_storage.inc:6-58, local_cosmetics.inc:36-83)
// ---------------------------------------------------------------------------

std::uint64_t fnv1a(const std::uint8_t *data, std::size_t size) {
  return state_envelope_digest(data, size);
}

bool read_envelope(const std::string &path, std::uint64_t magic, std::uint64_t minimum,
                   std::uint64_t maximum, std::string *payload,
                   std::uint64_t *digest, std::string *error) {
  return state_envelope_read(path, magic, minimum, maximum, payload, digest, error);
}

// The probe text codec starts with kFormatLine. The Android engine-stream
// loaders reject a stream they cannot decode; this is the portable equivalent
// (a wrong/legacy payload must not be applied as if it were valid state).
bool payload_has_format(const std::string &payload) {
  const std::size_t length = std::strlen(kFormatLine);
  return payload.size() >= length && payload.compare(0, length, kFormatLine) == 0;
}

bool write_envelope(const std::string &path, std::uint64_t magic,
                   const std::string &payload, std::uint64_t *digest_io,
                   bool *changed, std::string *error) {
  return state_envelope_write(path, magic, payload, digest_io, changed, error);
}

// ---------------------------------------------------------------------------
// Process state
// ---------------------------------------------------------------------------

struct State {
  bool initialized = false;
  bool decks_restored = false;
  bool cosmetics_restored = false;
  Identity identity;
  SceneState scene;
  std::vector<Deck> decks;
  int selected_deck = 0;  // 0-based index into decks
  Cosmetics cosmetics;
  std::uint64_t deck_digest = 0;
  std::uint64_t cosmetic_digest = 0;
  std::uint64_t identity_digest = 0;
  
  HostRequestQueue host_requests;
};

pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;
State g_state;
// E19: the Home owner's live deck storage object (Android g_local_deck_storage,
// local_app_scene.inc:101). Bound by the Home start and cleared by the Home
// teardown; the document builder never runs without it.
void *g_home_deck_storage = nullptr;
std::string g_root;

struct LockGuard {
  LockGuard() { pthread_mutex_lock(&g_mutex); }
  ~LockGuard() { pthread_mutex_unlock(&g_mutex); }
  LockGuard(const LockGuard &) = delete;
  LockGuard &operator=(const LockGuard &) = delete;
};

std::string join_path(const std::string &directory, const char *leaf) {
  std::string path = directory;
  if (!path.empty() && path.back() != '/') path.push_back('/');
  path.append(leaf);
  return path;
}

bool make_directory(const std::string &path) {
  if (path.empty()) return false;
  if (::mkdir(path.c_str(), 0755) == 0) return true;
  return errno == EEXIST;
}

bool make_directories(const std::string &path) {
  if (path.empty()) return false;
  std::string current;
  if (path[0] == '/') current.push_back('/');
  std::size_t cursor = 0;
  while (cursor < path.size()) {
    const std::size_t slash = path.find('/', cursor);
    const std::string component =
        path.substr(cursor, slash == std::string::npos ? std::string::npos : slash - cursor);
    if (!component.empty()) {
      if (current.empty() || current.back() != '/') current.push_back('/');
      current.append(component);
      if (!make_directory(current)) return false;
    }
    if (slash == std::string::npos) break;
    cursor = slash + 1;
  }
  return true;
}

std::string compute_root() {
  const char *override_dir = std::getenv("CRPROBE_LOCAL_STATE_DIR");
  if (override_dir != nullptr && *override_dir != '\0') return override_dir;
  const char *home = std::getenv("HOME");
  if (home != nullptr && *home != '\0') {
    return std::string(home) + "/Library/Application Support/" CRPROBE_IOS_PACKAGE_NAME;
  }
  char fallback[128];
  std::snprintf(fallback, sizeof(fallback), "/tmp/crprobe-local-state-%ld", static_cast<long>(::getpid()));
  return fallback;
}

// ---- identity codec -------------------------------------------------------

std::string serialize_identity_locked() {
  std::string payload;
  payload += kFormatLine;
  payload.push_back('\n');
  kv_set(&payload, "kind", "identity");
  kv_set(&payload, "clan", g_state.identity.clan_text);
  kv_set(&payload, "name", g_state.identity.player_name);
  kv_set_int(&payload, "long.present", g_state.identity.long_id_present ? 1 : 0);
  kv_set_int(&payload, "long.high", g_state.identity.long_id.high);
  kv_set_int(&payload, "long.low", g_state.identity.long_id.low);
  kv_set_int(&payload, "profile.name_chosen", g_state.identity.name_chosen ? 1 : 0);
  kv_set_int(&payload, "profile.tutorial_matches", g_state.identity.tutorial_matches);
  kv_set_int(&payload, "profile.arena", g_state.identity.arena);
  kv_set_int(&payload, "profile.trophies", g_state.identity.trophies);
  kv_set_int(&payload, "profile.level", g_state.identity.level);
  kv_set_int(&payload, "scene.kind", g_state.identity.scene_kind);
  kv_set_int(&payload, "identity.source_bound", g_state.identity.identity_source_bound ? 1 : 0);
  return payload;
}

bool save_identity_locked(std::string *error);
void apply_identity_payload(const std::string &payload) {
  const auto rows = parse_kv(payload);
  g_state.identity.clan_text = kv_string(rows, "clan", g_state.identity.clan_text);
  g_state.identity.player_name = kv_string(rows, "name", g_state.identity.player_name);
  g_state.identity.long_id_present = kv_int(rows, "long.present", 0) != 0;
  g_state.identity.long_id.high = static_cast<std::uint32_t>(kv_int(rows, "long.high", 0));
  g_state.identity.long_id.low = static_cast<std::uint32_t>(kv_int(rows, "long.low", 0));
  g_state.identity.name_chosen = kv_int(rows, "profile.name_chosen", 0) != 0;
  g_state.identity.tutorial_matches = kv_int(rows, "profile.tutorial_matches", 0);
  g_state.identity.arena = kv_int(rows, "profile.arena", 0);
  g_state.identity.trophies = kv_int(rows, "profile.trophies", 0);
  g_state.identity.level = kv_int(rows, "profile.level", 0);
  g_state.identity.scene_kind = kv_int(rows, "scene.kind", 0);
  g_state.identity.identity_source_bound = kv_int(rows, "identity.source_bound", 0) != 0;
}

// ---- deck codec -----------------------------------------------------------

std::string serialize_decks_locked() {
  std::string payload;
  payload += kFormatLine;
  payload.push_back('\n');
  kv_set(&payload, "kind", "decks");
  kv_set_int(&payload, "count", static_cast<long long>(g_state.decks.size()));
  kv_set_int(&payload, "selected", g_state.selected_deck);
  for (std::size_t index = 0; index < g_state.decks.size(); ++index) {
    const Deck &deck = g_state.decks[index];
    char prefix[32];
    std::snprintf(prefix, sizeof(prefix), "deck.%zu.", index);
    const std::string p(prefix);
    kv_set_int(&payload, (p + "slot").c_str(), deck.slot);
    kv_set_int(&payload, (p + "selected").c_str(), deck.selected_index);
    kv_set(&payload, (p + "mode").c_str(), deck.mode_key);
    kv_set_int(&payload, (p + "tower").c_str(), deck.tower);
    kv_set(&payload, (p + "cards").c_str(), csv_ints(deck.cards, kDeckSize));
    kv_set(&payload, (p + "form").c_str(), csv_ints(deck.selected_form, kDeckSize));
  }
  return payload;
}

void apply_decks_payload(const std::string &payload) {
  const auto rows = parse_kv(payload);
  const int count = kv_int(rows, "count", 0);
  std::vector<Deck> decks;
  if (count > 0 && static_cast<std::size_t>(count) <= kMaxDeckModes) {
    for (int index = 0; index < count; ++index) {
      char prefix[32];
      std::snprintf(prefix, sizeof(prefix), "deck.%d.", index);
      const std::string p(prefix);
      Deck deck;
      deck.slot = kv_int(rows, (p + "slot").c_str(), index + 1);
      deck.selected_index = kv_int(rows, (p + "selected").c_str(), 0);
      deck.mode_key = kv_string(rows, (p + "mode").c_str(), std::string("mode-") + std::to_string(index + 1));
      deck.tower = kv_int(rows, (p + "tower").c_str(), 159000000);
      const auto cards = split_ints(kv_string(rows, (p + "cards").c_str(), ""));
      const auto forms = split_ints(kv_string(rows, (p + "form").c_str(), ""));
      for (std::size_t slot = 0; slot < kDeckSize; ++slot) {
        deck.cards[slot] = slot < cards.size() ? cards[slot] : 0;
        deck.selected_form[slot] = slot < forms.size() ? forms[slot] : 0;
      }
      decks.push_back(deck);
    }
  }
  g_state.decks = std::move(decks);
  const int selected = kv_int(rows, "selected", 0);
  g_state.selected_deck = selected >= 0 && static_cast<std::size_t>(selected) < g_state.decks.size() ? selected : 0;
}

// ---- cosmetics codec ------------------------------------------------------

std::string serialize_cosmetics_locked() {
  std::string payload;
  payload += kFormatLine;
  payload.push_back('\n');
  kv_set(&payload, "kind", "cosmetics");
  kv_set_int(&payload, "seeded", g_state.cosmetics.seeded ? 1 : 0);
  kv_set(&payload, "em.owned", csv_ints(g_state.cosmetics.emote_owned, g_state.cosmetics.emote_owned_count));
  kv_set(&payload, "em.equipped", csv_ints(g_state.cosmetics.emote_equipped, kEmoteSlots));
  kv_set(&payload, "sk.owned", csv_ints(g_state.cosmetics.skin_owned, g_state.cosmetics.skin_owned_count));
  kv_set_int(&payload, "sk.selected", g_state.cosmetics.skin_selected);
  kv_set_int(&payload, "bn.bg", g_state.cosmetics.banner_background);
  kv_set_int(&payload, "bn.fg", g_state.cosmetics.banner_foreground);
  kv_set(&payload, "bn.owned", csv_ints(g_state.cosmetics.banner_owned, g_state.cosmetics.banner_owned_count));
  kv_set_int(&payload, "badges", g_state.cosmetics.unread_reward_badges);
  return payload;
}

void apply_cosmetics_payload(const std::string &payload) {
  const auto rows = parse_kv(payload);
  Cosmetics cosmetics;
  cosmetics.seeded = kv_int(rows, "seeded", 0) != 0;
  const auto emotes = split_ints(kv_string(rows, "em.owned", ""));
  cosmetics.emote_owned_count = static_cast<int>(std::min(emotes.size(), kMaxOwned));
  for (int index = 0; index < cosmetics.emote_owned_count; ++index) cosmetics.emote_owned[index] = emotes[index];
  const auto equipped = split_ints(kv_string(rows, "em.equipped", ""));
  for (std::size_t slot = 0; slot < kEmoteSlots; ++slot) {
    cosmetics.emote_equipped[slot] = slot < equipped.size() ? equipped[slot] : -1;
  }
  const auto skins = split_ints(kv_string(rows, "sk.owned", ""));
  cosmetics.skin_owned_count = static_cast<int>(std::min(skins.size(), kMaxOwned));
  for (int index = 0; index < cosmetics.skin_owned_count; ++index) cosmetics.skin_owned[index] = skins[index];
  cosmetics.skin_selected = kv_int(rows, "sk.selected", -1);
  cosmetics.banner_background = kv_int(rows, "bn.bg", 0);
  cosmetics.banner_foreground = kv_int(rows, "bn.fg", 0);
  const auto banners = split_ints(kv_string(rows, "bn.owned", ""));
  cosmetics.banner_owned_count = static_cast<int>(std::min(banners.size(), kMaxOwned));
  for (int index = 0; index < cosmetics.banner_owned_count; ++index) cosmetics.banner_owned[index] = banners[index];
  cosmetics.unread_reward_badges = kv_int(rows, "badges", 0);
  g_state.cosmetics = cosmetics;
}

// ---------------------------------------------------------------------------
// Deck validation / JSON
// ---------------------------------------------------------------------------

bool validate_deck_locked(const Deck &deck, std::string *error) {
  bool seen[kDeckSize] = {};
  for (int slot = 0; slot < kDeckSize; ++slot) {
    const CardEntry *entry = find_card(deck.cards[slot]);
    if (entry == nullptr) {
      *error = "card-not-in-catalog";
      return false;
    }
    for (int earlier = 0; earlier < slot; ++earlier) {
      if (deck.cards[slot] == deck.cards[earlier]) {
        *error = "duplicate-card";
        return false;
      }
    }
    seen[slot] = true;
    const int form = deck.selected_form[slot];
    if (form < 0 || form > 2) {
      *error = "invalid-form";
      return false;
    }
    // local_app_scene.inc:137: a form is only active when the catalog grants it.
    if (form == 1 && (entry->forms & 1) == 0) {
      *error = "form-not-available";
      return false;
    }
    if (form == 2 && (entry->forms & 2) == 0) {
      *error = "form-not-available";
      return false;
    }
  }
  (void)seen;
  if (find_support(deck.tower) == nullptr) {
    *error = "tower-not-supported";
    return false;
  }
  if (deck.selected_index < 0 || deck.selected_index >= static_cast<int>(kDeckSize)) {
    *error = "invalid-selected-index";
    return false;
  }
  return true;
}

std::string cosmetics_json_locked() {
  if (!g_state.cosmetics.seeded) return "{}";
  std::string out = "{\"em\":";
  out += local_cosmetic_object_json(g_state.cosmetics, 0);
  out += ",\"sk\":";
  out += local_cosmetic_object_json(g_state.cosmetics, 1);
  out += ",\"bn\":";
  out += local_cosmetic_object_json(g_state.cosmetics, 2);
  out.push_back('}');
  return out;
}

bool deck_json_locked(const Deck &deck, std::string *json, std::string *error) {
  if (!validate_deck_locked(deck, error)) return false;
  std::string cards = "[";
  std::string forms = "[";
  std::string active = "[";
  std::string names = "[";
  std::string choices = "{";
  for (int slot = 0; slot < kDeckSize; ++slot) {
    const CardEntry *entry = find_card(deck.cards[slot]);
    const int form = deck.selected_form[slot];
    const int enabled = ((form == 1 && (entry->forms & 1)) || (form == 2 && (entry->forms & 2))) ? form : 0;
    if (slot != 0) {
      cards.push_back(',');
      forms.push_back(',');
      active.push_back(',');
      names.push_back(',');
      choices.push_back(',');
    }
    appendf(&cards, "%d", deck.cards[slot]);
    appendf(&forms, "%d", entry->forms);
    appendf(&active, "%d", enabled);
    names += json_quote(name_for(deck.cards[slot]));
    choices += json_quote(name_for(deck.cards[slot]));
    appendf(&choices, ":%d", form == 2 ? 2 : 1);
  }
  cards += "]";
  forms += "]";
  active += "]";
  names += "]";
  choices += "}";
  std::string out = "{\"cards\":";
  out += cards;
  out += ",\"forms\":";
  out += forms;
  out += ",\"active\":";
  out += active;
  out += ",\"names\":";
  out += names;
  out += ",\"choices\":";
  out += choices;
  out += ",\"slot\":";
  appendf(&out, "%d", deck.selected_index + 1);
  out += ",\"tower\":";
  appendf(&out, "%d", deck.tower);
  out += ",\"cosmetics\":";
  out += cosmetics_json_locked();
  out += "}";
  *json = std::move(out);
  return true;
}

Deck default_deck() {
  static const int kDefaultCards[kDeckSize] = {26000000, 26000001, 26000005, 28000001,
                                               28000000, 26000003, 26000014, 26000018};
  Deck deck;
  deck.slot = 1;
  deck.selected_index = 0;
  deck.mode_key = "home-default";
  deck.tower = 159000000;
  for (int slot = 0; slot < kDeckSize; ++slot) {
    deck.cards[slot] = kDefaultCards[slot];
    deck.selected_form[slot] = 0;
  }
  return deck;
}

void seed_cosmetics_defaults_locked() {
  if (!g_state.cosmetics.seeded) {
    g_state.cosmetics = Cosmetics{};
    g_state.cosmetics.seeded = true;
  }
}

// local_cosmetics.inc:36-58. Defined with the public cosmetics loader below;
// startup already holds g_mutex, so it shares the decode body instead of
// re-taking the LockGuard inside ensure_initialized_locked.
bool load_local_cosmetics_unlocked(std::string *error);

// local_deck_storage.inc:12-34. Startup already holds g_mutex, so it shares
// the decode body instead of re-taking the LockGuard inside
// ensure_initialized_locked.
bool load_local_decks_unlocked(std::string *error);

bool ensure_initialized_locked(std::string *error) {
  if (g_state.initialized) return true;
  g_root = compute_root();
  if (!make_directories(g_root)) {
    *error = "state-directory-unavailable";
    return false;
  }
  std::string local_error;
  std::string payload;
  if (read_envelope(join_path(g_root, kIdentityFileName), kIdentityMagic, kIdentityMinBytes, kIdentityMaxBytes,
                    &payload, &g_state.identity_digest, &local_error)) {
    apply_identity_payload(payload);
  } else if (local_error != "open-failed") {
    // A corrupt identity file is not fatal: local defaults stay usable and the
    // next write replaces it (the Android loaders return false the same way).
    g_state.identity_digest = 0;
  }
  payload.clear();
  local_error.clear();
  if (!load_local_decks_unlocked(&local_error)) {
    g_state.deck_digest = 0;
  }
  payload.clear();
  local_error.clear();
  {
    std::string cosmetic_error;
    if (load_local_cosmetics_unlocked(&cosmetic_error)) {
      g_state.cosmetics_restored = true;
    } else {
      g_state.cosmetic_digest = 0;
    }
  }
  g_state.initialized = true;
  return true;
}

bool save_identity_locked(std::string *error) {
  g_root = compute_root();
  if (!make_directories(g_root)) {
    *error = "state-directory-unavailable";
    return false;
  }
  bool changed = false;
  return write_envelope(join_path(g_root, kIdentityFileName), kIdentityMagic, serialize_identity_locked(),
                        &g_state.identity_digest, &changed, error);
}

std::string scene_json_locked() {
  std::string out = "{\"homeRequested\":";
  out += g_state.scene.home_requested ? "true" : "false";
  out += ",\"running\":";
  out += g_state.scene.running ? "true" : "false";
  out += ",\"pendingName\":";
  out += json_quote(g_state.scene.pending_name);
  out += ",\"pendingFixtureBytes\":";
  appendf(&out, "%zu", g_state.scene.pending_fixture.size());
  out += ",\"expectedRequest\":";
  appendf(&out, "%llu", static_cast<unsigned long long>(g_state.scene.expected_request));
  out += ",\"generation\":";
  appendf(&out, "%llu", static_cast<unsigned long long>(g_state.scene.generation));
  out += ",\"publishFrames\":";
  appendf(&out, "%u", g_state.scene.publish_frames);
  out += ",\"readyPending\":";
  out += g_state.scene.ready_pending ? "true" : "false";
  out += ",\"readyRequest\":";
  appendf(&out, "%llu", static_cast<unsigned long long>(g_state.scene.ready_request));
  out += ",\"readyAiId\":";
  out += json_quote(g_state.scene.ready_ai_id);
  out += ",\"publishedDeck\":";
  out += json_quote(g_state.scene.published_deck);
  out += "}";
  return out;
}

bool fixture_object_start(const std::string &fixture, std::size_t *position) {
  std::size_t cursor = 0;
  while (cursor < fixture.size() && (fixture[cursor] == ' ' || fixture[cursor] == '\n' || fixture[cursor] == '\r' ||
                                     fixture[cursor] == '\t')) {
    ++cursor;
  }
  if (cursor >= fixture.size() || fixture[cursor] != '{') return false;
  *position = cursor;
  return true;
}

[[maybe_unused]] bool empty_array_at(const std::string &fixture, std::size_t start, bool *empty) {
  if (start >= fixture.size() || fixture[start] != '[') return false;
  std::size_t cursor = start + 1;
  while (cursor < fixture.size() &&
         (fixture[cursor] == ' ' || fixture[cursor] == '\n' || fixture[cursor] == '\r' || fixture[cursor] == '\t')) {
    ++cursor;
  }
  *empty = cursor < fixture.size() && fixture[cursor] == ']';
  return cursor < fixture.size();
}


// Finds a key that sits directly in the top-level object (depth 1).  This is
// the stream analogue of validate_empty_match_streams: a nested key of the
// same name must not satisfy it.
[[maybe_unused]] bool find_top_level_key(const std::string &text, const char *key, std::size_t *value) {
  const std::string wanted(key);
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  for (std::size_t index = 0; index < text.size(); ++index) {
    const char byte = text[index];
    if (in_string) {
      if (escaped) {
        escaped = false;
      } else if (byte == '\\') {
        escaped = true;
      } else if (byte == '"') {
        in_string = false;
      }
      continue;
    }
    if (byte == '"') {
      if (depth == 1) {
        const std::size_t start = index + 1;
        std::size_t end = start;
        bool local_escape = false;
        while (end < text.size()) {
          if (local_escape) {
            local_escape = false;
          } else if (text[end] == '\\') {
            local_escape = true;
          } else if (text[end] == '"') {
            break;
          }
          ++end;
        }
        if (end < text.size() && text.compare(start, end - start, wanted) == 0) {
          std::size_t position = end + 1;
          while (position < text.size() &&
                 (text[position] == ' ' || text[position] == '\n' || text[position] == '\r' ||
                  text[position] == '\t')) {
            ++position;
          }
          if (position < text.size() && text[position] == ':') {
            ++position;
            while (position < text.size() &&
                   (text[position] == ' ' || text[position] == '\n' || text[position] == '\r' ||
                    text[position] == '\t')) {
              ++position;
            }
            *value = position;
            return true;
          }
        }
        // `end` is the closing quote: the whole string was walked here, so the
        // scanner resumes at the character after it. Falling through to
        // `in_string = true` would consume the NEXT key's opening quote as if
        // it were this one's closing quote, which silently hid every other
        // top-level member (cmd was visible only while it was the first key).
        index = end;
        continue;
      }
      in_string = true;
      continue;
    }
    if (byte == '{' || byte == '[') {
      ++depth;
    } else if (byte == '}' || byte == ']') {
      --depth;
    }
  }
  return false;
}

}  // namespace

// ---------------------------------------------------------------------------
// Public: catalog
// ---------------------------------------------------------------------------

const CardEntry *catalog(std::size_t *count) {
  if (count != nullptr) *count = sizeof(kCatalog) / sizeof(kCatalog[0]);
  return kCatalog;
}

const CardEntry *support_catalog(std::size_t *count) {
  if (count != nullptr) *count = sizeof(kSupport) / sizeof(kSupport[0]);
  return kSupport;
}

const char *card_name(int id) { return name_for(id); }

// ---------------------------------------------------------------------------
// Public: storage
// ---------------------------------------------------------------------------

bool initialize(std::string *error) {
  LockGuard lock;
  std::string local_error;
  const bool ok = ensure_initialized_locked(&local_error);
  if (error != nullptr) *error = local_error;
  return ok;
}

bool initialized() {
  LockGuard lock;
  return g_state.initialized;
}

const std::string &root_path() { return g_root; }
const char *codec_name() { return kCodecName; }
const char *decks_file_name() { return kDeckFileName; }
const char *cosmetics_file_name() { return kCosmeticFileName; }
const char *identity_file_name() { return kIdentityFileName; }

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------

std::string local_state_path(const char *file_name) {
  return join_path(compute_root(), file_name != nullptr ? file_name : "");
}


// envelopes use. Same offset basis and prime as the original.
std::uint64_t local_deck_digest(const std::uint8_t *data, std::size_t size) {
  return fnv1a(data, size);
}

bool read_state_envelope(const char *file_name, std::uint64_t magic, std::uint64_t minimum,
                         std::uint64_t maximum, std::string *payload, std::uint64_t *digest,
                         std::string *error) {
  if (file_name == nullptr || payload == nullptr || error == nullptr) return false;
  if (!make_directories(compute_root())) {
    *error = "state-directory-unavailable";
    return false;
  }
  payload->clear();
  return read_envelope(local_state_path(file_name), magic, minimum, maximum, payload, digest, error);
}

bool write_state_envelope(const char *file_name, std::uint64_t magic, const std::string &payload,
                          std::uint64_t *digest_io, bool *changed, std::string *error) {
  if (file_name == nullptr || digest_io == nullptr || error == nullptr) return false;
  if (!make_directories(compute_root())) {
    *error = "state-directory-unavailable";
    return false;
  }
  bool local_changed = false;
  const bool ok = write_envelope(local_state_path(file_name), magic, payload, digest_io, &local_changed, error);
  if (changed != nullptr) *changed = local_changed;
  return ok;
}

// ---------------------------------------------------------------------------
// Public: identity
// ---------------------------------------------------------------------------

Identity identity_snapshot() {
  LockGuard lock;
  return g_state.identity;
}

bool set_clan_text(const std::string &value, std::string *error) {
  LockGuard lock;
  for (char byte : value) {
    if (static_cast<unsigned char>(byte) < 0x20) {
      *error = "clan-text-control-byte";
      return false;
    }
  }
  const std::string previous = g_state.identity.clan_text;
  g_state.identity.clan_text = value;
  if (!save_identity_locked(error)) {
    g_state.identity.clan_text = previous;
    return false;
  }
  return true;
}

bool set_player_name(const std::string &value, std::string *error) {
  LockGuard lock;
  for (char byte : value) {
    if (byte == '\0' || static_cast<unsigned char>(byte) < 0x20) {
      *error = "name-control-byte";
      return false;
    }
  }
  const std::string previous = g_state.identity.player_name;
  g_state.identity.player_name = value;
  if (!save_identity_locked(error)) {
    g_state.identity.player_name = previous;
    return false;
  }
  return true;
}

bool ensure_long_id(LongId *out, std::string *error) {
  LockGuard lock;
  if (!g_state.identity.long_id_present) {
    // cold_home_scene.inc:214-217: an 8-byte LongID with words {0,1}.
    g_state.identity.long_id.high = 0;
    g_state.identity.long_id.low = 1;
    g_state.identity.long_id_present = true;
    if (!save_identity_locked(error)) {
      g_state.identity.long_id_present = false;
      return false;
    }
  }
  if (out != nullptr) *out = g_state.identity.long_id;
  return true;
}

bool set_long_id(const LongId &value, std::string *error) {
  LockGuard lock;
  const LongId previous = g_state.identity.long_id;
  const bool previous_present = g_state.identity.long_id_present;
  g_state.identity.long_id = value;
  g_state.identity.long_id_present = true;
  if (!save_identity_locked(error)) {
    g_state.identity.long_id = previous;
    g_state.identity.long_id_present = previous_present;
    return false;
  }
  return true;
}

bool set_profile(bool name_chosen, int tutorial_matches, int arena, int trophies, int level, std::string *error) {
  LockGuard lock;
  if (tutorial_matches < 0 || arena < 0 || trophies < 0 || level < 0) {
    *error = "profile-negative-field";
    return false;
  }
  const Identity previous = g_state.identity;
  g_state.identity.name_chosen = name_chosen;
  g_state.identity.tutorial_matches = tutorial_matches;
  g_state.identity.arena = arena;
  g_state.identity.trophies = trophies;
  g_state.identity.level = level;
  if (!save_identity_locked(error)) {
    g_state.identity = previous;
    return false;
  }
  return true;
}

bool clear_identity_source(std::string *error) {
  LockGuard lock;
  const bool previous = g_state.identity.identity_source_bound;
  g_state.identity.identity_source_bound = false;
  if (!save_identity_locked(error)) {
    g_state.identity.identity_source_bound = previous;
    return false;
  }
  return true;
}

bool set_scene_kind(int value, std::string *error) {
  LockGuard lock;
  const int previous = g_state.identity.scene_kind;
  g_state.identity.scene_kind = value;
  if (!save_identity_locked(error)) {
    g_state.identity.scene_kind = previous;
    return false;
  }
  return true;
}

std::string identity_json() {
  LockGuard lock;
  std::string out = "{\"clanText\":";
  out += json_quote(g_state.identity.clan_text);
  out += ",\"playerName\":";
  out += json_quote(g_state.identity.player_name);
  out += ",\"longId\":{\"high\":";
  appendf(&out, "%u", g_state.identity.long_id.high);
  out += ",\"low\":";
  appendf(&out, "%u", g_state.identity.long_id.low);
  out += "},\"longIdAllocated\":";
  out += g_state.identity.long_id_present ? "true" : "false";
  out += ",\"sceneKind\":";
  appendf(&out, "%d", g_state.identity.scene_kind);
  out += ",\"identitySourceBound\":";
  out += g_state.identity.identity_source_bound ? "true" : "false";
  out += "}";
  return out;
}

std::string profile_json() {
  LockGuard lock;
  std::string out = "{\"nameChosen\":";
  out += g_state.identity.name_chosen ? "true" : "false";
  out += ",\"tutorialMatches\":";
  appendf(&out, "%d", g_state.identity.tutorial_matches);
  out += ",\"arena\":";
  appendf(&out, "%d", g_state.identity.arena);
  out += ",\"trophies\":";
  appendf(&out, "%d", g_state.identity.trophies);
  out += ",\"level\":";
  appendf(&out, "%d", g_state.identity.level);
  out += ",\"longId\":{\"high\":";
  appendf(&out, "%u", g_state.identity.long_id.high);
  out += ",\"low\":";
  appendf(&out, "%u", g_state.identity.long_id.low);
  out += "},\"playerName\":";
  out += json_quote(g_state.identity.player_name);
  out += ",\"sceneKind\":";
  appendf(&out, "%d", g_state.identity.scene_kind);
  out += ",\"identitySourceBound\":";
  out += g_state.identity.identity_source_bound ? "true" : "false";
  out += "}";
  return out;
}

// ---------------------------------------------------------------------------
// Public: scene requests
// ---------------------------------------------------------------------------

SceneState scene_snapshot() {
  LockGuard lock;
  return g_state.scene;
}

bool request_home(std::string *error) {
  {
    LockGuard lock;
    g_state.scene.home_requested = true;
    // local_app_scene.inc:156-161: returning Home tears the local session down.
    g_state.scene.running = false;
    g_state.scene.pending_fixture.clear();
    g_state.scene.ready_pending = false;
  }
  // local_app_scene.inc:168: the pending picker request dies with the scene.
  battlepicker::ForgetBattlePickerRequest();
  (void)error;
  return true;
}

bool consume_home_request() {
  LockGuard lock;
  if (!g_state.scene.home_requested) return false;
  g_state.scene.home_requested = false;
  return true;
}

bool set_running(bool running, std::string *error) {
  LockGuard lock;
  g_state.scene.running = running;
  (void)error;
  return true;
}

bool submit_rename(const std::string &value, std::string *error) {
  // local_app_jni.inc:20-26. Android accepts only a non-empty name of at most
  // 128 bytes; the check runs before the mutex, so an empty or oversized name
  // never reaches the pending slot.
  if (value.empty() || value.size() > 128) {
    *error = "name-length";
    return false;
  }
  LockGuard lock;
  g_state.scene.pending_name = value;
  return true;
}

// local_app_jni.inc:20-26. The JNI entry point is a void method: invalid names
// are ignored without an error. This is the iOS-callable equivalent.
void native_rename_player(const char *value) {
  if (value == nullptr) return;
  std::string error;
  (void)submit_rename(value, &error);
}

std::string take_rename() {
  LockGuard lock;
  std::string value;
  value.swap(g_state.scene.pending_name);
  return value;
}

bool publish_boundary() {
  LockGuard lock;
  if (++g_state.scene.publish_frames % 30 == 0) return true;
  return false;
}

bool queue_host_request(LocalHostRequestKind kind, int arg, std::uint64_t *request_id,
                        std::string *error, std::uint64_t source_request) {
  LockGuard lock;
  if (!g_state.host_requests.push(kind, arg, g_state.scene.generation, request_id,
                                   source_request)) {
    if (error != nullptr) *error = "host-queue-full";
    return false;
  }
  return true;
}

bool take_host_request(LocalHostRequest *request) {
  LockGuard lock;
  return g_state.host_requests.pop(request);
}

std::size_t host_request_pending() {
  LockGuard lock;
  return g_state.host_requests.pending();
}

bool note_published_deck(const std::string &deck, std::string *error) {
  LockGuard lock;
  if (deck == g_state.scene.published_deck) return false;
  g_state.scene.published_deck = deck;
  (void)error;
  return true;
}

bool queue_ready(std::uint64_t request_id, const std::string &ai_id, std::string *error) {
  LockGuard lock;
  if (request_id == 0) {
    *error = "request-id-zero";
    return false;
  }
  g_state.scene.ready_pending = true;
  g_state.scene.ready_request = request_id;
  g_state.scene.ready_ai_id = ai_id;
  if (ai_id.empty()) g_state.scene.pending_ai_id.clear();
  return true;
}

Ready take_ready() {
  Ready ready;
  std::string deck;
  std::string deck_error;
  {
    LockGuard lock;
    if (!g_state.scene.ready_pending) return ready;
    ready.pending = true;
    ready.request_id = g_state.scene.ready_request;
    ready.ai_id = g_state.scene.ready_ai_id;
    g_state.scene.ready_pending = false;
    bool deck_ok = false;
    if (g_state.selected_deck >= 0 && static_cast<std::size_t>(g_state.selected_deck) < g_state.decks.size()) {
      deck_ok = deck_json_locked(g_state.decks[static_cast<std::size_t>(g_state.selected_deck)], &deck, &deck_error);
    }
    // local_app_scene.inc:210 stores the expected request only on the branch
    // that actually hands a serialisable deck to prepareMatch.
    if (deck_ok) g_state.scene.expected_request = ready.request_id;
  }
  ready.deck_json = std::move(deck);
  return ready;
}

FixtureCheck check_fixture(const std::string &fixture) {
  FixtureCheck result;
  std::size_t object = 0;
  if (!fixture_object_start(fixture, &object)) {
    result.error = "fixture-not-object";
    return result;
  }
  // cr_replay_probe.cpp:1769-1783 parses the fixture with the engine JSON
  // parser and applies three terms in order: `battle != nullptr`,
  // `inspect_pointer_array(cmd).count == 0`, then
  // `inspect_pointer_array(evt).count == 0`. libg's parser and its vector
  // layout have no iOS anchor, so validate_empty_match_streams() below is
  // the portable structural counterpart: one bounded parse of the same
  // document, then the same three terms with the same short-circuit order.
  // It assigns battle_present / commands_empty / events_empty only after
  // the corresponding term succeeds and reports battle-missing,
  // commands-missing, commands-not-empty, events-missing or events-not-empty
  // exactly where the Android expression returns false.
  //
  // Structural terms:
  //   1. `battle` exists and its value is not the JSON literal null
  //      (lookup_json_member(root, "battle") != nullptr);
  //   2. `cmd` exists, is an array, and its length is 0;
  //   3. `evt` exists, is an array, and its length is 0.
  // A document that is not a JSON object is reported as fixture-not-object,
  // the same root-level failure the previous scanner produced; no field is
  // read after the first failing term, mirroring `&&`.
  // An empty array has no elements, so no pointer payload is inspected.
  if (!validate_empty_match_streams(fixture, &result)) {
    return result;
  }
  // local_app_scene.inc:222-224 and cr_replay_probe.cpp:1598-1616: the SAME
  // extract_location_id body the configure/cold-clone/resident callers use.
  // First `"location":` occurrence only, 0 < v <= INT32_MAX, no whitespace
  // tolerance and no fall-through to a later occurrence.
  std::int32_t location = 0;
  if (!probe_extract_location_id(fixture.c_str(), &location)) {
    result.error = "location-invalid";
    return result;
  }
  result.location = location;
  result.ok = true;
  result.error = "";
  return result;
}

bool queue_fixture(const std::string &fixture, std::string *error) {
  const FixtureCheck check = check_fixture(fixture);
  if (!check.ok) {
    *error = check.error;
    return false;
  }
  LockGuard lock;
  g_state.scene.pending_fixture = fixture;
  return true;
}

std::string take_fixture() {
  LockGuard lock;
  std::string fixture;
  fixture.swap(g_state.scene.pending_fixture);
  return fixture;
}

void begin_generation() {
  {
    LockGuard lock;
    ++g_state.scene.generation;
    g_state.scene.publish_frames = 0;
    g_state.scene.ready_pending = false;
    g_state.scene.pending_fixture.clear();
    g_state.scene.pending_ai_id.clear();
  }
  // A new match generation invalidates a picker request that has not handed
  // off yet (battle_picker_bridge.cpp:125-130 caller contract).
  battlepicker::ForgetBattlePickerRequest();
}

std::string scene_json() {
  LockGuard lock;
  return scene_json_locked();
}

// ---------------------------------------------------------------------------
// Public: decks
// ---------------------------------------------------------------------------

std::size_t deck_count() {
  LockGuard lock;
  return g_state.decks.size();
}

const Deck *selected_deck() {
  LockGuard lock;
  if (g_state.decks.empty()) return nullptr;
  if (g_state.selected_deck < 0 || static_cast<std::size_t>(g_state.selected_deck) >= g_state.decks.size()) {
    return nullptr;
  }
  return &g_state.decks[static_cast<std::size_t>(g_state.selected_deck)];
}

bool select_deck(int slot, std::string *error) {
  LockGuard lock;
  for (std::size_t index = 0; index < g_state.decks.size(); ++index) {
    if (g_state.decks[index].slot == slot) {
      g_state.selected_deck = static_cast<int>(index);
      (void)error;
      return true;
    }
  }
  *error = "deck-slot-not-found";
  return false;
}

bool set_selected_deck(const Deck &deck, std::string *error) {
  LockGuard lock;
  if (!validate_deck_locked(deck, error)) return false;
  if (g_state.decks.empty()) {
    g_state.decks.push_back(deck);
    g_state.selected_deck = 0;
    return true;
  }
  if (g_state.selected_deck < 0 || static_cast<std::size_t>(g_state.selected_deck) >= g_state.decks.size()) {
    g_state.selected_deck = 0;
  }
  g_state.decks[static_cast<std::size_t>(g_state.selected_deck)] = deck;
  return true;
}

bool set_deck(int slot, const int *cards, std::size_t count, int tower, std::string *error) {
  if (cards == nullptr || count != kDeckSize) {
    *error = "cards-must-be-8";
    return false;
  }
  Deck deck;
  deck.slot = slot;
  deck.selected_index = 0;
  deck.mode_key = "slot-" + std::to_string(slot);
  deck.tower = tower;
  for (int index = 0; index < kDeckSize; ++index) {
    deck.cards[index] = cards[index];
    deck.selected_form[index] = 0;
  }
  LockGuard lock;
  if (!validate_deck_locked(deck, error)) return false;
  for (auto &existing : g_state.decks) {
    if (existing.slot == slot) {
      existing = deck;
      return true;
    }
  }
  if (g_state.decks.size() >= kMaxDeckModes) {
    *error = "deck-capacity";
    return false;
  }
  g_state.decks.push_back(deck);
  if (g_state.selected_deck < 0 || static_cast<std::size_t>(g_state.selected_deck) >= g_state.decks.size()) {
    g_state.selected_deck = static_cast<int>(g_state.decks.size()) - 1;
  }
  return true;
}

bool set_deck_form(int card_index, int form, std::string *error) {
  if (card_index < 0 || card_index >= kDeckSize || form < 0 || form > 2) {
    *error = "invalid-form";
    return false;
  }
  LockGuard lock;
  if (g_state.decks.empty()) {
    *error = "no-local-deck";
    return false;
  }
  if (g_state.selected_deck < 0 || static_cast<std::size_t>(g_state.selected_deck) >= g_state.decks.size()) {
    g_state.selected_deck = 0;
  }
  Deck &deck = g_state.decks[static_cast<std::size_t>(g_state.selected_deck)];
  deck.selected_form[card_index] = form;
  if (!validate_deck_locked(deck, error)) {
    deck.selected_form[card_index] = 0;
    return false;
  }
  return true;
}

bool current_deck_json(std::string *json, std::string *error) {
  LockGuard lock;
  if (g_state.decks.empty()) {
    *error = "no-local-deck";
    return false;
  }
  if (g_state.selected_deck < 0 || static_cast<std::size_t>(g_state.selected_deck) >= g_state.decks.size()) {
    *error = "deck-selection-invalid";
    return false;
  }
  return deck_json_locked(g_state.decks[static_cast<std::size_t>(g_state.selected_deck)], json, error);
}

// local_app_scene.inc:100-152. Android reads g_local_deck_storage and returns
// {} when it is null (and again on every unreadable field). D18/E19: the
// document is now generated from the live engine deck storage/rule/deck
// objects bound by the Home owner (cold_home::engine_deck_document); the
// local codec is not a substitute for that input. It is queried only while
// the same Home owner is bound, so a battle/teardown never publishes a
// selection left over from an older owner.
std::string current_local_deck_json() {
  if (!home_deck_storage_bound()) return {};
  std::string json;
  if (!cold_home::engine_deck_document(&json)) return {};
  return json;
}

bool save_local_decks(std::string *error) {
  LockGuard lock;
  // local_deck_storage.inc:36-37: Android saves nothing when the engine deck
  // storage is not bound. The iOS equivalent is an empty local deck model.
  if (g_state.decks.empty()) return true;
  g_root = compute_root();
  if (!make_directories(g_root)) {
    *error = "state-directory-unavailable";
    return false;
  }
  bool changed = false;
  return write_envelope(join_path(g_root, kDeckFileName), kDeckMagic, serialize_decks_locked(), &g_state.deck_digest,
                        &changed, error);
}

namespace {

// local_deck_storage.inc:12-34. Shared with ensure_initialized_locked, which
// already holds g_mutex during startup, so the envelope decode cannot
// re-enter the public loader's LockGuard.
bool load_local_decks_unlocked(std::string *error) {
  g_root = compute_root();
  if (!make_directories(g_root)) {
    *error = "state-directory-unavailable";
    return false;
  }
  std::string payload;
  std::uint64_t digest = 0;
  if (!read_envelope(join_path(g_root, kDeckFileName), kDeckMagic, kDeckMinBytes, kDeckMaxBytes, &payload, &digest,
                     error)) {
    return false;
  }
  if (!payload_has_format(payload)) {
    *error = "invalid-codec";
    return false;
  }
  apply_decks_payload(payload);
  g_state.deck_digest = digest;
  g_state.decks_restored = true;
  return true;
}

}  // namespace

bool load_local_decks(std::string *error) {
  LockGuard lock;
  return load_local_decks_unlocked(error);
}

// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------


// live in the cold-home TU (probe_cold_home_scene.inc), which owns the Home /
// deck-storage objects and the engine call gate:





// Keeping a second stub spelling here would let a caller bypass the real
// codec, so there is exactly one implementation of each original symbol.

std::string decks_status_json() {
  LockGuard lock;
  std::string out = "{\"count\":";
  appendf(&out, "%zu", g_state.decks.size());
  out += ",\"selected\":";
  appendf(&out, "%d", g_state.decks.empty() ? -1 : g_state.selected_deck);
  out += ",\"restored\":";
  out += g_state.decks_restored ? "true" : "false";
  out += ",\"digest\":\"";
  appendf(&out, "0x%016llx", static_cast<unsigned long long>(g_state.deck_digest));
  out += "\",\"path\":";
  out += json_quote(join_path(g_root, kDeckFileName));
  out += ",\"codec\":";
  out += json_quote(kCodecName);
  out += "}";
  return out;
}

namespace {

// cold_home_scene.inc:45-62/:76-121 default fill, shared by the public seeder
// and bind_home_deck_storage (already holding g_mutex).
bool seed_default_decks_locked(std::string *error) {
  Deck deck = default_deck();
  if (!validate_deck_locked(deck, error)) return false;
  g_state.decks.clear();
  g_state.selected_deck = 0;
  // cold_home_scene.inc:45-62 inserts the one default deck; :76-121 inserts
  // one saved deck per mode, each carrying the same eight cards and the same
  // selected key.  The local model stores the four mode decks; the default
  // document stays derivable through cold_home_deck_doc().
  for (int mode = 1; mode <= 4; ++mode) {
    Deck saved = deck;
    saved.slot = mode;
    saved.mode_key = "mode-" + std::to_string(mode);
    saved.selected_form[0] = 0;
    g_state.decks.push_back(saved);
  }
  return true;
}

}  // namespace

bool seed_default_decks(std::string *error) {
  LockGuard lock;
  return seed_default_decks_locked(error);
}

// E19: bind the probe document owner to the engine deck storage. The owner
// follows the engine pointer unconditionally (cold_home_scene.inc:208 assigns
// g_local_deck_storage = deck_storage after the restore/default-fill branch),
// so a local store fault must not suppress the engine-owned document. Since


// cold-home caller passes nullptr and this helper only binds/seeds the probe
// text model for the probe verbs.
bool bind_home_deck_storage(void *storage, bool *restored, std::string *error) {
  LockGuard lock;
  // The owner follows the engine storage, never the local seed result.
  g_home_deck_storage = storage;
  if (restored != nullptr) *restored = false;
  if (storage == nullptr) return false;
  std::string local_error;
  (void)ensure_initialized_locked(&local_error);
  bool seeded = false;
  if (g_state.decks.empty()) {
    std::string seed_error;
    if (!seed_default_decks_locked(&seed_error)) {
      // Local seeding is the document-side convenience for the same fill;
      // the engine home/deck object is already owned above. Report the local
      // error but keep the owner, matching the Android unconditional assign.
      if (error != nullptr) *error = seed_error;
      return false;
    }
    seeded = true;
  }
  if (restored != nullptr) *restored = g_state.decks_restored && !seeded;
  return true;
}

void clear_home_deck_storage() {
  LockGuard lock;
  g_home_deck_storage = nullptr;
}

bool home_deck_storage_bound() {
  LockGuard lock;
  return g_home_deck_storage != nullptr;
}

// ---------------------------------------------------------------------------
// Public: cosmetics
// ---------------------------------------------------------------------------

Cosmetics cosmetics_snapshot() {
  LockGuard lock;
  return g_state.cosmetics;
}

bool equip_emote(int slot, int emote_id, std::string *error) {
  LockGuard lock;
  seed_cosmetics_defaults_locked();
  if (slot < 0 || slot >= static_cast<int>(kEmoteSlots)) {
    *error = "emote-slot-range";
    return false;
  }
  if (emote_id >= 0) {
    bool owned = false;
    for (int index = 0; index < g_state.cosmetics.emote_owned_count; ++index) {
      if (g_state.cosmetics.emote_owned[index] == emote_id) owned = true;
    }
    if (!owned) {
      *error = "emote-not-owned";
      return false;
    }
  }
  g_state.cosmetics.emote_equipped[slot] = emote_id;
  return true;
}

bool current_cosmetics_json(std::string *json) {
  LockGuard lock;
  *json = cosmetics_json_locked();
  return true;
}

// local_cosmetics.inc:9-19. Android encodes one live Home cosmetics object
// through libg's JSON writer; the portable equivalent serialises one part of
// the probe snapshot with the same field names (owned/equipped, owned/selected,
// bg/fg). Unknown kinds return {} rather than inventing a document.
std::string local_cosmetic_object_json(const Cosmetics &cosmetics, int kind) {
  if (!cosmetics.seeded) return "{}";
  std::string out;
  if (kind == 0) {
    out = "{\"owned\":[";
    out += csv_ints(cosmetics.emote_owned, static_cast<std::size_t>(cosmetics.emote_owned_count));
    out += "],\"equipped\":[";
    for (std::size_t slot = 0; slot < kEmoteSlots; ++slot) {
      if (slot != 0) out.push_back(',');
      appendf(&out, "%d", cosmetics.emote_equipped[slot]);
    }
    out += "]}";
    return out;
  }
  if (kind == 1) {
    out = "{\"owned\":[";
    out += csv_ints(cosmetics.skin_owned, static_cast<std::size_t>(cosmetics.skin_owned_count));
    out += "],\"selected\":";
    appendf(&out, "%d", cosmetics.skin_selected);
    out.push_back('}');
    return out;
  }
  if (kind == 2) {
    out = "{\"bg\":";
    appendf(&out, "%d", cosmetics.banner_background);
    out += ",\"fg\":";
    appendf(&out, "%d", cosmetics.banner_foreground);
    out.push_back('}');
    return out;
  }
  return "{}";
}

// local_cosmetics.inc:22-32. Android returns {} when the Home cosmetics object
// is not bound; the iOS equivalent is an unseeded snapshot.
std::string current_local_cosmetics_json() {
  LockGuard lock;
  // local_cosmetics.inc:22-34. One implementation, shared with the deck
  // document (deck_json_locked) and the local-cosmetics-json verb.
  return cosmetics_json_locked();
}

namespace {

// local_cosmetics.inc:36-58. Shared with ensure_initialized_locked, which
// already holds g_mutex during startup, so the envelope decode cannot re-enter
// the public loader's LockGuard.
bool load_local_cosmetics_unlocked(std::string *error) {
  g_root = compute_root();
  if (!make_directories(g_root)) {
    *error = "state-directory-unavailable";
    return false;
  }
  std::string payload;
  std::uint64_t digest = 0;
  if (!read_envelope(join_path(g_root, kCosmeticFileName), kCosmeticMagic, kCosmeticMinBytes, kCosmeticMaxBytes,
                     &payload, &digest, error)) {
    return false;
  }
  if (!payload_has_format(payload)) {
    *error = "invalid-codec";
    return false;
  }
  apply_cosmetics_payload(payload);
  g_state.cosmetic_digest = digest;
  g_state.cosmetics_restored = true;
  return true;
}

}  // namespace

bool load_local_cosmetics(std::string *error) {
  LockGuard lock;
  return load_local_cosmetics_unlocked(error);
}

bool save_local_cosmetics(std::string *error) {
  LockGuard lock;
  // local_cosmetics.inc:60-61: Android saves nothing when the deck storage or
  // the Home cosmetics object is not bound. The iOS equivalent is an unseeded
  // local cosmetics model.
  if (!g_state.cosmetics.seeded) return true;
  g_root = compute_root();
  if (!make_directories(g_root)) {
    *error = "state-directory-unavailable";
    return false;
  }
  bool changed = false;
  return write_envelope(join_path(g_root, kCosmeticFileName), kCosmeticMagic, serialize_cosmetics_locked(),
                        &g_state.cosmetic_digest, &changed, error);
}

bool unlock_local_cosmetics(const int *available_emotes, std::size_t emote_count,
                            const int *default_emotes, std::size_t default_count,
                            const int *collectable_skins, std::size_t skin_count,
                            const int *enabled_banners, std::size_t banner_count, std::string *error) {
  // local_cosmetics.inc:85-86: Android restores the persisted Home cosmetics
  // before it applies the unlock rules; a missing/corrupt file leaves the
  // in-memory defaults usable (restored=false). load_local_cosmetics takes the
  // same mutex, so it runs before this function's LockGuard.
  std::string load_error;
  const bool restored = load_local_cosmetics(&load_error);
  LockGuard lock;
  seed_cosmetics_defaults_locked();
  if (available_emotes != nullptr) {
    for (std::size_t index = 0; index < emote_count; ++index) {
      const int id = available_emotes[index];
      bool owned = false;
      for (int owned_index = 0; owned_index < g_state.cosmetics.emote_owned_count; ++owned_index) {
        if (g_state.cosmetics.emote_owned[owned_index] == id) owned = true;
      }
      if (!owned) {
        if (g_state.cosmetics.emote_owned_count >= static_cast<int>(kMaxOwned)) {
          *error = "emote-capacity";
          return false;
        }
        g_state.cosmetics.emote_owned[g_state.cosmetics.emote_owned_count++] = id;
      }
    }
  }
  if (!restored && default_emotes != nullptr) {
    int defaults = 0;
    for (std::size_t index = 0; index < default_count && defaults < static_cast<int>(kEmoteSlots); ++index) {
      g_state.cosmetics.emote_equipped[defaults++] = default_emotes[index];
    }
  }
  if (collectable_skins != nullptr) {
    for (std::size_t index = 0; index < skin_count; ++index) {
      const int id = collectable_skins[index];
      bool owned = false;
      for (int owned_index = 0; owned_index < g_state.cosmetics.skin_owned_count; ++owned_index) {
        if (g_state.cosmetics.skin_owned[owned_index] == id) owned = true;
      }
      if (!owned) {
        if (g_state.cosmetics.skin_owned_count >= static_cast<int>(kMaxOwned)) {
          *error = "skin-capacity";
          return false;
        }
        g_state.cosmetics.skin_owned[g_state.cosmetics.skin_owned_count++] = id;
      }
    }
  }
  if (enabled_banners != nullptr) {
    for (std::size_t index = 0; index < banner_count; ++index) {
      const int id = enabled_banners[index];
      bool owned = false;
      for (int owned_index = 0; owned_index < g_state.cosmetics.banner_owned_count; ++owned_index) {
        if (g_state.cosmetics.banner_owned[owned_index] == id) owned = true;
      }
      if (!owned) {
        if (g_state.cosmetics.banner_owned_count >= static_cast<int>(kMaxOwned)) {
          *error = "banner-capacity";
          return false;
        }
        g_state.cosmetics.banner_owned[g_state.cosmetics.banner_owned_count++] = id;
      }
    }
  }
  // local_cosmetics.inc:126,138: no unread reward badges after a local unlock.
  g_state.cosmetics.unread_reward_badges = 0;
  g_state.cosmetics.seeded = true;
  return true;
}

std::string cosmetics_status_json() {
  LockGuard lock;
  std::string out = "{\"seeded\":";
  out += g_state.cosmetics.seeded ? "true" : "false";
  out += ",\"restored\":";
  out += g_state.cosmetics_restored ? "true" : "false";
  out += ",\"emotesOwned\":";
  appendf(&out, "%d", g_state.cosmetics.emote_owned_count);
  out += ",\"skinsOwned\":";
  appendf(&out, "%d", g_state.cosmetics.skin_owned_count);
  out += ",\"bannersOwned\":";
  appendf(&out, "%d", g_state.cosmetics.banner_owned_count);
  out += ",\"digest\":\"";
  appendf(&out, "0x%016llx", static_cast<unsigned long long>(g_state.cosmetic_digest));
  out += "\",\"path\":";
  out += json_quote(join_path(g_root, kCosmeticFileName));
  out += ",\"codec\":";
  out += json_quote(kCodecName);
  out += "}";
  return out;
}

// ---------------------------------------------------------------------------
// Public: cold Home data paths
// ---------------------------------------------------------------------------

std::string cold_home_deck_doc(std::string *error) {
  const Deck deck = default_deck();
  {
    LockGuard lock;
    if (!validate_deck_locked(deck, error)) return {};
  }
  std::string out = "{\"point\":\"fill_cold_home_deck\",\"cardCount\":";
  appendf(&out, "%d", kDeckSize);
  out += ",\"cards\":[";
  for (int slot = 0; slot < kDeckSize; ++slot) {
    if (slot != 0) out.push_back(',');
    appendf(&out, "%d", deck.cards[slot]);
  }
  out += "],\"forms\":[";
  for (int slot = 0; slot < kDeckSize; ++slot) {
    const CardEntry *entry = find_card(deck.cards[slot]);
    if (slot != 0) out.push_back(',');
    appendf(&out, "%d", entry->forms);
  }
  out += "],\"names\":[";
  for (int slot = 0; slot < kDeckSize; ++slot) {
    if (slot != 0) out.push_back(',');
    out += json_quote(name_for(deck.cards[slot]));
  }
  out += "],\"tower\":";
  appendf(&out, "%d", deck.tower);
  out += ",\"towerLevel\":";
  appendf(&out, "%d", find_support(deck.tower)->level);
  out += ",\"supportDocument\":";
  out += json_quote("{\"d\":159000000,\"l\":10,\"t\":0,\"c\":0,\"newu\":false,\"newf\":false}");
  out += ",\"deckDocument\":";
  std::string json;
  {
    LockGuard lock;
    std::string local_error;
    if (!deck_json_locked(deck, &json, &local_error)) json.clear();
  }
  out += json.empty() ? "null" : json;
  out += "}";
  return out;
}

std::string cold_home_proxy_doc(int count, std::string *error) {
  if (count < 0) count = 0;
  if (count > 16) count = 16;
  std::string out = "{\"point\":\"fill_cold_home_deck_proxy\",\"count\":";
  appendf(&out, "%d", count);
  out += ",\"slots\":[";
  for (int slot = 0; slot < count; ++slot) {
    if (slot != 0) out.push_back(',');
    out += cold_home_deck_doc(error);
    if (!error->empty()) return {};
  }
  out += "],\"countField\":";
  appendf(&out, "%d", count);
  out += "}";
  return out;
}

std::string cold_home_saved_decks_doc(std::string *error) {
  {
    LockGuard lock;
    if (g_state.decks.empty()) {
      Deck deck = default_deck();
      if (!validate_deck_locked(deck, error)) return {};
      g_state.selected_deck = 0;
      for (int mode = 1; mode <= 4; ++mode) {
        Deck saved = deck;
        saved.slot = mode;
        saved.mode_key = "mode-" + std::to_string(mode);
        g_state.decks.push_back(saved);
      }
    }
  }
  LockGuard lock;
  std::string out = "{\"point\":\"fill_cold_saved_decks\",\"modes\":";
  appendf(&out, "%zu", g_state.decks.size());
  out += ",\"items\":[";
  for (std::size_t index = 0; index < g_state.decks.size(); ++index) {
    const Deck &deck = g_state.decks[index];
    if (index != 0) out.push_back(',');
    out += "{\"mode\":";
    appendf(&out, "%zu", index);
    out += ",\"deckKey\":";
    out += json_quote(deck.mode_key);
    out += ",\"existing\":false,\"willInsert\":true,\"cards\":[";
    for (int slot = 0; slot < kDeckSize; ++slot) {
      if (slot != 0) out.push_back(',');
      appendf(&out, "%d", deck.cards[slot]);
    }
    out += "],\"tower\":";
    appendf(&out, "%d", deck.tower);
    out += ",\"selected\":0}";
  }
  out += "]}";
  return out;
}

std::string cold_home_collection_doc(std::string *error) {
  (void)error;
  std::string out = "{\"point\":\"collection_ctor_attach\",\"cardCount\":";
  appendf(&out, "%zu", sizeof(kCatalog) / sizeof(kCatalog[0]));
  out += ",\"cards\":[";
  for (std::size_t index = 0; index < sizeof(kCatalog) / sizeof(kCatalog[0]); ++index) {
    const CardEntry &entry = kCatalog[index];
    if (index != 0) out.push_back(',');
    out += "{\"d\":";
    appendf(&out, "%d", entry.id);
    out += ",\"t\":0,\"l\":";
    appendf(&out, "%d", entry.level);
    out += ",\"el\":";
    appendf(&out, "%d", entry.forms);
    out += ",\"c\":0}";
  }
  out += "],\"supportCount\":";
  appendf(&out, "%zu", sizeof(kSupport) / sizeof(kSupport[0]));
  out += ",\"support\":[";
  for (std::size_t index = 0; index < sizeof(kSupport) / sizeof(kSupport[0]); ++index) {
    const CardEntry &entry = kSupport[index];
    if (index != 0) out.push_back(',');
    out += "{\"d\":";
    appendf(&out, "%d", entry.id);
    out += ",\"l\":";
    appendf(&out, "%d", entry.level);
    out += ",\"t\":0,\"c\":0,\"newu\":false,\"newf\":false}";
  }
  out += "],\"insertOrder\":\"catalog-then-support\"}";
  return out;
}

std::string cold_home_restrictions_doc(std::string *error) {
  (void)error;
  std::string out = "{\"point\":\"restrictions_decode\",\"streamSize\":128,\"entries\":7,\"values\":[";
  for (int index = 0; index < 7; ++index) {
    if (index != 0) out.push_back(',');
    out += "false";
  }
  out += "],\"indexed\":7,\"shape\":\"neutral-rule-objects\"}";
  return out;
}

std::string cold_home_support_doc(std::string *error) {
  (void)error;
  std::string out = "{\"point\":\"support_cards\",\"supportCount\":";
  appendf(&out, "%zu", sizeof(kSupport) / sizeof(kSupport[0]));
  out += ",\"support\":[";
  for (std::size_t index = 0; index < sizeof(kSupport) / sizeof(kSupport[0]); ++index) {
    const CardEntry &entry = kSupport[index];
    if (index != 0) out.push_back(',');
    out += "{\"id\":";
    appendf(&out, "%d", entry.id);
    out += ",\"level\":";
    appendf(&out, "%d", entry.level);
    out += ",\"document\":";
    char document[128];
    std::snprintf(document, sizeof(document), "{\"d\":%d,\"l\":%d,\"t\":0,\"c\":0,\"newu\":false,\"newf\":false}",
                  entry.id, entry.level);
    out += json_quote(document);
    out += "}";
  }
  out += "]}";
  return out;
}

// ---------------------------------------------------------------------------
// Local session runtime + engine observer bodies (include-only modules).
// Declarations: probe_local_session.h, probe_local_engine_hooks.h.
// ---------------------------------------------------------------------------
#include "probe_local_session.inc"
#include "probe_local_engine_hooks.inc"
#include "local_home_navigation.inc"

}  // namespace localstate
}  // namespace crprobe

// ---------------------------------------------------------------------------

//
// Android parses the fixture with the engine JSON parser, looks up `battle`,
// `cmd` and `evt`, and calls inspect_pointer_array() on the last two. The libg
// parser and its vector layout have no iOS anchor, so this is the portable
// structural equivalent:
//   * root must be a JSON object;
//   * `battle` must be present and not the JSON literal null;
//   * `cmd` and `evt` must be present and be arrays of length zero.
// Duplicate keys follow JSON-object insertion semantics: the last occurrence
// wins, which is what lookup_json_member() observes after parsing.
// ---------------------------------------------------------------------------
namespace crprobe {
namespace localstate {
namespace {

constexpr int kFixtureMaxDepth = 256;

enum class FixtureJsonKind { kNull, kObject, kArray, kString, kNumber, kBool };

bool fixture_is_digit(char byte) { return byte >= '0' && byte <= '9'; }

class FixtureJsonParser {
 public:
  explicit FixtureJsonParser(const std::string &text) : text_(text) {}

  bool parse_document(bool *battle_seen, bool *battle_null, bool *cmd_seen,
                      bool *cmd_array, bool *cmd_empty, bool *evt_seen,
                      bool *evt_array, bool *evt_empty) {
    skip_ws();
    if (!consume('{')) return false;
    skip_ws();
    if (consume('}')) return at_end();
    for (;;) {
      std::string key;
      if (!parse_string(&key)) return false;
      skip_ws();
      if (!consume(':')) return false;
      skip_ws();
      FixtureJsonKind kind = FixtureJsonKind::kNull;
      bool empty = false;
      if (!parse_value(1, &kind, &empty)) return false;
      // Last occurrence wins, matching a parsed JSON object map.
      if (key == "battle") {
        *battle_seen = true;
        *battle_null = kind == FixtureJsonKind::kNull;
      } else if (key == "cmd") {
        *cmd_seen = true;
        *cmd_array = kind == FixtureJsonKind::kArray;
        *cmd_empty = kind == FixtureJsonKind::kArray && empty;
      } else if (key == "evt") {
        *evt_seen = true;
        *evt_array = kind == FixtureJsonKind::kArray;
        *evt_empty = kind == FixtureJsonKind::kArray && empty;
      }
      skip_ws();
      if (consume('}')) break;
      if (!consume(',')) return false;
      skip_ws();
    }
    return at_end();
  }

 private:
  bool at_end() {
    skip_ws();
    return position_ == text_.size();
  }

  void skip_ws() {
    while (position_ < text_.size()) {
      const char byte = text_[position_];
      if (byte != ' ' && byte != '\n' && byte != '\r' && byte != '\t') break;
      ++position_;
    }
  }

  bool consume(char expected) {
    if (position_ >= text_.size() || text_[position_] != expected) return false;
    ++position_;
    return true;
  }

  bool literal(const char *expected) {
    const std::size_t length = std::strlen(expected);
    if (text_.compare(position_, length, expected) != 0) return false;
    position_ += length;
    return true;
  }

  bool parse_string(std::string *out) {
    if (!consume('"')) return false;
    out->clear();
    while (position_ < text_.size()) {
      const char byte = text_[position_++];
      if (byte == '"') return true;
      if (byte == '\\') {
        if (position_ >= text_.size()) return false;
        const char escape = text_[position_++];
        switch (escape) {
          case '"': out->push_back('"'); break;
          case '\\': out->push_back('\\'); break;
          case '/': out->push_back('/'); break;
          case 'b': out->push_back('\b'); break;
          case 'f': out->push_back('\f'); break;
          case 'n': out->push_back('\n'); break;
          case 'r': out->push_back('\r'); break;
          case 't': out->push_back('\t'); break;
          case 'u': {
            if (position_ + 4 > text_.size()) return false;
            unsigned value = 0;
            for (int index = 0; index < 4; ++index) {
              const char digit = text_[position_++];
              value <<= 4;
              if (digit >= '0' && digit <= '9') {
                value |= static_cast<unsigned>(digit - '0');
              } else if (digit >= 'a' && digit <= 'f') {
                value |= static_cast<unsigned>(digit - 'a' + 10);
              } else if (digit >= 'A' && digit <= 'F') {
                value |= static_cast<unsigned>(digit - 'A' + 10);
              } else {
                return false;
              }
            }
            // Keys compared by this predicate are ASCII; keep the low byte
            // so an escaped ASCII key still matches.
            out->push_back(static_cast<char>(value & 0xFFu));
            break;
          }
          default: return false;
        }
        continue;
      }
      if (static_cast<unsigned char>(byte) < 0x20) return false;
      out->push_back(byte);
    }
    return false;
  }

  bool parse_number() {
    if (position_ < text_.size() && text_[position_] == '-') ++position_;
    if (position_ >= text_.size()) return false;
    if (text_[position_] == '0') {
      ++position_;
    } else if (text_[position_] >= '1' && text_[position_] <= '9') {
      while (position_ < text_.size() && fixture_is_digit(text_[position_])) ++position_;
    } else {
      return false;
    }
    if (position_ < text_.size() && text_[position_] == '.') {
      ++position_;
      if (position_ >= text_.size() || !fixture_is_digit(text_[position_])) return false;
      while (position_ < text_.size() && fixture_is_digit(text_[position_])) ++position_;
    }
    if (position_ < text_.size() && (text_[position_] == 'e' || text_[position_] == 'E')) {
      ++position_;
      if (position_ < text_.size() && (text_[position_] == '+' || text_[position_] == '-')) ++position_;
      if (position_ >= text_.size() || !fixture_is_digit(text_[position_])) return false;
      while (position_ < text_.size() && fixture_is_digit(text_[position_])) ++position_;
    }
    return true;
  }

  bool parse_object(int depth, FixtureJsonKind *kind) {
    if (depth > kFixtureMaxDepth) return false;
    *kind = FixtureJsonKind::kObject;
    skip_ws();
    if (consume('}')) return true;
    for (;;) {
      std::string key;
      if (!parse_string(&key)) return false;
      skip_ws();
      if (!consume(':')) return false;
      skip_ws();
      FixtureJsonKind child = FixtureJsonKind::kNull;
      bool child_empty = false;
      if (!parse_value(depth + 1, &child, &child_empty)) return false;
      skip_ws();
      if (consume('}')) return true;
      if (!consume(',')) return false;
      skip_ws();
    }
  }

  bool parse_array(int depth, FixtureJsonKind *kind, bool *empty) {
    if (depth > kFixtureMaxDepth) return false;
    *kind = FixtureJsonKind::kArray;
    *empty = false;
    skip_ws();
    if (consume(']')) {
      *empty = true;
      return true;
    }
    for (;;) {
      FixtureJsonKind child = FixtureJsonKind::kNull;
      bool child_empty = false;
      if (!parse_value(depth + 1, &child, &child_empty)) return false;
      skip_ws();
      if (consume(']')) return true;
      if (!consume(',')) return false;
      skip_ws();
    }
  }

  bool parse_value(int depth, FixtureJsonKind *kind, bool *empty) {
    if (depth > kFixtureMaxDepth) return false;
    skip_ws();
    if (position_ >= text_.size()) return false;
    const char byte = text_[position_];
    if (byte == '{') {
      ++position_;
      return parse_object(depth, kind);
    }
    if (byte == '[') {
      ++position_;
      return parse_array(depth, kind, empty);
    }
    if (byte == '"') {
      *kind = FixtureJsonKind::kString;
      std::string ignored;
      return parse_string(&ignored);
    }
    if (byte == 't') {
      *kind = FixtureJsonKind::kBool;
      return literal("true");
    }
    if (byte == 'f') {
      *kind = FixtureJsonKind::kBool;
      return literal("false");
    }
    if (byte == 'n') {
      *kind = FixtureJsonKind::kNull;
      return literal("null");
    }
    *kind = FixtureJsonKind::kNumber;
    return parse_number();
  }

  const std::string &text_;
  std::size_t position_ = 0;
};

}  // namespace

bool validate_empty_match_streams(const std::string &json_text, FixtureCheck *result) {
  if (result == nullptr) return false;
  bool battle_seen = false;
  bool battle_null = false;
  bool cmd_seen = false;
  bool cmd_array = false;
  bool cmd_empty = false;
  bool evt_seen = false;
  bool evt_array = false;
  bool evt_empty = false;
  FixtureJsonParser parser(json_text);
  if (!parser.parse_document(&battle_seen, &battle_null, &cmd_seen, &cmd_array, &cmd_empty,
                             &evt_seen, &evt_array, &evt_empty)) {
    result->error = "fixture-not-object";
    return false;
  }
  if (!battle_seen || battle_null) {
    result->error = "battle-missing";
    return false;
  }
  result->battle_present = true;
  if (!cmd_seen || !cmd_array) {
    result->error = "commands-missing";
    return false;
  }
  if (!cmd_empty) {
    result->error = "commands-not-empty";
    return false;
  }
  result->commands_empty = true;
  if (!evt_seen || !evt_array) {
    result->error = "events-missing";
    return false;
  }
  if (!evt_empty) {
    result->error = "events-not-empty";
    return false;
  }
  result->events_empty = true;
  return true;
}

}  // namespace localstate
}  // namespace crprobe
