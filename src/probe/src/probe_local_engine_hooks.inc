// probe_local_engine_hooks.inc — implementation of probe_local_engine_hooks.h.
//
// Included at the end of probe_local_state.cpp, after probe_local_session.inc.
// Same rationale as that file: the probe-ios source list is frozen in build.sh,
// and probe_local_state.cpp is already the designated local-state module.

namespace {

constexpr std::uint64_t kLocalHookMissing = 0xFFFFFFFFFFFFFFFFull;

struct LocalHookInstallRecord {
  LocalHookInstallState state;
};

LocalHookInstallRecord g_local_hooks;

// C02-B: the proven stock execute entries and reservation field, recorded once
// by install_local_engine_bindings(). Record-only: no code is written and no
// entry is called by this unit.
LocalCommandExecuteBinding g_local_command_execute;

const char *const kLocalHookNames[kLocalHookPoints] = {
    "clan_text_set",   "card_execute",     "ability_execute", "client_reload",
    "offline_indicator", "ai_deck_refresh", "ai_deck_click",   "ai_deck_caption",
};

// Reads an int32 out of an engine record the caller already declared readable.
int read_int32(const void *base, std::size_t offset) {
  std::int32_t value = 0;
  std::memcpy(&value, static_cast<const std::uint8_t *>(base) + offset, sizeof(value));
  return value;
}

void write_int32(void *base, std::size_t offset, int value) {
  const std::int32_t stored = value;
  std::memcpy(static_cast<std::uint8_t *>(base) + offset, &stored, sizeof(stored));
}

}  // namespace

// ---------------------------------------------------------------------------
// Install contract
// ---------------------------------------------------------------------------

const char *local_hook_point_name(LocalHookPoint point) {
  const int index = static_cast<int>(point);
  if (index < 0 || index >= kLocalHookPoints) return "";
  return kLocalHookNames[index];
}

bool install_local_engine_hooks(const LocalHookBindings &bindings) {
  LocalHookInstallState state;
  for (int index = 0; index < kLocalHookPoints; ++index) {
    const std::uint64_t offset = bindings.offset[index];
    // 0 and PROBE_OFFSET_MISSING both mean "the generated table locates
    // nothing here". Nothing is defaulted and no address is invented.
    const bool present = offset != 0 && offset != kLocalHookMissing;
    state.offset[index] = offset;
    state.present[index] = present;
    if (present) {
      ++state.located;
    } else {
      ++state.missing;
    }
  }
  state.installed = state.missing == 0;
  g_local_hooks.state = state;
  return state.installed;
}

LocalHookInstallState local_hook_install_state() { return g_local_hooks.state; }

// ---------------------------------------------------------------------------
// local_app_scene.inc:5-17 — opponent header clan text
// ---------------------------------------------------------------------------

// local_app_scene.inc:5-17 — the body lives inline in probe_local_engine_hooks.h
// so the caller-identity regression and the live adapter run the same code.

// ---------------------------------------------------------------------------
// local_app_scene.inc:24-52 — retire one command's reservation
// ---------------------------------------------------------------------------

namespace {

void settle_vector(const LocalReservationVector &vector, const LocalReservationInput &input, std::size_t id_offset,
                   std::size_t cost_offset, int command_id, LocalReservationSettlement *settlement,
                   bool staged) {
  // :38-40: count<1 || count>64 || !readable(records, count*8) -> skip.
  // The pointer array itself and every record are bounded exactly like the
  // Android body; this unit now runs on the live execute path, so an
  // unreadable record must never be dereferenced.
  if (vector.records == nullptr) return;
  if (vector.count < 1 || vector.count > 64) return;
  if (!probe_process_range_is_readable(vector.records,
                                       static_cast<std::size_t>(vector.count) * sizeof(void *))) {
    return;
  }
  for (int index = 0; index < vector.count; ++index) {
    void *record = vector.records[index];
    // :43: the record is unreadable -> skip.
    if (record == nullptr || !probe_process_range_is_readable(record, 0x34)) continue;
    if (read_int32(record, id_offset) != command_id) continue;
    const int cost = read_int32(record, cost_offset);
    // :45: cost<=0 || cost>20 -> skip.
    if (cost <= 0 || cost > 20) continue;
    // :46-47: zero the cost word; every other field (ownership, lifetime and
    // the native hand/ghost records) is left untouched.
    write_int32(record, cost_offset, 0);
    ++settlement->retired;
    settlement->total_cost += cost;
    if (staged) {
      ++settlement->retired_staged;
    } else {
      ++settlement->retired_active;
    }
  }
  (void)input;
}

}  // namespace

