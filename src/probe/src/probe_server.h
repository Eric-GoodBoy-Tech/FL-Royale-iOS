#pragma once

#include <cstddef>
#include <cstdint>

namespace crprobe {

// Control endpoint spoken by FirstLight_CR/native_runner/cr_native_env.py.
// Overridable through CRPROBE_IOS_PORT / CR_CONTROL_PORT for a test run.
constexpr std::uint16_t kDefaultControlPort = 26789;

// Starts the detached worker which binds 127.0.0.1:port. Returns
//   0  worker started or already running (listen readiness is separate)
//   2  control worker could not be created
//   3  carrier latch not closed (C13 install -> latch -> serve order)
int server_start(std::uint16_t port);

bool server_listening();
std::uint16_t server_port();
std::uint64_t server_uptime_ms();

// The whole command surface, independent of sockets so it can be unit-checked
// in-process. Always writes one complete JSON object (never a newline).
void dispatch_command(const char *command, char *response, std::size_t response_size);

}  // namespace crprobe
