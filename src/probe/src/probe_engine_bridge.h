#pragma once

// ============================================================================
// THE engine integration point.
//
// "Form A" (task-12 DESIGN.md): the client runs its own match, the probe only
// observes and injects. Nothing here hooks code: the engine image is located
// through dyld, every engine address comes from the generated evidence table
// (src/probe_offsets_generated.h), and every read goes through a primitive
// that reports an error instead of faulting.
//
// Hard rules enforced by this module:
//   * an address that is not in the evidence table is PROBE_OFFSET_MISSING and
//     is NEVER called or dereferenced;
//   * a method whose required anchors are missing answers
//     {"ok":false,"error":"needs_gap","gap":"G2",...} -- never a fabricated
//     observation, never a zero-filled struct;
//   * a missing / unmapped memory read is an error, not a crash.
//
// Explicitly forbidden in this file, as everywhere in this dylib:
//   jni.h, __android_log_print/liblog, bionic-only syscalls, /data/data paths.
// ============================================================================

#include <cstddef>
#include <cstdint>

namespace crprobe {

// Order of `hooks` in EngineIdentity. Must match contracts.py _RUNNER_HOOKS.
const char *const *hook_names();  // 5 names
// Order of `capabilities` in EngineIdentity. Must match _RUNNER_CAPABILITIES.
const char *const *capability_names();  // 5 names

struct EngineIdentity {
  // 64 lowercase hex chars, or empty when the field is not available.
  char libg_sha256[65];
  char libg_build_id[41];  // 40 hex chars or empty (a Mach-O LC_UUID is only 32)
  // ---- runner-attestation.v2 (C13 ratified option A) ----------------------
  // identity_scheme is "macho-lc-uuid" on this build; image_uuid is the
  // 32-hex LC_UUID already parsed into EngineImage.uuid. hook_carriers[i]
  // names HOW hooks[i] is carried (inline/got-swap/objc-swizzle/probe-call/
  // absent); it is latched once, before the control server starts.
  char identity_scheme[24];
  char image_uuid[33];
  char hook_carriers[5][16];
  char content_fingerprint_sha256[65];
  char content_assets_sha256[65];
  char content_version[64];
  char content_manifest_sha1[41];
  bool hook_install_ok;
  bool hooks[5];
  bool capabilities[5];
  bool content_ready;
  bool content_assets_mapped;
};

// Where the main executable image lives (the engine is inside it on iOS).
struct EngineImage {
  const void *header;
  std::uint64_t base;  // runtime address of the Mach-O header
  std::int64_t slide;  // dyld slide relative to the link-time base
  char path[4096];
  char uuid[33];  // 16-byte LC_UUID as 32 lowercase hex, or empty
  bool located;
};

// True only when a client-shaped main executable is present. The gate is
// intentionally conservative (see probe_engine_bridge.cpp): a self-test host
// must NOT look attached, so CRPROBE_FORCE_ATTACH=1 / CRPROBE_CLIENT_MATCH
// exist for diagnostics and for bridge-check.sh.
bool engine_attached();

// Fills `out` with the live engine identity; zeroes it when not attached.
void engine_identity(EngineIdentity *out);

// Locates the main image through _dyld_get_image_header/vmaddr_slide.
void engine_image(EngineImage *out);

// Android cr_replay_probe.cpp:913-934 inspect_content_runtime, factored into
// the reusable predicate the Android probe calls from attestation (:1365),
// prewarm (:951), status (:7062) and the headless `configure` path (:6994).
// Android also calls it from `configure-native` (:6948). iOS has a distinct

// own content-runtime check; it is a dispatched verb, not the N/A stub the
// earlier C-A1 record described.
// Reads only: holder slot -> +0x20 -> context+0x6e8 == 1. Never creates or
// repairs a context. The bool return is the Android predicate result
// (root != 0 && context != 0 && post_process_ready == 1); `error_code`
// distinguishes a failed/unavailable read (named error) from a readable
// not-ready state ("ok"), so the status surface keeps its error-vs-
// coldReady=false split.
bool probe_content_runtime(std::uint64_t *root_out, std::uint64_t *context_out, bool *content_ready,
                           const char **error_code);

// ---- Android content/location helpers ported to the bridge -------------
// Android cr_replay_probe.cpp:1598-1616 extract_location_id: first `"location":`
// occurrence only, 0 < v <= INT32_MAX, errno/no-digit rejection.
bool probe_extract_location_id(const char *json_text, std::int32_t *location_id_out);
// Android cr_replay_probe.cpp:939-965 prewarm_location_tilemap, entry shape
// (content_context, location_id): resolve the location object, then run the
// mutexed lookup -> ensure (only on a miss while the content runtime is ready)
// -> re-lookup sequence. Publishes the ensure counter and the last pair for
// `status`. Read-only with respect to probe state; it calls engine entry points.
bool probe_prewarm_location_tilemap_for_id(std::uint64_t content_context, std::int32_t location_id,
                                           std::uint64_t *lookup_out, std::uint64_t *ensure_return,
                                           const char **reason);
// Android local_app_scene.inc:222-224 and resident_multimatch.inc:275-283 call
// prewarm_location_tilemap with the process GameState context A. Both iOS
// callers (the local-scene pump and the resident construct slot) use this one

// two-hop read of the same holder the Android global resolves.
bool probe_prewarm_location_tilemap_context_a(std::int32_t location_id);

// Arms the offline connection-error suppression: installs the setter trampoline at
// base+kGameAppPendingEventSetterOffset (0x18294) and sets up the per-frame
// pending-clear + dialog-dismiss tick.  Faithful port of the Android original's
// setter-block / pending-clear / dialog-dismiss three-piece set (see the block
// comment in probe_engine_bridge.cpp).  Called once from the probe bootstrap;
// CRPROBE_OFFLINE_SUPPRESS=0 disables it.
void arm_offline_error_suppression();

// Arms the cold-scene local-authority slot once at process start (Android
// cr_replay_probe.cpp:9247 install_cold_clone_owner_hook ->
// cold_clone_adapter.inc:283-301 -> cold_player_scene.inc:65-74).  Verifies the
// build-time site word + cave stamp and publishes the predicate pointer into
// the reserved __DATA slot; an unpatched/stale copy fails closed and the stock
// predicate body keeps running.  Called once from the probe bootstrap; never
// writes a __TEXT byte.
void arm_cold_scene_authority();

// Called once from the probe bootstrap at process start (Android
// cr_replay_probe.cpp:9282-9283) with the same callback set the native-touch
// verbs bind.
bool install_probe_native_touch();

// Binds the local-engine observer units once at probe bootstrap (the iOS
// counterpart of the Android install_hooks block).  Android install_inline_hook
// patches __TEXT, which iOS forbids; this binder resolves the located anchors
// from the generated table, records them through localstate::install_local_
// engine_hooks(), and the live local verbs fail closed unless the anchor they
// need is present.  No __TEXT write, mprotect, RWX mapping or JIT.
bool install_local_engine_bindings();


bool rt03_bind_cold_home_engine();



// Returns true and writes *value when the named anchor has a located offset.
bool offset_lookup(const char *name, std::uint64_t *value, const char **gap);
// Evidence kind/status of an anchor ("" when unknown). kind == "function" is the
// only kind that may become a base+offset call target; "field_offset" is
// relative to an object; "code_site" is an address inside __TEXT and
// "scan_result" is not an address at all.
const char *offset_kind(const char *name);
const char *offset_status(const char *name);
// Comma-joined gap ids the method declares, or "" when unknown.
const char *method_gaps(const char *verb);
// The wire verb -> cr_native_env.py method name, or "" when unknown.
const char *method_python_name(const char *verb);
bool method_known(const char *verb);

// ---- zero-hook primitives -------------------------------------------------

// Bounded, fault-free read. Returns false on unmapped/out-of-range access.
struct EntityRecord;
bool engine_observed_hero_players(std::uint64_t world,std::uint64_t object_manager,std::uint64_t objects,std::int32_t object_count,char* out,std::size_t capacity,int* failed_owner,std::size_t* written);

// read without a second capture. Used by the rich observation envelope.
std::uint64_t probe_runtime_state_epoch(std::uint64_t manager, std::uint64_t generation);
bool probe_observation_capture_identity(std::int32_t *mode, std::uint64_t *manager,
                                        std::uint64_t *generation, std::uint32_t *state_epoch,
                                        std::int32_t *tick);
bool probe_observation_capture_identity_matches(std::int32_t mode, std::uint64_t manager,
                                                std::uint64_t generation, std::uint32_t state_epoch,
                                                std::int32_t tick);
bool read_bytes(std::uint64_t address, void *out, std::size_t size);

// controller+0x18c is an `ldrb`), so 64-bit is never assumed.
bool read_u8(std::uint64_t address, std::uint8_t *out);
bool read_u32(std::uint64_t address, std::uint32_t *out);
bool read_u64(std::uint64_t address, std::uint64_t *out);

// Bounded, guard-first write: the target must already be mapped and writable

// adapter slot in the __DATA zero-fill tail.
bool write_bytes(std::uint64_t address, const void *data, std::size_t size);

// Full VM-region facts for one address (task-59 fence). `mapped` is false when
// vm_region_64 cannot attribute the address; the protection bits are only
// meaningful when mapped is true. Never faults.
bool address_region_facts(std::uint64_t address, bool *mapped, bool *readable, bool *writable, bool *executable);

// Reads one field of an object: object_address + the anchor's field offset, with
// an explicit width (1/2/4/8). Refuses any anchor whose kind != field_offset.
bool read_field(std::uint64_t object_address, const char *anchor, std::size_t width,
                std::uint64_t *out, const char **reason);

enum class PointerClass {
  kNull,
  kCanonicalMapped,
  kMappedUnaligned,
  kChainedRebaseCandidate,
  kChainedBindCandidate,
  kNotCanonical,
  kUnmapped,
};

// Reads a pointer and classifies it. The client's data segment holds chained
// fixups (task-12: an absolute-address search finds 0 hits), so a raw 8-byte
// value that is not itself a mapped address is reported as a *candidate* with
// a decoded VA -- never silently used as a pointer.
struct PointerProbe {
  std::uint64_t raw;
  PointerClass classification;
  std::uint64_t candidate;  // base + offset for a chained rebase candidate, else 0
  bool candidate_mapped;
};
bool read_pointer(std::uint64_t address, struct PointerProbe *out);

// Direct call of an engine function at base + offset. Refuses (returns false,
// *reason set) when the offset is missing/zero, when the target is not an
// executable mapping, or when the ABI shape is not implemented.
enum class CallShape {
  kX8HiddenReturn,  // x0..x2 in, hidden result returned in x8
  kVoidNoArgs,      // plain void fn(void)
  kU64OneArg,       // uint64_t fn(uint64_t)
  kU64FiveArgs,     // uint64_t fn(uint64_t x5) -- task-52 self-match sequence
};
bool call_engine(std::uint64_t offset, CallShape shape, std::uint64_t arg0, std::uint64_t arg1,
                 std::uint64_t *result, const char **reason);
// Absolute-target variant (no kind gate): used by the task-45 entity face for the
// vtable kind getter ([obj]+0x10)(obj), where the target is read from a vtable
// slot rather than from the address table. Still refuses non-executable targets.
bool call_at(std::uint64_t target, CallShape shape, std::uint64_t arg0, std::uint64_t arg1,
             std::uint64_t *result, const char **reason);
// Named variant used by dispatch: looks the anchor up and refuses anything whose
// kind is not "function" (so a field_offset / code_site / scan_result value can
// never be turned into a call target).
bool call_engine_named(const char *anchor, CallShape shape, std::uint64_t arg0, std::uint64_t arg1,
                       std::uint64_t *result, const char **reason);
// Five-argument named variant (kind gate identical to call_engine_named). Used by
// the task-52 self-built-match sequence; refuses rather than guesses.
bool call_engine_named5(const char *anchor, std::uint64_t a0, std::uint64_t a1, std::uint64_t a2, std::uint64_t a3,
                        std::uint64_t a4, std::uint64_t *result, const char **reason);

// ---- dispatch ------------------------------------------------------------

// CRPROBE_IOS_EXPORT is defined by probe_bootstrap.h for the control-surface
// entry points. Repeat it here (guarded, token-identical) so this header stays
// self-contained.
#ifndef CRPROBE_IOS_EXPORT
#define CRPROBE_IOS_EXPORT __attribute__((visibility("default")))
#endif

// The in-process transport entry. Exported with default visibility so a host
// that dlopen()s this dylib can bind it by name:
//   dlsym(RTLD_DEFAULT, "_ZN7crprobe15engine_dispatchEPKcPcm")

// This adds VISIBILITY ONLY: the signature and behaviour are unchanged; every
// other symbol in the dylib stays hidden under -fvisibility=hidden.
// Single dispatch point for every engine-backed control command. Returns true
// when a complete JSON object was written into `response`.
CRPROBE_IOS_EXPORT bool engine_dispatch(const char *command, char *response, std::size_t response_size);

// One recursive control lane shared by the socket dispatcher and the in-process
// dlsym entry, so every command entry point serializes identically.
void control_lane_lock();
void control_lane_unlock();


// `normal-scene-sample-reset` resets the live scene metric sample counter and
// answers the fixed 16-sample budget.
bool engine_normal_scene_sample_reset_json(char *out, std::size_t capacity);


//
// Android installs engine_instance.inc once (cr_replay_probe.cpp:6772) and
// calls handle_engine_instance_command first in handle_control_command
// (cr_replay_probe.cpp:6788), before any match/attachment gate. This is the
// iOS live call site: the control dispatcher asks this helper for the exact
// `engine-status` token, and the helper builds the EngineInstanceStatus
// snapshot from the live process before calling the unit. Returns true when
// the token was consumed and a complete JSON object (or the unit's exact
// encoding-failure literal) was written into `response`.
bool engine_instance_status_command(const char *command, char *response, std::size_t response_size);


// been published (g_modal_setter_armed). This is the install receipt the
// attestation snapshot consumes; it is not derived from the offset table.
bool offline_error_suppression_armed();


// iOS has one client process, so the engine id is 0; the port is the original
// kControlPort + engine_id mapping and is the value the bootstrap passes to
// server_start (Android cr_replay_probe.cpp:9329). Idempotent.
void initialize_engine_instance();
std::int32_t engine_instance_id();
std::uint16_t engine_instance_port();

// ---- engine-backed match lifecycle: create_match + step (task-88) ----------
//

// chain. `configure` -> create_match, `step` -> step. Both answer
//   {"ok":false,"error":"<code>","stage":"<stage>","gap":"<gap-or-empty>",...}
// on every failure: no fabricated manager, no zero-filled reading, no
// "continue anyway". Every address is looked up in the generated evidence table
// (src/probe_offsets_generated.h); a TEST-ONLY fixture override is honoured
// only while CRPROBE_OBSERVE_FIXTURE=1 is armed, and every fixture-shaped reply
// carries "fixture":true (it is never engine data).
//
// `args` is the text after the verb ("configure {...}" / "step 4").
bool engine_create_match_json(const char *args, char *out, std::size_t capacity);
bool engine_step_json(const char *args, char *out, std::size_t capacity);

// G1 deploy inject: build one deploy LogicCommand from JSON, append it to the
// live manager's LogicCommandQueue, and report the queue readings before/after
// (and after one engine step). Zero client bytes are touched; this is our verb.
bool engine_deploy_json(const char *args, char *out, std::size_t capacity);

// Android cr_replay_probe.cpp:3035-3052 read_player_state / :3066-3115
// read_card_state exposed as one shared body. probe_observe.cpp consumes
// these instead of keeping a parallel field reader: ordinary observation,
// hand/deploy/ability and the rich snapshot all read the same player slots,
// the same bounded deck/hand/cycle vectors (32/16/32) and the same card
// selection build. A failed part is a failed read, never a partial state.
struct ObservedPlayerStateView {
  std::uint64_t player = 0;
  std::uint32_t account_id_high = 0;
  std::uint32_t account_id_low = 0;
  std::int32_t elixir_raw = 0;
  std::uint64_t deck_data = 0;
  std::int32_t deck_capacity = 0;
  std::int32_t deck_count = 0;
  std::uint64_t hand_data = 0;
  std::int32_t hand_capacity = 0;
  std::int32_t hand_count = 0;
  std::uint64_t cycle_data = 0;
  std::int32_t cycle_capacity = 0;
  std::int32_t cycle_count = 0;
};
struct ObservedCardStateView {
  std::int32_t deck_slot = -1;
  std::int32_t card_id = 0;
  std::int32_t command_card_id = 0;
  std::int32_t cost = -1;
  std::uint32_t card_parameter = 0;
  bool selection_valid = false;
};
bool probe_read_observed_player(std::uint64_t world, std::int32_t owner, ObservedPlayerStateView *out);
// Same read_card_state body over the already-read player state (no second
// player read). `deck_slot` is the original hand/cycle/deck element.
bool probe_read_observed_card(const ObservedPlayerStateView &player, std::int32_t deck_slot,
                              bool build_selection, ObservedCardStateView *out);
// Android build_observation_json:4752: the ordinary response reports ended
// when the battle finalized OR this exact manager is the controlled manager
// and its step transition set g_control_ended.
bool probe_control_ended_for_manager(std::uint64_t manager);


// exported by value for the CRTF training capture. The existing
// hero_snapshot_source body fills these records; this view lets the capture
// source publish the same owner-root/ability/evolution values without a
// second reader. Reference slots are the original object-manager indices
// (the same scan resolve_bounded_entity_reference performs).
struct ProbeNativeAbilityRuntime {
  std::int32_t controller_slot = 0;
  std::int32_t action_data_global_id = 0;
  std::int32_t selected_character_global_id = 0;
  std::int32_t remaining_cooldown_ms = 0;
  std::int32_t configured_cooldown_ms = 0;
  std::int32_t remaining_charges_raw = 0;
  std::int32_t max_charges = 0;
  std::int32_t button_state = 0;
  std::int32_t action_data_name_size = 0;
  char action_data_name[129] = {};
  std::int32_t champion_count = 0;
  std::int32_t champion_slots[256] = {};
};
struct ProbeNativeEvolutionRuntime {
  std::int32_t deck_slot = -1;
  std::int32_t card_id = 0;
  std::int32_t base_spell_global_id = 0;
  bool evolvable = false;
  std::int32_t evolution_form_global_id = 0;
  std::int32_t progress = 0;
  std::int32_t cycle_required = 0;
  std::int32_t cycle_remaining = 0;
  bool ready = false;
};
struct ProbeNativePlayerRuntimeView {
  bool owner_root_valid = false;
  bool ability_runtime_valid = false;
  bool evolution_runtime_valid = false;
  bool owner_root_validated = false;
  bool owner_root_has_value = false;
  std::int32_t owner_root_slot = -1;
  std::int32_t owner_root_owner = -1;
  std::int32_t owner_root_object_index = -1;
  std::int32_t owner_root_secondary_index = -1;
  std::uint32_t owner_root_native_object_id = 0;
  std::int32_t ability_count = 0;
  std::int32_t evolution_slot_count = 0;
  ProbeNativeAbilityRuntime abilities[2] = {};
  ProbeNativeEvolutionRuntime evolution_slots[8] = {};
};
// Android read_native_player_runtime over the FULL object-manager vector. The
// vector is copied through the fault-free u64 reader before the original body
// runs, exactly like engine_observed_hero_players. A null result is the only
// false return; every unreadable input yields valid=false, never a section fail.
bool probe_read_native_player_runtime(std::uint64_t world, std::uint64_t object_manager,
                                      std::uint64_t object_vector, std::int32_t object_count,
                                      std::int32_t owner, ProbeNativePlayerRuntimeView *out);

// The environment state a successful create_match published. `valid` stays
// false until one succeeds; step refuses to run without it.
struct MatchState {
  bool valid;
  bool fixture;  // true when the run resolved TEST-ONLY fixture anchors
  std::uint64_t manager;
  std::uint64_t ctx_a;
  std::uint64_t ctx_b;
  std::uint64_t location;
  std::uint64_t world;
  std::uint64_t player0;
  std::uint64_t object_manager;
  std::uint64_t object_data;
  std::uint64_t object_capacity;
  std::uint64_t object_count;
  std::uint64_t tick;
  std::uint64_t completed_steps = 0;
  std::uint32_t generation=0,state_epoch=0; // derived owned load lifecycle, not native fields
  std::uint64_t load_gate;         // mgr+0x24 right before loadReplay (must be 0)
  std::uint64_t world_entry;       // world+0xc0 (the registered location entry)
  std::uint64_t override_slot;     // *(ctxA+0xad8): 0 faults (the factory derefs it
                                   // with no null check) => factory_slot_null; a
                                   // non-zero slot is the engine's normal path (§85.2)
  std::uint64_t location_id;       // i32(loc+0x40) expectation / factory key
  char location_source[24];        // "parser" | "integer-key-factory"
  char allocator[24];              // "calloc" | "engine-alloc-stub"
};
bool engine_match_state(MatchState *out);
// The build-time native step carrier is opt-in only for its exact pinned image.
// Binding publishes a callback in its independent RW slot after full image
// verification. It never writes TEXT; every callback runs the stock continuation.
bool probe_native_step_image_present();
bool probe_native_step_bind(std::uint64_t image_base);

// configure verb). Same entry/cave/slot guards as the bind, without the
// control-verb image pin; an unpatched or mismatched artefact writes nothing.
bool probe_native_step_publish(std::uint64_t image_base);
// True only after the slot actually holds the carrier callback, i.e. the
// delegate is published. The entry word alone is the image shape, not this.
bool probe_native_step_carrier_published();
bool probe_native_step_arm(const MatchState &committed);
void probe_native_step_disarm();
// Home teardown: drop the armed owner identity without touching the local
// session (terminal/frames survive until the next battle start).
void probe_native_step_release_owner();
void probe_native_step_status(std::uint64_t *entries, std::uint64_t *bodies, bool *armed);
// S-A: the client-frame carrier entries. The live client platform runtime
// (FLPlatformRuntime nextFrameGeneration, called by run_device_match) calls
// these directly through dlsym; they are not probe verbs and not a polling
// lease. `capture_local` is false on that carrier path because
// FLPlatformRuntime owns the frame store; `carrier_dedup` is true so only a
// duplicate observation of the same (manager,tick) is suppressed.
// `body_ran` (optional) is false when the boundary returned early: manager 0, or
// a deduped duplicate observation. It is true only when the pre-step body ran.
bool probe_client_step_boundary(std::uint64_t manager, bool capture_local, bool carrier_dedup,
                                bool *body_ran = nullptr);
// S-A client-frame scope. The runtime calls probe_client_frame_begin() from the
// direct step entry at the start of a frame; it clears any one-shot controller
// mark left unconsumed by a previous frame and marks the frame active.
void probe_client_frame_begin();
// The controller half of the same client frame: lifecycle/state publication
// and the bounded speed overlay, with `drains=false` (the step boundary already
// drained the native/player-local mailboxes). Returns true when the controller
// body was entered. It leaves a one-shot per-frame mark that the observe-entry
// lease wrapper consumes so the capture pass in the same frame does not run the
// body (or its drains) a second time; the frame-active mark also makes that
// wrapper fail closed when the direct entry never ran (missing symbol).
bool probe_client_controller_pass();
// `drains` is false on the step-boundary carrier path and true for the legacy
// observe entry that owns the drain. Returns true when the body was entered.
bool probe_live_controller_frame(bool drains);

// (Android cr_replay_probe.cpp:6938-6975) and cleared by a headless `configure`
// (:6984-6986). The per-frame consumer runs on -[CAMetalLayer nextDrawable].
bool probe_native_render_mode();
extern "C" void crprobe_native_render_frame_tick(void);

// cave stock trampoline. Return value: the stock body was entered by this body
// (entry 1 bypasses it in Headless mode).
extern "C" bool crprobe_runner_native_replay_body(void *owner, void *battle, void *command_array,
                                                  void (*original)(void *, void *, void *));
extern "C" void crprobe_runner_lifecycle_body(void *controller, void (*original)(void *));
extern "C" bool crprobe_runner_full_update_body(void *controller, float delta_seconds,
                                                void (*original)(void *, float));
extern "C" void crprobe_runner_clock_body(void *controller, float delta_seconds,
                                          void (*original)(void *, float));
extern "C" bool crprobe_runner_alternate_update_body(void *controller, float delta_seconds,
                                                     void (*original)(void *, float));
extern "C" void crprobe_runner_game_state_load_body(void *manager, void *battle, void *command_array,
                                                    void *auxiliary,
                                                    void (*original)(void *, void *, void *, void *));

// Android gate read from the one committed local session (cold_clone_adapter.
// inc:264-278): backgrounded = boot_ready && !foreground, running, the bound
// manager, result_shown, and the local frame backlog. bind_pacing installs
// these at the single owner-carrier install point; no second state is kept.
bool probe_local_command_pacing_backgrounded();
bool probe_local_command_pacing_running();
bool probe_local_command_pacing_manager_present();
bool probe_local_command_pacing_result_shown();
int probe_local_command_pacing_queued();
// process_local_commands(g_local_native_manager, g_game_state_tick(manager)):
// serviced from the owner update before its frame-backlog clamp. Engine thread
// only; a missing manager/tick leaves the mailbox untouched.
void probe_local_command_process_current();
// Original selection descriptor; same producer as Android read_card_state.
bool engine_observed_card_selection(std::uint64_t world, std::int32_t owner, std::int32_t slot,
    std::uint32_t *parameter, std::int32_t *command_card_id, std::int32_t *cost);

struct HookSelectionIdentity {
  std::uint64_t player=0,card_data=0,secondary_data=0,slot_card_data=0;
  std::uint32_t packed=0,card_id=0;
};
// Caller-time selection validation against the already-owned match snapshot.
// No observation or control mutex is acquired by this API.
bool engine_hook_selection_identity(const MatchState&,std::uint64_t image_base,
    std::int32_t owner,std::int32_t slot,HookSelectionIdentity*);

// ---- TEST-ONLY offset override table (task-26 observe fixture) ------------
// Consulted by offset_lookup/offset_kind ONLY while CRPROBE_TEST_OFFSET_OVERRIDES=1
// is set; while any override is active evidence_available() is forced false, so a
// fixture can never make a method report ready. Default: disarmed, empty.
bool test_overrides_armed();
// Programmatic arming used by the TEST-ONLY observe fixture (default off).
void test_overrides_arm(bool on);
bool test_override_set(const char *name, std::uint64_t value, const char *kind, const char *gap);
void test_override_clear();
bool test_override_clear_one(const char *name);
std::size_t test_override_count();

// ---- probe-only diagnostics (NOT part of the frozen 12-method surface) ----

// {"ok":true,"attached":..,"image":{...},"offsets":{"total":..,"present":..},"methods":[...]}
bool bridge_status_json(char *out, std::size_t capacity);
// {"ok":true,"gaps":[...],"methods":[{"verb":..,"gap":..,"missing":[..]}]}
bool bridge_gaps_json(char *out, std::size_t capacity);
// Fault-free read probe. `spec` is a case name (null|unmapped|text|self) or a
// hex address; it never faults and reports the mapping facts it found.
bool bridge_read_json(const char *spec, char *out, std::size_t capacity);
// Pointer sanity cases: null, plain-mapped, chained-rebase, chained-bind,
// not-canonical, unmapped. Uses internal scratch buffers, never engine memory.
bool bridge_pointer_probe_json(const char *case_name, char *out, std::size_t capacity);
// Exercises the direct-call primitive against a probe-local function.
bool bridge_call_selftest_json(char *out, std::size_t capacity);
// Exercises 1/4/8-byte reads and one field_offset read on probe-local memory.
bool bridge_width_selftest_json(char *out, std::size_t capacity);
// Reads base + the named field anchor with an explicit width.
bool bridge_read_field_json(const char *anchor, std::size_t width, std::uint64_t base,
                            char *out, std::size_t capacity);
// Reports what the named-anchor call gate decides (no engine call can happen).
bool bridge_call_anchor_json(const char *anchor, char *out, std::size_t capacity);

}  // namespace crprobe
