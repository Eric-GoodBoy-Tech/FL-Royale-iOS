#include "probe_attestation.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <pthread.h>

#include <mach/mach.h>
#include <mach-o/dyld.h>
#include <unistd.h>

// Android's process_maps_contains reads /proc/self/maps. iOS has no procfs,
// but the kernel publishes the same fact per VM region: proc_regionfilename
// returns the path that backs a region. The symbol is exported by
// libsystem_kernel.dylib in the iPhoneOS SDK (usr/lib/libproc.tbd) and by
// libproc on macOS/macCatalyst; only the iOS header is absent.
#if __has_include(<libproc.h>)
#include <libproc.h>
#else
extern "C" int proc_regionfilename(int pid, uint64_t address, void *buffer, uint32_t buffersize);
#endif

#include "probe_bootstrap.h"
#include "probe_engine_bridge.h"
#include "probe_image_digest.h"
#include "probe_log.h"
#include "probe_protocol.h"
#include "probe_render_gate.h"
#include "probe_hook.h"
#include "probe_sha256.h"
#include "probe_stage.h"

namespace crprobe {

namespace {

const char *json_boolean(bool value) { return value ? "true" : "false"; }

// C13 ratified option A: the iOS/Mach-O wire version.  v1 remains parseable by
// the Python consumer; this probe emits v2 only.
constexpr const char *kRunnerAttestationVersionV2 = kAttestationVersion;

// content_version is embedded unquoted-escaped in the identity record, exactly
// like the Android probe's is_json_token() gate.
bool is_safe_token(const char *value) {
  if (value == nullptr || *value == '\0') return false;
  for (const char *cursor = value; *cursor; ++cursor) {
    const char character = *cursor;
    const bool allowed = (character >= '0' && character <= '9') || (character >= 'a' && character <= 'z') ||
                         (character >= 'A' && character <= 'Z') || character == '.' || character == '_' ||
                         character == '-';
    if (!allowed) return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// runner-attestation.v2 carrier latch (C13 D3: install -> latch -> serve)
// ---------------------------------------------------------------------------
// The five contractual hook names are ordered exactly like contracts.py
// _RUNNER_HOOKS / hook_names().  A carrier is the mechanism that carries the
// hook contract: this Mach-O build really installs one ObjC swizzle
// (render_gate); the other four are probe-owned calls (probe-call), which is a
// substitute carrier and NOT an inline/GOT/ObjC installation.  The two
// blocked carriers (native_replay_runner, replay_json_setter) stay
// probe-call: their anchors exist, but the image pin forbids the inline
// suppression hook and configure has no hook/forward path.
//
// The latch has exactly one writer: the first latch_runner_carriers() call
// from bootstrap_once().  After that the snapshot is immutable, so every
// attest in the process reports the same hooks/carriers/capabilities/digest.
// An attest issued before the latch returns "attestation-not-ready" instead of
// freezing a partial snapshot.
struct CarrierSnapshot {
  bool hook_install_ok;
  bool hooks[5];
  bool capabilities[5];
  char carriers[5][16];
};

pthread_mutex_t g_carrier_latch_mutex = PTHREAD_MUTEX_INITIALIZER;
bool g_carrier_latch_closed = false;
CarrierSnapshot g_carrier_snapshot = {};

void copy_carrier(char out[16], const char *value) {
  std::snprintf(out, 16, "%s", value != nullptr ? value : "absent");
}

// A located, non-fixture anchor.  TEST-ONLY fixture overrides must never make a
// production carrier look present.
bool live_anchor(const char *name, bool require_function) {
  if (name == nullptr) return false;
  if (std::strstr(offset_status(name), "TEST-ONLY") != nullptr) return false;
  std::uint64_t value = 0;
  const char *gap = "";
  if (!offset_lookup(name, &value, &gap)) return false;
  if (require_function && std::strcmp(offset_kind(name), "function") != 0) return false;
  return true;
}

// The offline-suppression setter carrier: the build-time 0x18294 site word and
// the shared cave stamp/code hash must verify on the live image, and the setter
// gate is default-on.  This predicate does NOT cover the diagnostic
// CRPROBE_OFFLINE_SUPPRESS* switches being off: with diagnostics disabled
// arm_offline_error_suppression() publishes no slot, yet the build-time proof
// still holds and the carrier can report present.  The slot publication itself
// is performed by arm_offline_error_suppression() before this latch; a
// stale/unpatched image fails closed here.
bool setter_buildtime_carrier() {
  EngineImage image = {};
  engine_image(&image);
  if (!image.located) return false;
  const NativeHookSite site = {buildtime_patch::kSetterSiteOffset, buildtime_patch::kSetterSiteWord, "setter"};
  return verify_native_hook_site(image.base, site) && verify_native_hook_cave(image.base);
}

void compute_carrier_snapshot(CarrierSnapshot *out) {
  if (out == nullptr) return;
  std::memset(out, 0, sizeof(*out));
  const bool attached = engine_attached();

  // C13 D2.1/D2.2: the carrier flag is "wiring existence", not "the hook
  
  // real install receipt for each: the four build-time runner carriers
  // (load/step/runner/replay setter: entry branches + verified slots) and the
  // render gate. When a build-time receipt is absent (unpatched/stale image),
  // the probe-owned call path is still the C13 D2.1 substitute carrier, so the
  // value degrades to probe-call instead of claiming an install.
  const bool load_anchors =
      attached && live_anchor("kJsonParse", true) && live_anchor("kLocationParserOffset", true) &&
      live_anchor("kLocationIntegerKeyFactoryOffset", true) && live_anchor("kLoadReplay", true) &&
      live_anchor("kGameStateConstructorOffset", true) && live_anchor("kGameStateSetupOffset", true) &&
      live_anchor("kGameStateContextAHolderOffset", false) &&
      live_anchor("kGameStateContextBFactory", true);
  const bool step_anchors = attached && live_anchor("kGameStateStepEntryOffset", true) &&
                            live_anchor("kManagerTickFieldOffset", false);
  const bool runner_anchor = attached && live_anchor("kNativeReplayRunnerOffset", true);
  // R03-F06: the offsets row for the replay setter carries an empty kind, so this
  // presence test must not require kind==function; otherwise an unpatched image
  // reports absent instead of the approved C13 D2.1 probe-call substitute.
  const bool setter_path = attached && live_anchor("kReplayJsonSetterOffset", false);
  // Install receipts, never the runtime `armed` flag: `armed` is a scene/
  // commit state that is false at latch time (C03 defect F05).
  const bool load_installed = runner_hook_carrier_installed("game_state_load");
  const bool step_installed = runner_hook_carrier_installed("game_state_step");
  const bool patched_runner_image = probe_native_step_image_present();
  const bool step_probe_call = step_anchors && !patched_runner_image;
  const bool runner_installed = runner_hook_carrier_installed("native_replay_runner");
  const bool setter_installed = runner_hook_carrier_installed("replay_json_setter");
  // render_gate: the one real installation. Force one install attempt at latch
  // time and latch the result. Only the latched carrier flag is permanent (no
  // retry, no flip): crprobe_render_gate_available() may still install the gate
  // later, and this snapshot intentionally never re-reads it, so a late install
  // under-reports rather than flipping the digest.
  const bool render_carrier = crprobe_render_gate_install() != 0;
  copy_carrier(out->carriers[0], load_installed ? "inline" : (load_anchors ? "probe-call" : "absent"));
  copy_carrier(out->carriers[1], step_installed ? "inline" : (step_probe_call ? "probe-call" : "absent"));
  copy_carrier(out->carriers[2], runner_installed ? "inline" : (runner_anchor ? "probe-call" : "absent"));
  copy_carrier(out->carriers[3], render_carrier ? "objc-swizzle" : "absent");
  copy_carrier(out->carriers[4], setter_installed ? "inline" : (setter_path ? "probe-call" : "absent"));
  for (int index = 0; index < 5; ++index) {
    out->hooks[index] = std::strcmp(out->carriers[index], "absent") != 0;
  }
  // Current images carry all nine slots from the original runner table.
  // Older images retain the approved probe-call carrier terms.
  out->hook_install_ok = !patched_runner_image || runner_hook_table_published();
  for (int index = 0; index < 5; ++index) out->hook_install_ok = out->hook_install_ok && out->hooks[index];

  // Capability derivation (C13 D2.2): each capability is its carrier terms plus
  // the ratified anchor terms. The pending-event setter term now uses the real
  // build-time slot receipt (offline_error_suppression_armed) instead of a bare
  // anchor lookup.
  auto carrier_present = [out](int index) { return std::strcmp(out->carriers[index], "absent") != 0; };
  const bool load_carrier = carrier_present(0);
  const bool step_carrier = carrier_present(1);
  const bool runner_carrier = carrier_present(2);
  const bool render_carrier_present = carrier_present(3);
  const bool setter_carrier = carrier_present(4);
  // C13 D2.2 carrier terms, not anchors: headless = carrier(load) &&
  // carrier(step); native_render = carrier(native_replay_runner) &&
  // carrier(replay_json_setter) && carrier(render_gate) && the Android
  // pending-event setter term && the four controller anchors + manager getter.
  const bool headless = load_carrier && step_carrier && live_anchor("kGameStateNewOffset", false) &&
                        live_anchor("kGameStateConstructorOffset", true) &&
                        live_anchor("kGameStateSetupOffset", true);
  const bool controller_carrier =
      live_anchor("kReplayBattleControllerLifecycleOffset", false) &&
      live_anchor("kReplayBattleControllerFullUpdateOffset", true) &&
      live_anchor("kReplayBattleControllerClockOffset", false) &&
      live_anchor("kReplayBattleControllerAlternateUpdateOffset", true) &&
      live_anchor("kReplayManagerGetterOffset", true);
  const bool pending_event_setter_carrier =
      live_anchor("kGameAppPendingEventSetterOffset", true) && setter_buildtime_carrier() &&
      offline_error_suppression_armed();
  out->capabilities[0] = headless;
  out->capabilities[1] = runner_carrier && setter_carrier && render_carrier_present &&
                         pending_event_setter_carrier && controller_carrier;
  out->capabilities[2] = headless && live_anchor("kStateSnapshotOffset", true) &&
                         live_anchor("kGameStateDeserializeHeaderOffset", true) &&
                         live_anchor("kGameStateDeserializeBodyOffset", true);
  out->capabilities[3] = headless && live_anchor("kGameStateTickOffset", true);
  out->capabilities[4] = headless && live_anchor("kLogicCommandParseOffset", true) &&
                         live_anchor("kLogicCommandAppendOffset", true) &&
                         live_anchor("kLogicCommandQueueConstructorOffset", true);
}

}  // namespace

bool latch_runner_carriers() {
  pthread_mutex_lock(&g_carrier_latch_mutex);
  if (!g_carrier_latch_closed) {
    CarrierSnapshot computed = {};
    compute_carrier_snapshot(&computed);
    g_carrier_snapshot = computed;
    g_carrier_latch_closed = true;
    CRPROBE_LOGI("carrier latch: hooks=%d/%d carriers=%s,%s,%s,%s,%s",
                 (computed.hooks[0] ? 1 : 0) + (computed.hooks[1] ? 1 : 0) + (computed.hooks[2] ? 1 : 0) +
                     (computed.hooks[3] ? 1 : 0) + (computed.hooks[4] ? 1 : 0),
                 5, computed.carriers[0], computed.carriers[1], computed.carriers[2], computed.carriers[3],
                 computed.carriers[4]);
    crprobe::stage_note("0", "carrier-latch", "closed (single writer; install -> latch -> serve)");
  }
  const bool closed = g_carrier_latch_closed;
  pthread_mutex_unlock(&g_carrier_latch_mutex);
  return closed;
}

bool runner_carrier_latch_ready() {
  pthread_mutex_lock(&g_carrier_latch_mutex);
  const bool closed = g_carrier_latch_closed;
  pthread_mutex_unlock(&g_carrier_latch_mutex);
  return closed;
}

namespace {

// ---------------------------------------------------------------------------
// Content identity from the real iOS app bundle
// ---------------------------------------------------------------------------
// Android collect_runner_attestation() hashes two shipped files
// (fingerprint.json + assets.scdb) and reads version/sha out of the JSON.
// iOS ships the same two files inside the .app (res/), so the SAME fields are
// filled by hashing the SAME bytes -- nothing is synthesized. When a file is
// not present the corresponding field stays empty. content_ready comes from
// the same holder -> context+0x6e8 predicate Android reads at :1365, and
// content_assets_mapped comes from the per-VM-region backing path (below).
constexpr std::size_t kMaxContentFileBytes = 32u * 1024u * 1024u;
constexpr const char *kFingerprintName = "fingerprint.json";
constexpr const char *kAssetsName = "assets.scdb";

bool file_readable(const char *path) {
  if (path == nullptr || *path == '\0') return false;
  std::FILE *file = std::fopen(path, "rb");
  if (file == nullptr) return false;
  std::fclose(file);
  return true;
}

// Bounded slurp. Caller owns the buffer (std::free).
bool read_text_file(const char *path, char **data_out, std::size_t *size_out) {
  if (path == nullptr || data_out == nullptr || size_out == nullptr) return false;
  *data_out = nullptr;
  *size_out = 0;
  std::FILE *file = std::fopen(path, "rb");
  if (file == nullptr) return false;
  if (std::fseek(file, 0, SEEK_END) != 0) {
    std::fclose(file);
    return false;
  }
  const long length = std::ftell(file);
  if (length < 0 || static_cast<std::size_t>(length) > kMaxContentFileBytes) {
    std::fclose(file);
    return false;
  }
  std::rewind(file);
  const std::size_t size = static_cast<std::size_t>(length);
  char *data = static_cast<char *>(std::malloc(size + 1));
  if (data == nullptr) {
    std::fclose(file);
    return false;
  }
  const std::size_t read = std::fread(data, 1, size, file);
  const bool finished = read == size && std::ferror(file) == 0;
  std::fclose(file);
  if (!finished) {
    std::free(data);
    return false;
  }
  data[size] = '\0';
  *data_out = data;
  *size_out = size;
  return true;
}

// Port of the Android probe's extract_last_json_string(): the LAST occurrence
// of "<key>": "<value>" wins, which is the top-level field in the shipped
// fingerprint.json (per-file records appear earlier in the document).
bool extract_last_json_string(const char *json, const char *key, char *output, std::size_t output_size) {
  if (json == nullptr || key == nullptr || output == nullptr || output_size == 0) return false;
  output[0] = '\0';
  char needle[128] = {};
  const int needle_size = std::snprintf(needle, sizeof(needle), "\"%s\"", key);
  if (needle_size <= 0 || static_cast<std::size_t>(needle_size) >= sizeof(needle)) return false;
  const char *cursor = json;
  const char *last_value = nullptr;
  std::size_t last_size = 0;
  while ((cursor = std::strstr(cursor, needle)) != nullptr) {
    const char *value = cursor + needle_size;
    while (*value == ' ' || *value == '\t' || *value == '\r' || *value == '\n') ++value;
    if (*value++ != ':') {
      cursor += needle_size;
      continue;
    }
    while (*value == ' ' || *value == '\t' || *value == '\r' || *value == '\n') ++value;
    if (*value++ != '"') {
      cursor += needle_size;
      continue;
    }
    const char *end = value;
    while (*end != '\0' && *end != '"' && *end != '\\') ++end;
    if (*end == '"') {
      last_value = value;
      last_size = static_cast<std::size_t>(end - value);
    }
    cursor += needle_size;
  }
  if (last_value == nullptr || last_size == 0 || last_size >= output_size) return false;
  std::memcpy(output, last_value, last_size);
  output[last_size] = '\0';
  return true;
}

// The app bundle root: everything up to and including the last ".app" path
// segment of the running main executable. iOS uses <bundle>/<exe> and
// macCatalyst uses <bundle>/Contents/MacOS/<exe>; both end the root at ".app".
bool bundle_root(const char *executable, char *out, std::size_t capacity) {
  if (executable == nullptr || out == nullptr || capacity == 0) return false;
  out[0] = '\0';
  const char *last = nullptr;
  for (const char *cursor = executable; (cursor = std::strstr(cursor, ".app")) != nullptr; ++cursor) {
    const char next = cursor[4];
    if (next == '/' || next == '\0') last = cursor + 4;
  }
  if (last == nullptr) return false;
  const std::size_t length = static_cast<std::size_t>(last - executable);
  if (length >= capacity) return false;
  std::memcpy(out, executable, length);
  out[length] = '\0';
  return true;
}

// Directories that can hold fingerprint.json / assets.scdb, in the order the
// client actually uses them. Error, AppInstall, gate-fix and simulator evidence
// all show the installed runtime update living at <HOME>/Documents/updated
// ("[resource-bootstrap] installed runtime update ... -> .../Documents/updated",
// and ipa-location/raw/*/home_assets.txt lists assets.scdb there), which is the
// iOS analogue of Android's /data/data/<pkg>/update. That overlay wins when it
// is present; the shipped bundle resources are the fallback.
std::size_t content_directories(const char *executable, char *const *out, std::size_t maximum) {
  std::size_t count = 0;
  const char *home = std::getenv("HOME");
  if (home != nullptr && *home != '\0' && count < maximum) {
    std::snprintf(out[count++], 4096, "%s/Documents/updated", home);
    if (count < maximum) std::snprintf(out[count++], 4096, "%s/Documents/updated/res", home);
  }
  char bundle[4096] = {};
  const bool have_bundle = bundle_root(executable, bundle, sizeof(bundle));
  if (have_bundle && count < maximum) {
    std::snprintf(out[count++], 4096, "%s/runtime-update", bundle);
    if (count < maximum) std::snprintf(out[count++], 4096, "%s/Contents/Resources/runtime-update", bundle);
    if (count < maximum) std::snprintf(out[count++], 4096, "%s/res", bundle);
    if (count < maximum) std::snprintf(out[count++], 4096, "%s/Contents/Resources/res", bundle);
  }
  return count;
}

const char *first_existing_file(char *const *directories, std::size_t count, const char *name, char *path_out,
                                std::size_t path_size) {
  if (name == nullptr || path_out == nullptr || path_size == 0) return nullptr;
  for (std::size_t index = 0; index < count; ++index) {
    const int written = std::snprintf(path_out, path_size, "%s/%s", directories[index], name);
    if (written <= 0 || static_cast<std::size_t>(written) >= path_size) continue;
    if (file_readable(path_out)) return path_out;
  }
  path_out[0] = '\0';
  return nullptr;
}

// Android cr_replay_probe.cpp:1220-1238: open /proc/self/maps and return
// true when the marker appears on ANY mapped line. The per-region file path
// is the same quantity: a file-backed mmap shows up as a region whose backing
// path contains the marker, while heap/anon regions report no path.
// Deliberately never true from file presence alone -- only a live mapping
// counts, exactly like the Android scan.
bool process_maps_contains(const char *marker) {
  if (marker == nullptr || *marker == '\0') return false;
  const int pid = static_cast<int>(getpid());
  vm_address_t address = 0;
  for (;;) {
    vm_size_t size = 0;
    vm_region_basic_info_data_64_t info = {};
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    const kern_return_t result =
        vm_region_64(mach_task_self(), &address, &size, VM_REGION_BASIC_INFO_64,
                     reinterpret_cast<vm_region_info_t>(&info), &count, &object);
    if (object != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), object);
    if (result != KERN_SUCCESS || size == 0) return false;
    char path[4096] = {};
    if (proc_regionfilename(pid, address, path, sizeof(path)) > 0 &&
        std::strstr(path, marker) != nullptr)
      return true;
    address += size;
  }
}

// Fills ONLY the fields that have an iOS source. Every other field keeps the
// value engine_identity() produced (empty/false).
void fill_content_identity(EngineIdentity *engine) {
  if (engine == nullptr) return;
  // The hook/carrier flags are NOT read here: they come from the single-writer
  // carrier latch (C13 D3), which is published after every install and before
  // the control server starts.  This function only fills content fields.
  // Android collect_runner_attestation assigns this unconditionally
  // (cr_replay_probe.cpp:1366 -> :1220-1238), independent of whether the
  // content files are locatable from the bundle; same order here so a mapped
  // copy is reported even when it was loaded from another directory.
  engine->content_assets_mapped = process_maps_contains(kAssetsName);
  EngineImage image = {};
  engine_image(&image);
  if (!image.located || image.path[0] == '\0') return;

  char directory_storage[6][4096] = {};
  char *directories[6] = {};
  for (std::size_t index = 0; index < 6; ++index) directories[index] = directory_storage[index];
  const std::size_t directory_count = content_directories(image.path, directories, 6);

  char path[4096] = {};
  const char *fingerprint_path = first_existing_file(directories, directory_count, kFingerprintName, path, sizeof(path));
  if (fingerprint_path != nullptr) {
    if (!sha256_file(fingerprint_path, engine->content_fingerprint_sha256)) {
      engine->content_fingerprint_sha256[0] = '\0';
      CRPROBE_LOGE("attestation: could not hash %s", fingerprint_path);
    }
    char *text = nullptr;
    std::size_t size = 0;
    if (read_text_file(fingerprint_path, &text, &size)) {
      char version[64] = {};
      char manifest[41] = {};
      if (extract_last_json_string(text, "version", version, sizeof(version)) && is_safe_token(version)) {
        std::snprintf(engine->content_version, sizeof(engine->content_version), "%s", version);
      }
      if (extract_last_json_string(text, "sha", manifest, sizeof(manifest)) &&
          is_lower_hex(manifest, 40)) {
        std::snprintf(engine->content_manifest_sha1, sizeof(engine->content_manifest_sha1), "%s", manifest);
      }
      std::free(text);
    } else {
      CRPROBE_LOGE("attestation: could not read %s", fingerprint_path);
    }
  }

  char assets_path[4096] = {};
  if (first_existing_file(directories, directory_count, kAssetsName, assets_path, sizeof(assets_path)) != nullptr) {
    if (!sha256_file(assets_path, engine->content_assets_sha256)) {
      engine->content_assets_sha256[0] = '\0';
      CRPROBE_LOGE("attestation: could not hash %s", assets_path);
    }
  }
}

struct AttestationSnapshot {
  char probe_sha256[65];
  EngineIdentity engine;
  char attestation_digest[65];
  bool production_ready;
};

void collect_identity_strings(const AttestationSnapshot &attestation, char *identity, std::size_t capacity) {
  const EngineIdentity &engine = attestation.engine;
  // Byte-identical to contracts.py canonical_json(identity_dict) for V2:
  // sorted keys (nested maps sorted too) and ","/":" separators.
  std::snprintf(identity, capacity,
                "{\"abi\":\"%s\",\"capabilities\":{"
                "\"headless\":%s,\"native_render\":%s,\"snapshot_restore\":%s,"
                "\"structured_observation\":%s,\"two_sided_actions\":%s},"
                "\"content_assets_sha256\":\"%s\","
                "\"content_fingerprint_sha256\":\"%s\","
                "\"content_manifest_sha1\":\"%s\",\"content_version\":\"%s\","
                "\"hook_carriers\":{\"game_state_load\":\"%s\",\"game_state_step\":\"%s\","
                "\"native_replay_runner\":\"%s\",\"render_gate\":\"%s\","
                "\"replay_json_setter\":\"%s\"},\"hook_install_ok\":%s,\"hooks\":{"
                "\"game_state_load\":%s,\"game_state_step\":%s,"
                "\"native_replay_runner\":%s,\"render_gate\":%s,"
                "\"replay_json_setter\":%s},\"identity_scheme\":\"%s\","
                "\"image_uuid\":\"%s\",\"libg_build_id\":\"%s\","
                "\"libg_sha256\":\"%s\",\"package_name\":\"%s\","
                "\"probe_sha256\":\"%s\",\"protocol_version\":\"%s\","
                "\"version\":\"%s\"}",
                kAbi, json_boolean(engine.capabilities[0]), json_boolean(engine.capabilities[1]),
                json_boolean(engine.capabilities[2]), json_boolean(engine.capabilities[3]),
                json_boolean(engine.capabilities[4]), engine.content_assets_sha256,
                engine.content_fingerprint_sha256, engine.content_manifest_sha1,
                is_safe_token(engine.content_version) ? engine.content_version : "", engine.hook_carriers[0],
                engine.hook_carriers[1], engine.hook_carriers[2], engine.hook_carriers[3],
                engine.hook_carriers[4], json_boolean(engine.hook_install_ok), json_boolean(engine.hooks[0]),
                json_boolean(engine.hooks[1]), json_boolean(engine.hooks[2]), json_boolean(engine.hooks[3]),
                json_boolean(engine.hooks[4]), engine.identity_scheme, engine.image_uuid, engine.libg_build_id,
                engine.libg_sha256, kPackageName, attestation.probe_sha256, kProtocolVersion,
                kRunnerAttestationVersionV2);
}

// Mirrors collect_runner_attestation(): the digest covers only immutable
// process/content identity, never the readiness gates.
bool collect_attestation(AttestationSnapshot *out) {
  if (out == nullptr) return false;
  std::memset(out, 0, sizeof(*out));
  CarrierSnapshot snapshot = {};
  pthread_mutex_lock(&g_carrier_latch_mutex);
  // Android attest has no latch gate; before the latch closes the real state
  // is "nothing installed", which is reported as false/empty fields rather
  // than a whole-response refusal.
  if (g_carrier_latch_closed) snapshot = g_carrier_snapshot;
  pthread_mutex_unlock(&g_carrier_latch_mutex);

  engine_identity(&out->engine);
  fill_content_identity(&out->engine);

  // v2 identity: Mach-O LC_UUID (32 hex) + whole-image libg_sha256; the GNU
  // build-id field stays empty because it is a different namespace.
  std::snprintf(out->engine.identity_scheme, sizeof(out->engine.identity_scheme), "%s", "macho-lc-uuid");
  EngineImage image = {};
  engine_image(&image);
  if (is_lower_hex(image.uuid, 32)) {
    std::snprintf(out->engine.image_uuid, sizeof(out->engine.image_uuid), "%s", image.uuid);
  }
  out->engine.hook_install_ok = snapshot.hook_install_ok;
  for (int index = 0; index < 5; ++index) {
    out->engine.hooks[index] = snapshot.hooks[index];
    out->engine.capabilities[index] = snapshot.capabilities[index];
    std::snprintf(out->engine.hook_carriers[index], sizeof(out->engine.hook_carriers[index]), "%s",
                  snapshot.carriers[index]);
  }

  static std::atomic<bool> g_profile_logged{false};
  if (!g_profile_logged.exchange(true, std::memory_order_relaxed)) {
    CRPROBE_LOGI("attestation v2: identity=macho-lc-uuid image_uuid=%s carriers=%s,%s,%s,%s,%s",
                 out->engine.image_uuid, out->engine.hook_carriers[0], out->engine.hook_carriers[1],
                 out->engine.hook_carriers[2], out->engine.hook_carriers[3], out->engine.hook_carriers[4]);
  }

  // Android's collect_runner_attestation stores inspect_content_runtime()
  // in content_ready (:1365) before computing production_ready.
  bool content_ready = false;
  const char *content_error = nullptr;
  if (!probe_content_runtime(nullptr, nullptr, &content_ready, &content_error)) content_ready = false;
  out->engine.content_ready = content_ready;

  char image_path[4096] = {};
  if (self_image_path(image_path, sizeof(image_path))) {
    if (!sha256_file(image_path, out->probe_sha256)) {
      CRPROBE_LOGE("could not hash own image at %s", image_path);
    }
  } else {
    CRPROBE_LOGE("could not resolve own dylib path");
  }

  const EngineIdentity &engine = out->engine;
  const bool identity_hash_complete =
      std::strcmp(engine.identity_scheme, "macho-lc-uuid") == 0 ? is_lower_hex(engine.image_uuid, 32)
                                                                : is_lower_hex(engine.libg_build_id, 40);
  const bool hashes_complete =
      is_lower_hex(out->probe_sha256, 64) && is_lower_hex(engine.libg_sha256, 64) &&
      identity_hash_complete && is_lower_hex(engine.content_fingerprint_sha256, 64) &&
      is_lower_hex(engine.content_assets_sha256, 64) && is_safe_token(engine.content_version) &&
      is_lower_hex(engine.content_manifest_sha1, 40);
  bool hooks_ok = engine.hook_install_ok;
  bool capabilities_ok = true;
  for (int index = 0; index < 5; ++index) {
    hooks_ok = hooks_ok && engine.hooks[index];
    capabilities_ok = capabilities_ok && engine.capabilities[index];
  }
  // Same Android AND-gate shape; the hash term is now scheme-aware and the
  // carrier snapshot is the latched, process-immutable one.
  out->production_ready =
      hashes_complete && hooks_ok && capabilities_ok && engine.content_ready && engine.content_assets_mapped;

  char identity[4096] = {};
  collect_identity_strings(*out, identity, sizeof(identity));
  if (identity[0] == '\0' || !sha256_bytes(identity, std::strlen(identity), out->attestation_digest)) {
    CRPROBE_LOGE("could not derive attestation digest");
    return false;
  }
  return true;
}

}  // namespace

// C04: the identity half of collect_attestation(), exposed for the cold-clone
// admission. Same order as collect_attestation (:344/:365-368): engine_identity
// first, then the real-bundle content fields, then the live content predicate.
// No value is invented and no readiness flag is flipped.
bool engine_content_identity(EngineIdentity *out) {
  if (out == nullptr) return false;
  engine_identity(out);
  fill_content_identity(out);
  bool content_ready = false;
  const char *content_error = nullptr;
  if (!probe_content_runtime(nullptr, nullptr, &content_ready, &content_error)) content_ready = false;
  out->content_ready = content_ready;
  return out->content_fingerprint_sha256[0] != '\0' || out->content_assets_sha256[0] != '\0';
}


// SHA-256 of the main image is not fixed at build time: the bundle seal
// rewrites the image's embedded code signature, so a record that lives
// inside the sealed bundle and carries that hash can never reach a fixed
// point (probe_image_digest.h). This returns the signature-excluded digest
// the producer writes into the shipped record. The value is computed from
// the located image file only; it is never read back from the observation
// it is meant to verify. False/empty means no admission, never a wildcard.
bool engine_image_normalized_digest(char out[65]) {
  if (out == nullptr) return false;
  out[0] = '\0';
  // The sealed bundle's main image cannot change while this process runs, so
  // one successful read is the process identity (same latch discipline as
  // engine_identity's libg hash). A not-yet-located image does not latch.
  static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
  static char cached[65] = {};
  pthread_mutex_lock(&mutex);
  if (cached[0] == '\0') {
    EngineImage image = {};
    engine_image(&image);
    if (image.located && image.path[0] != '\0') {
      MachOImageDigest digest = {};
      if (macho_image_digest(image.path, &digest)) {
        std::snprintf(cached, sizeof(cached), "%s", digest.normalized_sha256);
      } else {
        CRPROBE_LOGE("engine image identity: %s (%s)", digest.reason, image.path);
      }
    }
  }
  std::snprintf(out, 65, "%s", cached);
  pthread_mutex_unlock(&mutex);
  return out[0] != '\0';
}

// Port of the Android probe's release_json_object (cr_replay_probe.cpp:1758-1767):
// a parsed JSON root's first word is its vtable and slot 1 is the engine
// destructor. This is the body the bridge's parse paths need; their call
// sites live in the shared READ-ONLY probe_engine_bridge.cpp, so no call site
// is wired from this batch.
void release_json_object(void *object) {
  if (object == nullptr) return;
  auto **vtable = *reinterpret_cast<void ***>(object);
  if (vtable == nullptr || vtable[1] == nullptr) return;
  reinterpret_cast<void (*)(void *)>(vtable[1])(object);
}

bool format_attestation_response(char *response, std::size_t response_size) {
  if (response == nullptr || response_size == 0) return false;
  AttestationSnapshot attestation;
  if (!collect_attestation(&attestation)) return false;

  const EngineIdentity &engine = attestation.engine;
  const int written = std::snprintf(
      response, response_size,
      "{\"ok\":true,\"attestation\":{"
      "\"version\":\"%s\",\"protocol_version\":\"%s\","
      "\"package_name\":\"%s\",\"abi\":\"%s\","
      "\"identity_scheme\":\"%s\",\"image_uuid\":\"%s\","
      "\"probe_sha256\":\"%s\",\"libg_sha256\":\"%s\","
      "\"libg_build_id\":\"%s\","
      "\"content_fingerprint_sha256\":\"%s\","
      "\"content_assets_sha256\":\"%s\","
      "\"content_version\":\"%s\",\"content_manifest_sha1\":\"%s\","
      "\"hook_install_ok\":%s,\"hooks\":{"
      "\"game_state_load\":%s,\"game_state_step\":%s,"
      "\"native_replay_runner\":%s,\"render_gate\":%s,"
      "\"replay_json_setter\":%s},\"hook_carriers\":{"
      "\"game_state_load\":\"%s\",\"game_state_step\":\"%s\","
      "\"native_replay_runner\":\"%s\",\"render_gate\":\"%s\","
      "\"replay_json_setter\":\"%s\"},\"capabilities\":{"
      "\"headless\":%s,\"native_render\":%s,\"snapshot_restore\":%s,"
      "\"structured_observation\":%s,\"two_sided_actions\":%s},"
      "\"content_ready\":%s,\"content_assets_mapped\":%s,"
      "\"production_ready\":%s,\"attestation_digest\":\"%s\"}}",
      kRunnerAttestationVersionV2, kProtocolVersion, kPackageName, kAbi, engine.identity_scheme,
      engine.image_uuid, attestation.probe_sha256, engine.libg_sha256, engine.libg_build_id,
      engine.content_fingerprint_sha256, engine.content_assets_sha256,
      is_safe_token(engine.content_version) ? engine.content_version : "", engine.content_manifest_sha1,
      json_boolean(engine.hook_install_ok), json_boolean(engine.hooks[0]), json_boolean(engine.hooks[1]),
      json_boolean(engine.hooks[2]), json_boolean(engine.hooks[3]), json_boolean(engine.hooks[4]),
      engine.hook_carriers[0], engine.hook_carriers[1], engine.hook_carriers[2], engine.hook_carriers[3],
      engine.hook_carriers[4], json_boolean(engine.capabilities[0]), json_boolean(engine.capabilities[1]),
      json_boolean(engine.capabilities[2]), json_boolean(engine.capabilities[3]),
      json_boolean(engine.capabilities[4]), json_boolean(engine.content_ready),
      json_boolean(engine.content_assets_mapped), json_boolean(attestation.production_ready),
      attestation.attestation_digest);
  if (written <= 0 || static_cast<std::size_t>(written) >= response_size) {
    response[0] = '\0';
    return false;
  }
  return true;
}

}  // namespace crprobe
