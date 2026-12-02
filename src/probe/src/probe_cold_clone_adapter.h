#pragma once

// ============================================================================
// Cold-clone research adapter -- public contract.
//
// Android source of truth:
//   FL-Royale/baseline/native_runner/probe/cold_clone_adapter.inc:1-301
//     namespace clone_adapter        :3-172
//     run_cold_clone_on_frame        :186-258
//     cold_clone_owner_update        :262-282
//     install_cold_clone_owner_hook  :283-301
//   FL-Royale/research/snapshot_bootstrap_review/cold_clone_diagnostic.h
//     firstlight::cold_clone::{Code,Stage,Report,Api,Request,Run}
//
// This header carries only the contract. The bodies live in
// probe_cold_clone_adapter.inc, which is meant to be included INSIDE
// `namespace crprobe` in probe_engine_bridge.cpp (same convention as
// action_spawn_eta_adapter.inc / phase_effective_observe_adapter.inc), after
// the primitive block (read_bytes/read_u{8,32,64}/read_object_field/
// process_range_is_readable/offset_lookup/engine_image) and before the verb
// table so install_cold_clone_owner_hook() can be called from the bootstrap
// integration point.
//
// What is deliberately NOT here:
//   * no runtime __TEXT patch, no mprotect/vm_protect, no RWX, no JIT;
//   * no address resolver, socket, JNI registration, or startup initializer;
//   * the cold-clone RUNNER body lives in probe_cold_clone_runner.inc (the
//     port of cold_clone_diagnostic.cpp). The original links it into the same
//     probe library, so run_cold_clone_on_frame calls Run directly at :249;
//     the port publishes the same body through bind_runner() at bootstrap
//     (bind_research_runner()). An unbound runner still fails closed instead
//     of fabricating a report.
// ============================================================================

#include <cstddef>
#include <cstdint>

