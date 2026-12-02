#pragma once

#include <cstdint>


// FL-Royale baseline cr_replay_probe.cpp:8086 (setter block) and :2345
// (pending clear) both suppress only events 2 and 3, and only while the
// offline control session is active. There is no event 4/5 extension and no
// local-owner term in the reference. The iOS-only 4/5 branch that lived here
// was a deviation, not a platform mechanism.
inline bool probe_suppress_local_event(std::uint32_t event, bool offline_session_active) {
  return offline_session_active && (event == 2 || event == 3);
}