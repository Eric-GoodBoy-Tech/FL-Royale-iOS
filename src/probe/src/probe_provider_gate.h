#pragma once

// C19-B: pure provider-gate helpers shared by the live install/epoch path and
// the host test. They carry no state and are not a second state machine: the
// only writer of the four remaining flags stays
// mark_remaining_runtime_shared_hooks_bound(), and the only aggregate stays
// remaining_refresh_installed_state().
//
// Android's remaining install supplies four provider-derived flags in this
// order: combat, phase, phase, combat (remaining_runtime_telemetry.inc:2328-2332).
// A provider is ready only when it reports both attested and installed, so a
// missing provider withholds the remaining ring instead of passing open.

namespace crprobe {

struct RemainingProviderBinding {
  bool area_lifecycle;
  bool tower_aggro;
  bool tower_activation;
  bool lifetime;
};

inline bool probe_provider_ready(bool attested, bool installed) { return attested && installed; }

inline RemainingProviderBinding probe_remaining_provider_binding(bool physical_install, bool combat_ready,
                                                                 bool phase_ready) {
  return RemainingProviderBinding{
      physical_install && combat_ready,
      physical_install && phase_ready,
      physical_install && phase_ready,
      physical_install && combat_ready,
  };
}

inline bool probe_remaining_installed_state(bool attested, bool area_damage_installed,
                                            const RemainingProviderBinding &bound) {
  return attested && area_damage_installed && bound.area_lifecycle && bound.tower_aggro &&
         bound.tower_activation && bound.lifetime;
}

}  // namespace crprobe