namespace crprobe {
namespace cold_clone {

// Defined by probe_cold_clone_adapter.inc. Declared here so the sibling units
// (cold_home / cold_player), which are included first to mirror the Android
// include order, can call the admission predicate.
namespace adapter {
bool isolated();

// The live content predicate the product Home boot reads before admission.
bool inspect_content_runtime();
}

// C04: evaluate and arm the cold-clone admission on the live frame path.
// Android runs this inside run_cold_clone_on_frame (:210-226) before the

// predicate in the research-only branch. Never bypasses the pins/content
// check: unbound pins or a mismatching content identity keep it false.


// The research contract may already be visible in a translation unit that
// compiles the runner. Define CRPROBE_COLD_CLONE_USE_RESEARCH_CONTRACT after
// including cold_clone_diagnostic.h to alias the real types (no duplicate
// definition, no ODR hazard).
#if defined(CRPROBE_COLD_CLONE_USE_RESEARCH_CONTRACT)
using Code = ::firstlight::cold_clone::Code;
using Stage = ::firstlight::cold_clone::Stage;
using Report = ::firstlight::cold_clone::Report;
using Api = ::firstlight::cold_clone::Api;
using Request = ::firstlight::cold_clone::Request;
using RunFn = Report (*)(const Api &, const Request &);
#else
// Byte-for-byte mirror of cold_clone_diagnostic.h:10-73 (same enumerator order,
// same member order and widths, same default values). Kept in sync by the
// static assertions in probe_cold_clone_adapter.inc when the research header is
// present.
enum class Code : std::uint32_t {
  Disabled,
  Running,
  AlreadyAttempted,
  InvalidApi,
  IsolationLost,
  AllocationFailed,
  SourceInvalid,
  SnapshotInvalid,
  DestinationNotCold,
  StreamInvalid,
  RestoredGraphInvalid,
  MutableAlias,
  StateMismatch,
  SourceReleaseMismatch,
  StepMismatch,
  Passed,
  CommandMismatch
};

enum class Stage : std::uint32_t {
  Admission,
  SourceConstructed,
  SourceLoaded,
  SnapshotWritten,
  DestinationConstructed,
  HeaderRead,
  BodyRead,
  Compared,
  SourceDestroyed,
  Stepped,
  Cleanup,
  Finished
};

struct Report {
  Code code = Code::Disabled;
  Stage stage = Stage::Admission;
  std::int32_t source_tick = -1;
  std::int32_t restored_tick = -1;
  std::int32_t final_tick = -1;
  std::int32_t source_manager_state = -1;
  std::int32_t restored_manager_state = -1;
  std::int32_t world_state = -1;
  std::uint32_t payload_bytes = 0;
  std::int32_t consumed_bytes = -1;
  std::int32_t stream_aux_1c = -1;
  std::uint64_t source_digest = 0;
  std::uint64_t restored_digest = 0;
  bool source_destroyed = false;
  bool cleaned_up = false;
};

struct Api {
  bool (*isolated)() = nullptr;
  bool (*copy_readable)(const void *, void *, std::size_t) = nullptr;
  void *(*allocate)(std::size_t) = nullptr;
  void (*construct)(void *, std::int32_t, void *, void *, std::int32_t) = nullptr;
  void (*setup)(void *, std::int32_t) = nullptr;
  void (*original_load)(void *, void *, void *, void *) = nullptr;
  void (*destroy)(void *) = nullptr;
  void (*destroy_base)(void *) = nullptr;
  void (*deallocate)(void *) = nullptr;
  void (*snapshot)(void *, void **) = nullptr;
  void (*delete_snapshot)(void *) = nullptr;
  void (*flip_read)(void *) = nullptr;
  void (*rewind_read)(void *) = nullptr;
  std::int32_t (*read_byte)(void *) = nullptr;
  std::int32_t (*read_boolean)(void *) = nullptr;
  void (*read_header)(void *, void *) = nullptr;
  void (*read_body)(void *, void *, std::int32_t, void *) = nullptr;
  std::int32_t (*tick)(void *) = nullptr;
  void (*original_step)(void *) = nullptr;
  bool (*semantic_digest)(void *, std::uint64_t *) = nullptr;
  bool (*exercise_commands)(void *) = nullptr;
  void (*progress)(const Report &) = nullptr;
};

struct Request {
  bool enabled = false;
  void *context_a = nullptr;
  void *context_b = nullptr;
  void *parsed_match_json = nullptr;
  std::uint32_t steps_after_source_release = 0;
  bool exercise_commands = false;
};

using RunFn = Report (*)(const Api &, const Request &);
#endif

// Pinned runner identity. Android compares hard-coded libg/resources digests
// (cold_clone_adapter.inc:217-219); the iOS values are a different binary
// identity, so they are supplied by the caller (the shipped install artifact
// firstlight/runner_identity.json) and an empty field is a hard failure, never
// a wildcard.
//
// `libg_sha256` holds the engine-image identity digest of the Mach-O main
// image: SHA-256 with the code-signature blob excluded and the signature
// length fields normalized (probe_image_digest.h). The whole-file SHA-256
// cannot be pinned because the bundle seal rewrites the signature and therefore
// the whole-file hash; the signature-excluded digest keeps the original
// byte-coverage contract for every byte signing does not own.
struct Pins {
  char libg_sha256[65] = {};
  char content_fingerprint_sha256[65] = {};
  char content_assets_sha256[65] = {};
};

// Binds the research runner. Returns false when a different runner is already
// bound (a silent rebind would change who owns the one-shot admission).
bool bind_runner(RunFn run);

// Publishes the in-image runner (probe_cold_clone_runner.inc) into the RunFn
// slot. cold_clone_diagnostic.cpp is linked into the same probe library in the
// original, so run_cold_clone_on_frame's :249 call is a static edge there;
// this restores that edge once, at bootstrap, before the first frame.
bool bind_research_runner();

#if !defined(FIRSTLIGHT_LOCAL_APP)
// Load the diagnostic bundle's expected identity before publishing its frame entry.
int bind_installed_research_pins();
#endif

// The ported run body (cold_clone_diagnostic.cpp:105-210), and the original's
// default report when the diagnostic flag is off (:211-214).
Report Run(const Api &api, const Request &request);

// Binds the pinned digests. Any empty field keeps resources_verified false.
bool bind_pins(const Pins &pins);


// when all three are 64 lowercase hex and bind_pins accepted them; any other
// input leaves the pins unbound (the cold-clone admission then fails closed).
extern "C" __attribute__((visibility("default"))) int crprobe_host_local_bind_pins(
    const char *libg_sha256, const char *content_fingerprint_sha256,
    const char *content_assets_sha256);

// Binds the original per-frame owner update that the Android hook trampoline
// forwards to (g_original_cold_owner_update). iOS cannot install the inline
// hook, so the caller supplies the stock continuation when one exists.
bool bind_owner_update_original(void (*original)(void *, float));

// Android reads the local-app session state directly (cold_clone_adapter.inc:
// 264-278): g_local_boot_ready/g_local_foreground gate the first clamp, and
// g_local_running/g_local_native_manager/g_local_result_shown plus the
// g_local_commands drain and g_local_frames backlog gate the second. That state
// belongs to the iOS local session, which this research unit does not compile,
// so every original predicate is bound explicitly. bind_pacing() succeeds only
// when all of them are present; a partially bound table never guesses a clamp.
struct Pacing {
  bool (*backgrounded)() = nullptr;      // g_local_boot_ready && !g_local_foreground
  int (*queued_frames)() = nullptr;      // g_local_frames.size()
  bool (*running)() = nullptr;           // g_local_running
  bool (*manager_present)() = nullptr;   // g_local_native_manager != nullptr
  bool (*result_shown)() = nullptr;      // g_local_result_shown
  void (*process_commands)() = nullptr;  // process_local_commands(manager, tick)
};
bool bind_pacing(const Pacing &pacing);

// Owns the one-shot admission and returns the per-frame entry. Android
// cold_clone_adapter.inc:186-258.

// Android cold_clone_adapter.inc:262-282.
void owner_update(void *singleton, float seconds);

// Android cold_clone_adapter.inc:283-301. `base` is the engine image base.
// Returns true only when every sub-install succeeded. The iOS owner leg is

// installed by install_owner_update below.
bool install_owner_hook(std::uintptr_t base);


// one adapter pointer. Order: byte/stamp/identity/writable checks, then bind
// the stock trampoline, then publish. A missing anchor or failed bind leaves
// the slot zero, so the unarmed stub executes the stock body exactly once.
bool install_owner_update(std::uintptr_t base);

// Read-only receipt: site word + cave stamp + published pointer + binding.
bool owner_update_installed();

// Read-only evidence surface (no state change).
struct AdmissionEvidence {
  bool runner_bound = false;
  bool pins_bound = false;
  bool resources_verified = false;
  bool admitted = false;
  bool isolation_fields_located = false;
  bool engine_api_located = false;
  const char *isolation_gap = "";
  bool owner_update_site_located = false;
  const char *owner_update_gap = "";
};
AdmissionEvidence admission_evidence();

// The one-shot product Home boot (Android cold_clone_adapter.inc:186-193, the
// first half of run_cold_clone_on_frame). Its only caller is run_on_frame(),
// reached from the installed owner update on the client's module-update
// thread; there is no frontend entry. The body owns its one-shot latch: a
// call before boot/content readiness returns false without latching, and
// every call after the first successful entry is a no-op.
bool local_app_boot_home_once();


// (Android cold_clone_adapter.inc:186-258).
struct LocalPumpReceipt {
  bool ran = false;
  bool home = false;
  bool home_started = false;
  bool rename = false;
  bool publish = false;
  bool prepare_match = false;
  bool show_result = false;
  bool start_battle = false;
  bool battle_started = false;
  bool home_fallback = false;
  bool callbacks_attached = false;
  bool engine_bound = false;
  // C04 admission evidence, captured at the live-frame start point.
  bool admission_checked = false;
  bool frame_isolated = false;
  bool resources_verified = false;
  bool pins_bound = false;
  bool content_identity_ready = false;
  const char *home_blocked = "";
  const char *battle_blocked = "";
  std::size_t publish_bytes = 0;
  std::uint64_t generation = 0;
};

LocalPumpReceipt last_scene_pump_receipt();

}  // namespace cold_clone
}  // namespace crprobe