LocalReservationSettlement local_settle_command_reservation(const LocalReservationInput &input) {
  LocalReservationSettlement settlement;
  // :25-29: only a running local battle, on its own manager, with a command
  // that belongs to the local player, is acknowledged here.
  if (!input.running || !input.manager_matches) return settlement;
  if (input.command_id <= 0) return settlement;
  if (input.command_account_high != input.player_account_high ||
      input.command_account_low != input.player_account_low) {
    return settlement;
  }
  settlement.applied = true;
  // :37-51: the active (+0x10) record and the staged (+0x20) record are both
  // retired, because the native acknowledgement only removes the active one
  // while input may still hold the staged copy of the same command.
  settle_vector(input.active, input, input.record_id_offset, input.record_cost_offset, input.command_id, &settlement,
                false);
  settle_vector(input.staged, input, input.record_id_offset, input.record_cost_offset, input.command_id, &settlement,
                true);
  return settlement;
}

// ---------------------------------------------------------------------------
// local_app_scene.inc:56-70 — execute wrappers
// ---------------------------------------------------------------------------

int local_card_execute(LocalCommandExecute original, void *command, void *manager, int phase, int feedback,
                       int command_card_id, LocalReservationSettle settle, void *settle_context) {
  if (original == nullptr) return 0;
  // :57: phase&2 is the acknowledgement phase; the reservation is retired
  // before the authoritative execution, not after it.
  if ((phase & 2) != 0 && settle != nullptr) settle(settle_context, command, command_card_id);
  return original(command, manager, phase, feedback);
}

LocalAbilityExecution local_ability_execute(LocalCommandExecute original, void *command, void *manager, int phase,
                                            int feedback, int command_ability_id, int command_due_tick, int tick,
                                            bool running, bool manager_matches, LocalReservationSettle settle,
                                            void *settle_context) {
  LocalAbilityExecution execution;
  // :61-64: the id/tick/due snapshot is taken before the settle clears the
  // record, so the logged due tick is the pre-settle value.
  execution.recorded = (phase & 2) != 0 && running && manager_matches;
  execution.id = execution.recorded ? command_ability_id : 0;
  execution.tick = execution.recorded ? tick : -1;
  execution.due = execution.recorded ? command_due_tick : -1;
  execution.phase = phase;
  if ((phase & 2) != 0 && settle != nullptr) settle(settle_context, command, command_ability_id);
  execution.result = original != nullptr ? original(command, manager, phase, feedback) : 0;
  return execution;
}

// ---------------------------------------------------------------------------
// C02-B — record the proven stock execute entries (local_app_scene.inc:71-76)
// ---------------------------------------------------------------------------

LocalCommandExecuteBinding bind_local_command_execute(std::uint64_t image_base, std::uint64_t card_rva,
                                                      std::uint64_t ability_rva,
                                                      std::uint64_t prediction_field) {
  LocalCommandExecuteBinding binding;
  binding.card_rva = card_rva;
  binding.ability_rva = ability_rva;
  binding.prediction_field = prediction_field;
  // 0 and the generated MISSING sentinel both mean "the table locates nothing
  // here"; nothing is defaulted and no address is invented.
  binding.card_located = card_rva != 0 && card_rva != kLocalHookMissing;
  binding.ability_located = ability_rva != 0 && ability_rva != kLocalHookMissing;
  binding.prediction_located = prediction_field != 0 && prediction_field != kLocalHookMissing;
  // The callable entries are only published once the main image is attached;
  // without it they stay 0 (unbound), never an invented slide base.
  if (image_base != 0) {
    if (binding.card_located) binding.card_entry = image_base + card_rva;
    if (binding.ability_located) binding.ability_entry = image_base + ability_rva;
  }
  g_local_command_execute = binding;
  return binding;
}

LocalCommandExecuteBinding local_command_execute_binding() { return g_local_command_execute; }

bool local_command_execute_ready() {
  const LocalCommandExecuteBinding binding = g_local_command_execute;
  return binding.card_located && binding.ability_located && binding.prediction_located;
}

