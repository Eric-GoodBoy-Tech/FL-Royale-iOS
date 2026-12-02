// FlShellBridge.h — the C ABI shared by the shell dylib's pieces.
//
// WHAT THIS IS (see ../report.md §1)
//   The L7 product-face surface, built as a *dylib* (`libflshell.dylib`) that
//   is loaded INTO the real NR client process via the client's own

//   It is NOT a standalone app and it does NOT host the client.
//
//   Product scene reads call the co-resident probe directly. The diagnostic
//   console uses the probe's cr-native-control.v1 loopback protocol.
//
// HONESTY
//   The shell never invents engine data. When no engine is attached the probe
//   itself answers `engine-not-attached`; that answer is shown verbatim and
//   written to `Documents/probe-transcript.json`.

#ifndef FLSHELL_BRIDGE_H
#define FLSHELL_BRIDGE_H

#ifdef __cplusplus
extern "C" {
#endif

// --- implemented by flshell_control.c (the cr-native-control.v1 client) -------
// Opens a short-lived TCP connection to 127.0.0.1:port, sends one request line
// (`verb` + optional ` payload`), reads one JSON line into `out`, returns 0 on
// success. On failure `out` is filled with an honest {"ok":false,...} envelope.
int flshell_probe_call(int port, const char *request, char *out, int capacity);
// The installed probe's research endpoint. Product builds publish zero.
int flshell_diagnostic_port(void);
// The local product binds its platform UI over the stock Home controller.
int flshell_uses_native_home(void);
int flshell_read_product_scene(const char *request, char *out, int capacity);

// --- implemented by ShellSurface.swift (@_cdecl) ------------------------------
// Called from the dylib constructor (flshell_install.m). Schedules the product
// face to attach to the client's key window once the app is up.
void flshell_install(void);
void flshell_set_port(int port);


// The result/leave/dialog state machine lives in lib_flai_host (the Android
// LocalBattleRuntime analogue). The shell is the product surface that displays
// it, so it consumes the ordered host events and invokes the positive/negative
// actions. Each entry resolves the host symbol at call time; a probe-only
// product (no host dylib) returns -1 / no event and the shell falls back to
// its retained-match behavior.
enum {
    FLSHELL_HOST_EVENT_NONE = 0,
    FLSHELL_HOST_EVENT_OFFLINE_NOTICE = 1,
    FLSHELL_HOST_EVENT_RENAME = 2,
    FLSHELL_HOST_EVENT_RESULT = 3,
    FLSHELL_HOST_EVENT_NOTICE = 4,
    // The original onNativeBattleCreated arrival, the failed start's Home
    // request (LocalBattleRuntime.java:104-105 / local_app_scene.inc:244), the
    // picker request ending without a ready, and the pump dropping a submitted
    // fixture before a start (local_app_scene.inc:222-224; the surface stays Home).
    FLSHELL_HOST_EVENT_BATTLE_CREATED = 5,
    FLSHELL_HOST_EVENT_BATTLE_ABANDONED = 6,
    FLSHELL_HOST_EVENT_BATTLE_START_CANCELLED = 7,
    FLSHELL_HOST_EVENT_BATTLE_START_DROPPED = 8
};
int flshell_host_take_event(int *kind, long long *generation, int *code, char *text, int capacity);
int flshell_host_active_generation(long long *generation);
int flshell_host_finish_current(void);
int flshell_host_finish_generation(long long generation);
int flshell_host_leave_current(void);
// java:146-148 at the display edge: 1 = show (the texts are the original
// dialog title/message/positive button), 0 = dropped by the host guard.
int flshell_host_present_result(long long generation, int code,
                                char *title, int title_capacity,
                                char *message, int message_capacity,
                                char *action, int action_capacity);
// The result surface closed (return-home or leave).
int flshell_host_dismiss_result(void);
int flshell_host_validate_player_name(const char *name);
int flshell_host_apply_player_name(const char *name);
int flshell_host_player_name(char *out, int capacity);
// The product face's start: Android BattlePickerRouter.requestFromNative ->
// model preload -> nativeOnBattleReady. The shell's AI page is the picker
// presentation, so the selected id is handed to the host bridge; the real
// request id, preload and ready mailbox stay the probe's. 1 = a request owns
// the start (a duplicate click while a dialog/load is active is covered by
// the first request), 0 = this click is not the picker's (no request exists;
// the lobby stays usable and the same path may be used again), -1 =
// host/probe image unavailable.
int flshell_host_request_battle(const char *ai_id);

#ifdef __cplusplus
}
#endif

#endif  // FLSHELL_BRIDGE_H
