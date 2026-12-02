#include "bionic_shim.h"
#include "probe_battle_picker_bridge.h"
#include "probe_control_receive.h"
#include "probe_native_touch.h"

#include <cstdio>
#include <cstring>
#include <sys/socket.h>
#include <unistd.h>

namespace {
bool select_opponent(void *, std::uint64_t request) {
  crprobe::battlepicker::OnNativeBattleReady(request, "general", 1);
  return true;
}

bool check_picker() {
  namespace picker = crprobe::battlepicker;
  picker::BattlePickerHost host{};
  host.request = select_opponent;
  if (!picker::InitBattlePickerBridge(&host) || !picker::RequestBattlePickerFromGameThread()) {
    return false;
  }

  picker::ReadyBattleRequest ready{};
  const bool received = picker::TakeReadyBattleRequest(&ready);
  const bool consumed = !picker::TakeReadyBattleRequest(&ready);
  picker::ShutdownBattlePickerBridge();
  return received && consumed && ready.request_id > 0 &&
         ready.model_generation == 1 && std::strcmp(ready.ai_id, "general") == 0;
}

bool check_touch() {
  std::int32_t x = 0;
  std::int32_t y = 0;
  return crprobe::native_touch_map_view_point(270, 480, 540, 960, &x, &y) &&
         x == 540 && y == 960;
}

bool check_control() {
  int sockets[2];
  if (::socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) != 0) return false;

  const char request[] = "status\r\n";
  char response[16] = {};
  const bool sent = ::write(sockets[0], request, sizeof(request) - 1) == sizeof(request) - 1;
  ::shutdown(sockets[0], SHUT_WR);
  const bool read = sent && crprobe::receive_live_control_command(sockets[1], response, sizeof(response));
  ::close(sockets[0]);
  ::close(sockets[1]);
  return read && std::strcmp(response, "status") == 0;
}

bool check_shim() {
  const int previous = bionic_shim_get_log_min_priority();
  bionic_shim_set_log_min_priority(4);
  const bool changed = bionic_shim_get_log_min_priority() == 4;
  bionic_shim_set_log_min_priority(previous);
  return changed && bionic_shim_egl_backend_present() == 0;
}
}

int main() {
  if (!check_picker()) {
    std::fputs("Battle picker request did not complete\n", stderr);
    return 1;
  }
  if (!check_touch()) {
    std::fputs("Touch coordinates mapped incorrectly\n", stderr);
    return 1;
  }
  if (!check_control()) {
    std::fputs("Control command could not be read\n", stderr);
    return 1;
  }
  if (!check_shim()) {
    std::fputs("Compatibility layer check failed\n", stderr);
    return 1;
  }
}
