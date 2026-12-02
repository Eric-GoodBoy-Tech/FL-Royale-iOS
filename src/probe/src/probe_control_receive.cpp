#include "probe_control_receive.h"

#include <sys/socket.h>
#include <sys/types.h>

#include <cstring>

namespace crprobe {

bool receive_live_control_command(int fd, char *command, std::size_t capacity) {
  if (command == nullptr || capacity < 2) {
    return false;
  }
  std::size_t used = 0;
  command[0] = '\0';
  while (used + 1 < capacity) {
    const ssize_t received = ::recv(fd, command + used, capacity - used - 1, 0);
    if (received <= 0) {
      return false;
    }
    used += static_cast<std::size_t>(received);
    command[used] = '\0';
    char *const newline = std::strpbrk(command, "\r\n");
    if (newline != nullptr) {
      *newline = '\0';
      return true;
    }
  }
  return false;
}

void receive_control_request_once(int fd, char *command, std::size_t capacity) {
  if (command == nullptr || capacity < 2) {
    return;
  }
  std::size_t used = 0;
  command[0] = '\0';
  while (used + 1 < capacity) {
    const ssize_t received = ::recv(fd, command + used, capacity - used - 1, 0);
    if (received <= 0) {
      break;
    }
    used += static_cast<std::size_t>(received);
    command[used] = '\0';
    char *const newline = std::strpbrk(command, "\r\n");
    if (newline != nullptr) {
      *newline = '\0';
      break;
    }
  }
}

}  // namespace crprobe