bool local_command_execute_callable() {
  const LocalCommandExecuteBinding binding = g_local_command_execute;
  return binding.card_entry != 0 && binding.ability_entry != 0;
}

// ---------------------------------------------------------------------------
// local_app_scene.inc:78-98 — human touch command normalisation
// ---------------------------------------------------------------------------

bool local_touch_command_is_queued(void *command, void *const *queued_items, int queued_count) {
  if (queued_items == nullptr) return false;
  bool queued = false;
  // :83-86: the command must still be in the manager's queue (bounded at 128).
  for (int index = 0; index < queued_count && index < 128; ++index) {
    if (queued_items[index] == command) queued = true;
  }
  return queued;
}

LocalTouchCommand normalize_local_touch_command(int kind, int due_tick, int tick, int command_id) {
  LocalTouchCommand result;
  result.kind = kind;
  result.id = command_id;
  result.tick = tick;
  result.due_tick = due_tick;
  // :92-94: the stock twenty-tick (one second) boundary is preserved. An AI
  // command uses its own mailbox and never reaches this path.
  if (due_tick != tick + 20) {
    result.detail = "due-tick-not-stock-boundary";
    return result;
  }
  result.released = true;
  result.detail = "stock-boundary";
  return result;
}

// ---------------------------------------------------------------------------
// local_lifecycle.inc:6-13 — resume reload guard
// ---------------------------------------------------------------------------

bool local_client_reload_guard(bool boot_ready, bool controller_present, std::uint8_t *app_reload_byte) {
  // :7-11: a resumed online client reloads login/content. A local app that
  // already owns its Home scene keeps it and clears the reload request byte
  // instead of returning to the stock path.
  if (!boot_ready || !controller_present) return false;
  if (app_reload_byte != nullptr) *app_reload_byte = 0;
  return true;
}

// ---------------------------------------------------------------------------
// local_runtime_bridge.inc:28-37 — offline connection indicator
// ---------------------------------------------------------------------------

bool local_bad_connection_show(bool boot_ready, std::uint8_t *clip_hidden_byte, float *duration_seconds) {
  // :29: outside an initialised local app the stock body runs unchanged.
  if (boot_ready) return false;
  if (clip_hidden_byte != nullptr) *clip_hidden_byte = 1;
  if (duration_seconds != nullptr) *duration_seconds = 1.0f;
  return true;
}

// ---------------------------------------------------------------------------
// C18 — statically located offline-indicator show/hide anchors
//
// The pinned iOS client has two leaf entries with the same layout contract as
// Android libg+0x887510: x0=root, root+0x188 is the clip node, clip+8 is the
// hidden byte and root+0x190 is the notice duration. They are reached by the
// stock client with direct BLs (show 0x100017E0C; hide 0x100017A94 and
// 0x100019B40), so the stock edge cannot be intercepted without a __TEXT
// write. B21-C01 installs the guard at the exact stock show call instead
// (build-time BL 0x17E0C -> cave -> slot -> local_bad_connection_show_entry;
// see the show-site section below). B21-C02 removes the former C18-B
// frame-edge hide drive: no frame edge runs the indicator policy, so an
// unarmed slot leaves the stock show observable unchanged (the original
// install-failure contract) and there is no asynchronous hide or second
// suppression path. Android local_runtime_bridge.inc:29 returns early when
// g_local_boot_ready; the armed show-site entry returns synchronously for the
// same observable state.
// ---------------------------------------------------------------------------

