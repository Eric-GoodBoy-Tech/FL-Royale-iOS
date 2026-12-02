// flshell_control.c — the shell's cr-native-control.v1 client.
//
// One request line in, one JSON response line out. Mirrors exactly how the T1

// shell exercises the SAME proven interface; it invents no engine data. If the
// probe control server is not reachable the function says so honestly instead
// of fabricating a response.

#include "FlShellBridge.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <dlfcn.h>

static void write_envelope(char *out, int capacity, const char *error) {
  if (out == NULL || capacity <= 0) return;
  snprintf(out, (size_t)capacity,
           "{\"ok\":false,\"gap\":\"shell-transport\",\"error\":\"%s\"}", error);
}

static int read_line(int fd, char *out, int capacity) {
  int used = 0;
  while (used < capacity - 1) {
    char chunk = 0;
    ssize_t n = recv(fd, &chunk, 1, 0);
    if (n == 0) break;                 // peer closed
    if (n < 0) {
      if (errno == EINTR) continue;
      return -1;
    }
    if (chunk == '\n') break;
    out[used++] = chunk;
  }
  out[used] = '\0';
  return used;
}

int flshell_probe_call(int port, const char *request, char *out, int capacity) {
  if (out == NULL || capacity <= 0) return -1;
  out[0] = '\0';
  if (port <= 0 || port >= 65536) {
    write_envelope(out, capacity, "invalid-port");
    return -2;
  }
  if (request == NULL || request[0] == '\0') {
    write_envelope(out, capacity, "empty-request");
    return -3;
  }

  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    write_envelope(out, capacity, "socket-failed");
    return -4;
  }

  struct timeval timeout = {.tv_sec = 8, .tv_usec = 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

  struct sockaddr_in address;
  memset(&address, 0, sizeof(address));
  address.sin_family = AF_INET;
  address.sin_port = htons((unsigned short)port);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
    close(fd);
    write_envelope(out, capacity, "connect-refused");
    return -5;
  }

  size_t length = strlen(request);
  size_t sent = 0;
  while (sent < length) {
    ssize_t n = send(fd, request + sent, length - sent, 0);
    if (n < 0) {
      if (errno == EINTR) continue;
      close(fd);
      write_envelope(out, capacity, "send-failed");
      return -6;
    }
    sent += (size_t)n;
  }
  if (send(fd, "\n", 1, 0) < 0) {
    close(fd);
    write_envelope(out, capacity, "send-failed");
    return -6;
  }

  int rc = read_line(fd, out, capacity);
  close(fd);
  if (rc < 0) {
    write_envelope(out, capacity, "recv-failed");
    return -7;
  }
  if (out[0] == '\0') {
    write_envelope(out, capacity, "empty-response");
    return -8;
  }
  return 0;
}


//
// The host state machine (result/leave/dialog gating, profile and AI deck
// stores) is in lib_flai_host.dylib. The shell is a separate dylib and only
// needs the UI actions, so each entry resolves the host symbol at call time.
// A probe-only product has no host: event reads report none and the actions
// fail closed to the shell's retained-match behavior.
typedef int (*HostTakeEventFn)(int *, long long *, int *, char *, int);
typedef int (*HostGenerationFn)(long long *);
typedef int (*HostActionFn)(void);
typedef int (*HostNameFn)(const char *);
typedef int (*HostPlayerNameFn)(char *, int);
typedef int (*HostPresentResultFn)(long long, int, char *, int, char *, int, char *, int);
typedef int (*HostRequestBattleFn)(const char *);

static void *flshell_host_symbol(const char *name) {
    return dlsym(RTLD_DEFAULT, name);
}

int flshell_diagnostic_port(void) {
    typedef int (*ServerPortFn)(void);
    ServerPortFn server_port = (ServerPortFn)flshell_host_symbol("crprobe_ios_server_port");
    return server_port != NULL ? server_port() : 0;
}

int flshell_uses_native_home(void) {
    typedef int (*LocalAppFn)(void);
    LocalAppFn local_app = (LocalAppFn)flshell_host_symbol("crprobe_ios_is_local_app");
    return local_app != NULL && local_app() == 1;
}

int flshell_read_product_scene(const char *request, char *out, int capacity) {
    if (out == NULL || capacity <= 0) return -1;
    typedef int (*SceneReadFn)(const char *, char *, size_t);
    SceneReadFn read_scene = (SceneReadFn)flshell_host_symbol("crprobe_host_local_scene_read");
    if (read_scene == NULL) {
        write_envelope(out, capacity, "product-scene-reader-unavailable");
        return -1;
    }
    if (read_scene(request, out, (size_t)capacity) != 1) {
        write_envelope(out, capacity, "product-scene-read-failed");
        return -1;
    }
    return 0;
}

int flshell_host_take_event(int *kind, long long *generation, int *code, char *text, int capacity) {
    HostTakeEventFn function = (HostTakeEventFn)flshell_host_symbol("FLHostSessionTakeHostEvent");
    if (function == NULL) return 0;
    return function(kind, generation, code, text, (size_t)capacity);
}

int flshell_host_active_generation(long long *generation) {
    HostGenerationFn function = (HostGenerationFn)flshell_host_symbol("FLHostSessionActiveGeneration");
    if (function == NULL) return -1;
    return function(generation);
}

int flshell_host_finish_current(void) {
    HostActionFn function = (HostActionFn)flshell_host_symbol("FLHostSessionFinishCurrent");
    return function != NULL ? function() : -1;
}

int flshell_host_finish_generation(long long generation) {
    typedef int (*FinishGenerationFn)(long long);
    FinishGenerationFn function = (FinishGenerationFn)flshell_host_symbol("FLHostSessionFinishGeneration");
    return function != NULL ? function(generation) : -1;
}

int flshell_host_leave_current(void) {
    HostActionFn function = (HostActionFn)flshell_host_symbol("FLHostSessionLeaveCurrent");
    return function != NULL ? function() : -1;
}

int flshell_host_present_result(long long generation, int code,
                                char *title, int title_capacity,
                                char *message, int message_capacity,
                                char *action, int action_capacity) {
    HostPresentResultFn function =
        (HostPresentResultFn)flshell_host_symbol("FLHostSessionPresentResult");
    if (function == NULL) return -1;
    return function(generation, code, title, title_capacity, message, message_capacity,
                    action, action_capacity);
}

int flshell_host_dismiss_result(void) {
    HostActionFn function = (HostActionFn)flshell_host_symbol("FLHostSessionDismissResult");
    return function != NULL ? function() : -1;
}

int flshell_host_validate_player_name(const char *name) {
    HostNameFn function = (HostNameFn)flshell_host_symbol("FLHostSessionValidatePlayerName");
    return function != NULL ? function(name) : -1;
}

int flshell_host_apply_player_name(const char *name) {
    HostNameFn function = (HostNameFn)flshell_host_symbol("FLHostSessionApplyPlayerName");
    return function != NULL ? function(name) : -1;
}

int flshell_host_player_name(char *out, int capacity) {
    HostPlayerNameFn function = (HostPlayerNameFn)flshell_host_symbol("FLHostSessionPlayerName");
    if (function == NULL) return -1;
    return function(out, (size_t)capacity);
}

int flshell_host_request_battle(const char *ai_id) {
    HostRequestBattleFn function =
        (HostRequestBattleFn)flshell_host_symbol("FLHostSessionRequestBattle");
    if (function == NULL || ai_id == NULL) return -1;
    return function(ai_id);
}
