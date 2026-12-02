#include "probe_observe_live.h"

#include <cstdio>
#include <cstring>

#include "probe_engine_bridge.h"
#include "probe_log.h"

namespace crprobe {
namespace {

// Anchors are looked up through the generated evidence table so that a missing
// offset is a needs_gap (PROBE_OFFSET_MISSING) and never a guessed constant.
constexpr const char *kSingletonGlobal = "kLiveSingletonGlobalOffset";
constexpr const char *kSingletonVtable = "kLiveSingletonVtableOffset";
constexpr const char *kControllerVtable = "kLiveControllerVtableOffset";
constexpr const char *kControllerField = "kLiveControllerFieldOffset";
constexpr const char *kManagerField = "kLiveManagerFieldOffset";
constexpr const char *kStateField = "kLiveStateFieldOffset";
constexpr const char *kReleasingMask = "kLiveReleasingStateMask";
constexpr const char *kManagerWorldField = "kLiveManagerWorldFieldOffset";

void set_failure(LiveHandle *out, const char *gap, const char *text) {
  std::snprintf(out->gap, sizeof(out->gap), "%s", gap != nullptr ? gap : "live-handle");
  std::snprintf(out->reason, sizeof(out->reason), "%s", text != nullptr ? text : "");
}

// Every anchor this module needs must resolve; otherwise the whole live path is
// a named gap instead of a partial read.
bool anchor(const char *name, std::uint64_t *value, LiveHandle *out, const char *step) {
  const char *gap = "";
  if (offset_lookup(name, value, &gap)) return true;
  char text[224] = {};
  std::snprintf(text, sizeof(text), "%s: anchor %s is not located (gap=%s)", step, name,
                gap[0] != '\0' ? gap : "unstated");
  set_failure(out, "live-offset-missing", text);
  return false;
}

}  // namespace

namespace {
// Last resolve result, kept for the observe encoder's diagnostics.
LiveHandle g_last_live = {};
}  // namespace

const LiveHandle *last_live_handle() { return &g_last_live; }

namespace {
bool live_handle_resolve_impl(LiveHandle *out) {
  if (out == nullptr) return false;
  std::memset(out, 0, sizeof(*out));

  // ---- base ---------------------------------------------------------------
  // The TEST-ONLY override is consulted first and only exists while the fixture
  // is armed (test_overrides_armed() is checked inside offset_lookup).
  std::uint64_t overridden = 0;
  if (test_overrides_armed() && offset_lookup(kTestLiveBaseAnchor, &overridden, nullptr) && overridden != 0) {
    out->base = overridden;
    out->base_overridden = true;
    out->image_located = true;
  } else {
    EngineImage image;
    std::memset(&image, 0, sizeof(image));
    engine_image(&image);
    out->image_located = image.located;
    out->base = image.located ? image.base : 0;
  }
  if (!out->image_located || out->base == 0) {
    set_failure(out, "live-image-not-located", "the main executable image is not located (probe not attached to a client)");
    return false;
  }

  std::uint64_t global_offset = 0;
  std::uint64_t singleton_vtable = 0;
  std::uint64_t controller_vtable = 0;
  std::uint64_t controller_field = 0;
  std::uint64_t manager_field = 0;
  std::uint64_t state_field = 0;
  std::uint64_t releasing_mask = 0;
  std::uint64_t world_field = 0;
  if (!anchor(kSingletonGlobal, &global_offset, out, "handle") ||
      !anchor(kSingletonVtable, &singleton_vtable, out, "handle") ||
      !anchor(kControllerVtable, &controller_vtable, out, "handle") ||
      !anchor(kControllerField, &controller_field, out, "handle") ||
      !anchor(kManagerField, &manager_field, out, "handle") ||
      !anchor(kStateField, &state_field, out, "handle") ||
      !anchor(kReleasingMask, &releasing_mask, out, "handle") ||
      !anchor(kManagerWorldField, &world_field, out, "world")) {
    return false;
  }
  out->vptr_g_expected = out->base + singleton_vtable;
  out->vptr_ctrl_expected = out->base + controller_vtable;

  // ---- step 1: g ----------------------------------------------------------
  if (!read_u64(out->base + global_offset, &out->g)) {
    char text[224] = {};
    std::snprintf(text, sizeof(text), "g = *(base+0x%llx) at 0x%llx is unreadable",
                  static_cast<unsigned long long>(global_offset),
                  static_cast<unsigned long long>(out->base + global_offset));
    set_failure(out, "live-global-unreadable", text);
    return false;
  }
  out->g_read = true;
  if (out->g == 0) {
    char text[224] = {};
    std::snprintf(text, sizeof(text), "g == 0 at base+0x%llx (the singleton is not created yet; A2 measured null until age 5.8-6.1 s)",
                  static_cast<unsigned long long>(global_offset));
    set_failure(out, "live-global-null", text);
    return false;
  }
  // vptr(g): reported as evidence, not used as a gate (the mandated gate is ctrl).
  out->vptr_g_read = read_u64(out->g, &out->vptr_g);
  out->vptr_g_ok = out->vptr_g_read && out->vptr_g == out->vptr_g_expected;

  // ---- step 2: ctrl -------------------------------------------------------
  if (!read_u64(out->g + controller_field, &out->ctrl)) {
    char text[224] = {};
    std::snprintf(text, sizeof(text), "ctrl = *(g+0x%llx) is unreadable (g=0x%llx)",
                  static_cast<unsigned long long>(controller_field), static_cast<unsigned long long>(out->g));
    set_failure(out, "live-controller-unreadable", text);
    return false;
  }
  out->ctrl_read = true;
  if (out->ctrl == 0) {
    char text[224] = {};
    std::snprintf(text, sizeof(text), "ctrl == 0 at g+0x%llx (g=0x%llx)",
                  static_cast<unsigned long long>(controller_field), static_cast<unsigned long long>(out->g));
    set_failure(out, "live-controller-null", text);
    return false;
  }

  // ---- step 3: ★ HARD PRE-GATE -------------------------------------------
  out->vptr_ctrl_read = read_u64(out->ctrl, &out->vptr_ctrl);
  out->vptr_gate_ok = out->vptr_ctrl_read && out->vptr_ctrl == out->vptr_ctrl_expected;
  // Diagnostic only (exactly the 0x2 false positive of ERRATA §52.2 / task-62):
  // read, but NEVER interpreted as a manager unless the gate above passed.
  out->untrusted_plus0x90_read = read_u64(out->ctrl + manager_field, &out->untrusted_plus0x90);

  // ---- step 4: state (releasing mask) ------------------------------------
  std::uint32_t raw_state = 0;
  if (read_u32(out->g + state_field, &raw_state)) {
    out->state_read = true;
    out->state = static_cast<std::int32_t>(raw_state);
    if (out->state >= 0 && out->state < 32) {
      out->state_gate_ok = ((1u << out->state) & static_cast<std::uint32_t>(releasing_mask)) != 0;
    }
  }

  if (!out->vptr_gate_ok) {
    char text[256] = {};
    std::snprintf(text, sizeof(text),
                  "vptr(ctrl)=0x%llx != base+0x%llx=0x%llx; state=%s. Refusing to interpret *(ctrl+0x%llx) "
                  "(untrusted read=0x%llx); the +0x90 slot of a non-controller is a plain field, not a manager",
                  static_cast<unsigned long long>(out->vptr_ctrl),
                  static_cast<unsigned long long>(controller_vtable),
                  static_cast<unsigned long long>(out->vptr_ctrl_expected),
                  out->state_read ? "read" : "unreadable",
                  static_cast<unsigned long long>(manager_field),
                  static_cast<unsigned long long>(out->untrusted_plus0x90));
    set_failure(out, "ctrl-not-controller", text);
    return false;
  }
  if (!out->state_read) {
    char text[224] = {};
    std::snprintf(text, sizeof(text), "state = int32(g+0x%llx) is unreadable (g=0x%llx)",
                  static_cast<unsigned long long>(state_field), static_cast<unsigned long long>(out->g));
    set_failure(out, "live-state-unreadable", text);
    return false;
  }
  if (!out->state_gate_ok) {
    char text[224] = {};
    std::snprintf(text, sizeof(text), "state=%d is not in the releasing set (mask 0x%llx = bits 3,4,8,9)",
                  out->state, static_cast<unsigned long long>(releasing_mask));
    set_failure(out, "state-not-releasing", text);
    return false;
  }

  // ---- step 5: mgr (only now is +0x90 a manager) --------------------------
  out->mgr = out->untrusted_plus0x90;
  if (!out->untrusted_plus0x90_read) {
    char text[224] = {};
    std::snprintf(text, sizeof(text), "mgr = *(ctrl+0x%llx) is unreadable though the vptr gate passed",
                  static_cast<unsigned long long>(manager_field));
    set_failure(out, "live-manager-unreadable", text);
    return false;
  }
  if (out->mgr == 0) {
    char text[224] = {};
    std::snprintf(text, sizeof(text),
                  "mgr == 0 at ctrl+0x%llx although vptr(ctrl) matches and state=%d is releasing (the client has not "
                  "built the manager yet)",
                  static_cast<unsigned long long>(manager_field), out->state);
    set_failure(out, "manager-null", text);
    return false;
  }
  out->mgr_ok = true;

  // ---- step 6: world (may legitimately be 0; the caller reports world-null) -
  out->world_read = read_u64(out->mgr + world_field, &out->world);
  out->resolved = true;
  return true;
}

}  // namespace

bool live_handle_resolve(LiveHandle *out) {
  const bool ok = live_handle_resolve_impl(out);
  if (out != nullptr) g_last_live = *out;
  return ok;
}

void write_live_handle_json(JsonWriter &json, const LiveHandle &handle) {
  json.begin_object("handle");
  json.field("base", static_cast<unsigned long long>(handle.base));
  json.field("baseOverridden", handle.base_overridden);
  json.field("imageLocated", handle.image_located);
  if (handle.g_read) json.field("g", static_cast<unsigned long long>(handle.g));
  if (handle.vptr_g_read) {
    json.field("vptrG", static_cast<unsigned long long>(handle.vptr_g));
    json.field("vptrGExpected", static_cast<unsigned long long>(handle.vptr_g_expected));
    json.field("vptrGOk", handle.vptr_g_ok);
  }
  if (handle.ctrl_read) json.field("ctrl", static_cast<unsigned long long>(handle.ctrl));
  if (handle.vptr_ctrl_read) json.field("vptrCtrl", static_cast<unsigned long long>(handle.vptr_ctrl));
  json.field("vptrCtrlExpected", static_cast<unsigned long long>(handle.vptr_ctrl_expected));
  json.field("vptrGateOk", handle.vptr_gate_ok);
  if (handle.untrusted_plus0x90_read) {
    // Explicitly labelled: this value is NOT a manager unless vptrGateOk.
    json.field("untrustedPlus0x90", static_cast<unsigned long long>(handle.untrusted_plus0x90));
    json.field("untrustedPlus0x90Note", "read-only diagnostic; never interpreted as a manager unless vptrGateOk");
  }
  if (handle.state_read) json.field("state", static_cast<long long>(handle.state));
  json.field("stateGateOk", handle.state_gate_ok);
  if (handle.vptr_gate_ok) json.field("mgr", static_cast<unsigned long long>(handle.mgr));
  json.field("mgrGateOk", handle.mgr_ok);
  if (handle.mgr_ok) {
    if (handle.world_read) {
      json.field("world", static_cast<unsigned long long>(handle.world));
    } else {
      json.field("world", nullptr);
      json.field("worldUnavailable", "mgr+0xa8 unreadable");
    }
  }
  json.field("resolved", handle.resolved);
  json.field("gap", handle.gap);
  json.field("reason", handle.reason);
  json.end_object();
}


// is_current_native_controller gates every native-render hook on the controller
// identity AND the manager it owns. The live-handle resolver is the only place
// on iOS that proves the controller identity (the hard vptr gate at step 3), so
// the manager-ownership half of that predicate lives here and is called from the
// live controller lease in probe_engine_bridge.cpp. `manager` is the owned
// manager resolved by the caller; the caller supplies the submitted-sequence
// analogue separately.
bool live_handle_controller_current(const LiveHandle &handle, std::uint64_t manager) {
  if (!handle.resolved || !handle.vptr_gate_ok || !handle.mgr_ok) return false;
  if (handle.ctrl == 0 || handle.mgr == 0 || manager == 0) return false;
  return handle.mgr == manager;
}

}  // namespace crprobe