namespace {

// Exact instruction bytes at the pinned image's __TEXT offsets.
constexpr std::uint8_t kLocalOfflineShowBytes[28] = {
    0x08, 0xc4, 0x40, 0xf9, 0xa8, 0x00, 0x00, 0xb4, 0x29, 0x00, 0x80, 0x52,
    0x09, 0x21, 0x00, 0x39, 0x08, 0xf0, 0xa7, 0x52, 0x08, 0x90, 0x01, 0xb9,
    0xc0, 0x03, 0x5f, 0xd6,
};
constexpr std::uint8_t kLocalOfflineHideBytes[20] = {
    0x08, 0xc4, 0x40, 0xf9, 0x68, 0x00, 0x00, 0xb4, 0x1f, 0x21, 0x00, 0x39,
    0x1f, 0x90, 0x01, 0xb9, 0xc0, 0x03, 0x5f, 0xd6,
};
// Stock getter witness. Both stock hide call sites run
// `bl 0x1000F1878; cbz x0; bl 0x1000F1878; bl 0x1000F3894`, so the getter
// resolves root for the stock show/hide pair. Its 32-byte entry is verified
// as the pinned-build identity only (R01-D9: 0x0F1878 is a shared thunk); it
// is never called and no offset is derived from it at runtime. The root chain
// (gate mode==3/4/(mode&~1)==8, singleton+0x20, controller+0x38) is static
// disassembly evidence in verification.log §3, not bind-time bytes.
constexpr std::uint8_t kLocalOfflineRootFieldWitnessBytes[32] = {
    0xfd, 0x7b, 0xbf, 0xa9, 0xfd, 0x03, 0x00, 0x91, 0x2d, 0x63, 0x0c, 0x94,
    0x60, 0x00, 0x00, 0xb4, 0xfd, 0x7b, 0xc1, 0xa8, 0x32, 0x74, 0x0c, 0x14,
    0xfd, 0x7b, 0xc1, 0xa8, 0xc0, 0x03, 0x5f, 0xd6,
};

LocalOfflineIndicatorDriver g_offline_driver;
pthread_mutex_t g_offline_mutex = PTHREAD_MUTEX_INITIALIZER;

bool offline_bytes_match(std::uint64_t address, const std::uint8_t *bytes, std::size_t size) {
  if (address == 0) return false;
  return std::memcmp(reinterpret_cast<const void *>(address), bytes, size) == 0;
}

}  // namespace

LocalOfflineIndicatorDriver bind_local_offline_indicator(std::uint64_t image_base) {
  LocalOfflineIndicatorDriver driver;
  if (image_base != 0) {
    driver.show_verified =
        offline_bytes_match(image_base + driver.show_rva, kLocalOfflineShowBytes, sizeof(kLocalOfflineShowBytes));
    driver.hide_verified =
        offline_bytes_match(image_base + driver.hide_rva, kLocalOfflineHideBytes, sizeof(kLocalOfflineHideBytes));
    driver.root_witness_verified =
        offline_bytes_match(image_base + driver.root_witness_rva, kLocalOfflineRootFieldWitnessBytes,
                            sizeof(kLocalOfflineRootFieldWitnessBytes));
    driver.ready = driver.show_verified && driver.hide_verified && driver.root_witness_verified;
    if (driver.show_verified) driver.show_entry = image_base + driver.show_rva;
    driver.image_base = image_base;
  }
  driver.carrier = "bootstrap-install (no frame drive)";
  driver.detail = driver.ready
                      ? "bound (show+hide+root-witness byte-verified)"
                      : (image_base == 0 ? "image-absent (fail-closed)" : "anchor-mismatch (fail-closed)");
  pthread_mutex_lock(&g_offline_mutex);
  g_offline_driver = driver;
  pthread_mutex_unlock(&g_offline_mutex);
  return driver;
}

LocalOfflineIndicatorDriver local_offline_indicator_driver() {
  LocalOfflineIndicatorDriver driver;
  pthread_mutex_lock(&g_offline_mutex);
  driver = g_offline_driver;
  pthread_mutex_unlock(&g_offline_mutex);
  return driver;
}

