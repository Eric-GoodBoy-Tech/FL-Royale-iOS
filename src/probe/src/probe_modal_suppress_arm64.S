// probe_modal_suppress_arm64.S -- setter trampoline for the offline
// connection-error suppression (FAITHFUL port of the Android original, see the
// block comment in probe_engine_bridge.cpp).
//
// WHAT THIS IS
//   The stock GameApp error-event setter lives at image offset 0x18294
//   (offsets table `kGameAppPendingEventSetterOffset`).  On iOS the entry is
//   redirected ON DISK by tools/patch_app_buildtime.py (4-byte `b` into a
//   __TEXT code cave); that cave loads the function pointer stored in the
//   writable __DATA slot emitted by the same tool and tail-calls
//   _crprobe_game_app_pending_event_setter_stub below.  install_offline_error_suppression_ios only publishes
//   that pointer (a data store).  macOS/Catalyst additionally keep the legacy
//   16-byte runtime absolute-jump install for unpatched app copies -- mirroring
//   the Android native_hook(kGameAppPendingEventSetterOffset,
//   kGameAppPendingEventSetterPrologue, &game_app_pending_event_setter_hook,
//   ...) at cr_replay_probe.cpp:9199-9201.
//
// PROLOGUE REPLAY
//   The overwritten 16 bytes are exactly the function's first four instructions
//   (all SP-relative, no PC-relative literals), so they can be replayed verbatim
//   from this stub:
//       sub sp, sp, #0xd0
//       stp x24, x23, [sp, #0x90]
//       stp x22, x21, [sp, #0xa0]
//       stp x20, x19, [sp, #0xb0]
//   Continuation = base+0x182a4 (the 5th instruction, stp x29,x30,[sp,#0xc0]).
//
// DECISION
//   `_crprobe_modal_suppress_should_block(app,event,arg)` decides.  It returns 1
//   for event 2||3 while the offline session is armed (do NOT run the original:
//   the enqueue never happens), else 0 (replay the prologue and continue into the
//   stock setter).  1:1 with game_app_pending_event_setter_hook
//   (cr_replay_probe.cpp:8077-8096).
//
// The stub is entered via `br` (not `bl`), so it inherits the setter's own lr and
// must `ret` with it for the blocked case.

.text
.p2align 2

.globl _crprobe_game_app_pending_event_setter_stub
.private_extern _crprobe_game_app_pending_event_setter_stub
_crprobe_game_app_pending_event_setter_stub:
    // Save our frame + the six argument registers the setter uses (x0..x5).
    stp x29, x30, [sp, #-0x40]!
    stp x0, x1, [sp, #0x10]
    stp x2, x3, [sp, #0x20]
    stp x4, x5, [sp, #0x30]
    bl  _crprobe_modal_suppress_should_block   // (x0=app, x1=event, x2=arg) -> w0
    mov w9, w0
    ldp x0, x1, [sp, #0x10]
    ldp x2, x3, [sp, #0x20]
    ldp x4, x5, [sp, #0x30]
    cbnz w9, 1f
    // Not blocked: replay the original prologue and continue in the stock setter.
    ldp x29, x30, [sp], #0x40
    sub sp, sp, #0xd0
    stp x24, x23, [sp, #0x90]
    stp x22, x21, [sp, #0xa0]
    stp x20, x19, [sp, #0xb0]
    adrp x9, _crprobe_modal_suppress_continuation@PAGE
    add  x9, x9, _crprobe_modal_suppress_continuation@PAGEOFF
    ldr  x9, [x9]
    br   x9
1:
    // Blocked: restore the caller's frame/lr and return to the setter's caller.
    ldp x29, x30, [sp], #0x40
    ret