// ---------------------------------------------------------------------------
// B21-C01 CU-000289/290 — exact build-time show-site carrier
// ---------------------------------------------------------------------------
//
// Android local_runtime_bridge.inc:28-42 installs the guard at the stock show
// entry (libg+0x887510): boot_ready -> return, else the stock body. The pinned
// iOS twin is the 28-byte show leaf 0x1000F38A8, reached by exactly one direct
// BL at 0x100017E0C. patch_app_buildtime.py keeps that instruction a BL and
// redirects it to a cave: a zero slot branches to the byte-verified stock
// leaf, an armed slot tail-calls local_bad_connection_show_entry with the
// leaf's own ABI. Because the site remains a BL, x30 is 0x100017E10 in both
// paths, so the entry's and the leaf's `ret` return to the stock continuation
// without a stub frame or a displaced-word replay.
//
// The input/state owner is the one local session (boot_ready); the entry keeps
// no clock, generation or connection state. On the boot_ready-false branch it
// forwards to the driver's own show_entry, which bind_local_offline_indicator()
// already byte-verified, so no field offset is re-derived at the live site.
namespace {
using LocalOfflineStockShow = void (*)(void *);
LocalOfflineStockShow g_offline_stock_show = nullptr;
std::uint64_t g_offline_show_calls = 0;
std::uint64_t g_offline_show_suppressions = 0;
// Cheap install latch. The site/cave/slot are verified once by
// install_local_offline_show_entry before the slot is published; state
// readers only need to know that the synchronous owner is active.
std::uint8_t g_offline_show_armed = 0;

bool offline_show_cave_stamp_ok(std::uint64_t base) {
  using namespace buildtime_patch;
  std::uint8_t stamp[16] = {};
  if (!::probe_offline_login_pointer_guard::read_bytes(
          base + kOfflineShowCaveOffset + kOfflineShowCaveStampOffset, stamp, sizeof(stamp)))
    return false;
  if (std::memcmp(stamp, kOfflineShowCaveMagic, 8) != 0) return false;
  std::uint32_t schema = 0;
  std::uint32_t crc = 0;
  std::memcpy(&schema, stamp + 8, sizeof(schema));
  std::memcpy(&crc, stamp + 12, sizeof(crc));
  if (schema != kSchema) return false;
  std::uint8_t code[static_cast<std::size_t>(kOfflineShowCaveCodeSize)] = {};
  if (!::probe_offline_login_pointer_guard::read_bytes(base + kOfflineShowCaveOffset, code,
                                                       sizeof(code)))
    return false;
  std::uint32_t value = 0x811C9DC5u;
  for (std::size_t index = 0; index < sizeof(code); ++index) {
    value ^= code[index];
    value *= 0x01000193u;
  }
  return value == crc && crc == kOfflineShowCaveCodeFnv1a32;
}
}  // namespace

void local_bad_connection_show_entry(void *root) {
  // local_runtime_bridge.inc:29: inside an initialised local app the stock
  // show is suppressed synchronously, at the show call itself.
  if (session_boot_ready()) {
    __atomic_fetch_add(&g_offline_show_suppressions, 1, __ATOMIC_RELAXED);
    return;
  }
  // :30-37: otherwise the stock body runs. The stock leaf is the exact body
  // and is only reachable when the driver verified its bytes and the slot was
  // armed after that verification.
  LocalOfflineStockShow stock = __atomic_load_n(&g_offline_stock_show, __ATOMIC_ACQUIRE);
  if (stock == nullptr) return;
  __atomic_fetch_add(&g_offline_show_calls, 1, __ATOMIC_RELAXED);
  stock(root);
}

LocalOfflineShowEntryState local_offline_show_entry_state() {
  LocalOfflineShowEntryState state;
  state.installed = local_offline_show_entry_installed();
  state.calls = __atomic_load_n(&g_offline_show_calls, __ATOMIC_RELAXED);
  state.suppressions = __atomic_load_n(&g_offline_show_suppressions, __ATOMIC_RELAXED);
  return state;
}

bool install_local_offline_show_entry(std::uintptr_t base) {
  using namespace buildtime_patch;
  if (base == 0) return false;
  std::uint32_t site_word = 0;
  if (!read_u32(base + kOfflineShowSiteOffset, &site_word) ||
      site_word != kOfflineShowSiteWord)
    return false;
  const std::int64_t delta =
      static_cast<std::int64_t>(((site_word & 0x03FFFFFFu) ^ 0x02000000u) - 0x02000000u);
  if (base + kOfflineShowSiteOffset + delta * 4 != base + kOfflineShowStubOffset) return false;
  if (!offline_show_cave_stamp_ok(base)) return false;
  const std::uint64_t slot = base + kOfflineShowSlotOffset;
  bool mapped = false;
  bool writable = false;
  if (!address_region_facts(slot, &mapped, nullptr, &writable, nullptr) || !mapped || !writable)
    return false;
  if (slot % alignof(std::uint64_t) != 0) return false;
  // The boot_ready-false branch forwards to the stock show leaf; require the
  // same evidence that armed the driver before publishing the entry.
  const LocalOfflineIndicatorDriver driver = local_offline_indicator_driver();
  if (!driver.ready || driver.show_entry != base + driver.show_rva) return false;
  LocalOfflineStockShow expected = &local_bad_connection_show_entry;
  const std::uint64_t existing =
      __atomic_load_n(reinterpret_cast<const std::uint64_t *>(slot), __ATOMIC_ACQUIRE);
  if (existing != 0) {
    const bool same = existing == reinterpret_cast<std::uint64_t>(expected) &&
                      __atomic_load_n(&g_offline_stock_show, __ATOMIC_ACQUIRE) ==
                          reinterpret_cast<LocalOfflineStockShow>(driver.show_entry);
    if (same) __atomic_store_n(&g_offline_show_armed, 1, __ATOMIC_RELEASE);
    return same;
  }
  // Publish the fallback target before the slot: an armed slot never forwards
  // through a null stock entry.
  __atomic_store_n(&g_offline_stock_show,
                   reinterpret_cast<LocalOfflineStockShow>(driver.show_entry),
                   __ATOMIC_RELEASE);
  std::uint64_t zero = 0;
  if (!__atomic_compare_exchange_n(reinterpret_cast<std::uint64_t *>(slot), &zero,
                                   reinterpret_cast<std::uint64_t>(expected), false,
                                   __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
    const bool same = zero == reinterpret_cast<std::uint64_t>(expected);
    if (same) __atomic_store_n(&g_offline_show_armed, 1, __ATOMIC_RELEASE);
    return same;
  }
  __atomic_store_n(&g_offline_show_armed, 1, __ATOMIC_RELEASE);
  CRPROBE_LOGI("offline show-site carrier installed site=0x%llx cave=0x%llx slot=0x%llx",
               static_cast<unsigned long long>(kOfflineShowSiteOffset),
               static_cast<unsigned long long>(kOfflineShowStubOffset),
               static_cast<unsigned long long>(kOfflineShowSlotOffset));
  return true;
}

bool local_offline_show_entry_installed() {
  return __atomic_load_n(&g_offline_show_armed, __ATOMIC_ACQUIRE) != 0;
}

// ---------------------------------------------------------------------------
// local_ai_deck_button.inc:6-51 — Decks-page AI button
// ---------------------------------------------------------------------------

LocalAiDeckRefresh local_ai_deck_button_refresh(std::uint8_t *button, void *const *children, unsigned child_count,
                                                LocalTextFieldPredicate is_text_field, LocalTextSetter set_text,
                                                const LocalAiDeckLayout &layout) {
  LocalAiDeckRefresh result;
  // :7-8: no button object -> nothing to make available.
  if (button == nullptr) return result;
  // :9-10: this replaces the online availability gate entirely.
  button[layout.enabled_byte] = 1;
  button[layout.visible_byte] = 1;
  result.enabled = true;
  // :15: count>64 is the Android bound; beyond it the caption walk is skipped.
  if (child_count > 64) return result;
  result.bounds_ok = true;
  // :19-28: only TextField children (the same predicate GameButton's native
  // caption sizing uses) receive the local caption.
  for (unsigned index = 0; index < child_count; ++index) {
    void *child = children != nullptr ? children[index] : nullptr;
    if (child == nullptr) continue;
    if (is_text_field == nullptr || !is_text_field(child)) continue;
    if (set_text == nullptr) continue;
    set_text(child, "USE FOR AI");
    ++result.captions;
  }
  return result;
}

// ---------------------------------------------------------------------------
// Per-unit installers — Android's five install_local_* units
// ---------------------------------------------------------------------------

namespace {

// Projects one Android install_local_* unit onto the shared binding table.
// Only the anchor values the caller resolved are consulted; nothing is
// defaulted, no address is invented and no code is written.
LocalHookUnitState bind_local_hook_unit(const char *unit, const LocalHookBindings &bindings,
                                        const LocalHookPoint *points, int point_count) {
  LocalHookUnitState state;
  state.unit = unit;
  for (int index = 0; index < point_count; ++index) {
    const int point = static_cast<int>(points[index]);
    const std::uint64_t offset = bindings.offset[point];
    const bool present = offset != 0 && offset != kLocalHookMissing;
    state.offset[point] = offset;
    state.present[point] = present;
    if (present) {
      ++state.located;
    } else {
      ++state.missing;
    }
  }
  state.installed = state.missing == 0;
  return state;
}

}  // namespace

// Android local_app_scene.inc:18-22: one text-setter entry. The iOS build-time
// carrier (HOME_CARRIERS[4], site 0xF5568, slot 0x1015BF278) is the actual
// install; this unit records the located binding and reports installed only
// after the bridge verified and published that carrier.
namespace {
bool g_battle_identity_carrier = false;
bool g_local_lifecycle_carrier = false;
}
void note_battle_identity_carrier(bool installed) { g_battle_identity_carrier = installed; }
void note_local_lifecycle_carrier(bool installed) { g_local_lifecycle_carrier = installed; }
bool local_lifecycle_carrier_installed() { return g_local_lifecycle_carrier; }

LocalHookUnitState install_local_battle_identity(const LocalHookBindings &bindings) {
  static const LocalHookPoint kPoints[] = {LocalHookPoint::clan_text_set};
  LocalHookUnitState state = bind_local_hook_unit("battle_identity", bindings, kPoints, 1);
  state.installed = state.installed || g_battle_identity_carrier;
  return state;
}

// Android local_app_scene.inc:71-76: the card and ability execute entries.
LocalHookUnitState install_local_command_accounting(const LocalHookBindings &bindings) {
  static const LocalHookPoint kPoints[] = {LocalHookPoint::card_execute, LocalHookPoint::ability_execute};
  return bind_local_hook_unit("command_accounting", bindings, kPoints, 2);
}

// Android local_lifecycle.inc:14-17: the resume/reload entry. The B28
// build-time carrier (site 0x17E14, slot 0x101512338) is the actual
// install; this unit records the located table binding and reports
// installed only after the bridge verified and published that carrier.
LocalHookUnitState install_local_lifecycle(const LocalHookBindings &bindings) {
  static const LocalHookPoint kPoints[] = {LocalHookPoint::client_reload};
  LocalHookUnitState state = bind_local_hook_unit("lifecycle", bindings, kPoints, 1);
  state.installed = state.installed || g_local_lifecycle_carrier;
  return state;
}

// Android local_runtime_bridge.inc:38-42: the offline connection indicator.
LocalHookUnitState install_local_offline_ui(const LocalHookBindings &bindings) {
  static const LocalHookPoint kPoints[] = {LocalHookPoint::offline_indicator};
  const int point = static_cast<int>(LocalHookPoint::offline_indicator);
  const std::uint64_t provided = bindings.offset[point];
  const LocalOfflineIndicatorDriver driver = local_offline_indicator_driver();
  // Android install_inline_hook writes the stock show entry. The iOS
  // equivalent is the B21-C01 build-time BL carrier: 0x17E0C -> cave -> slot
  // -> local_bad_connection_show_entry. Arm it only after the driver verified
  // the show, hide and root-witness bytes, because the body's else branch
  // forwards to that verified show leaf. A stale/unpatched app leaves the
  // slot zero, so the cave stub runs the stock leaf and this unit reports
  // not-installed; B21-C02 keeps that failure path as the stock show, with no
  // frame-edge fallback.
  EngineImage image = {};
  engine_image(&image);
  const bool carrier = image.located && install_local_offline_show_entry(image.base);
  // `installed` is the Android install, not the generated table row. A row
  // only locates the stock show leaf; it does not arm the hook. Report the
  // unit installed only when the driver verified the stock bytes AND the
  // exact site/cave/slot carrier armed; otherwise a stale app that happens
  // to carry a row would read as installed while the stock show still runs.
  LocalHookBindings effective = bindings;
  if ((provided == 0 || provided == kLocalHookMissing) && driver.ready && carrier) {
    effective.offset[point] = driver.show_rva;
  }
  LocalHookUnitState state = bind_local_hook_unit("offline_ui", effective, kPoints, 1);
  state.installed = driver.ready && carrier;
  return state;
}

// Android local_ai_deck_button.inc:53-62: refresh, click and the caption
// setter the refresh body calls directly.
LocalHookUnitState install_local_ai_deck_button(const LocalHookBindings &bindings) {
  static const LocalHookPoint kPoints[] = {LocalHookPoint::ai_deck_refresh, LocalHookPoint::ai_deck_click,
                                           LocalHookPoint::ai_deck_caption};
  return bind_local_hook_unit("ai_deck_button", bindings, kPoints, 3);
}
