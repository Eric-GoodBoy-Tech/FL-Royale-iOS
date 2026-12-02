// probe_call_arm64.S — the two direct-call shapes the bridge exposes.
//
// Nothing here is used unless a method's required anchors are ALL present in
// the evidence table, and today they are not (see probe_offsets_generated.h),
// so no engine address is ever called in this wave. The self-test path calls
// _crprobe_selftest_x8 only, which lives in this file.
//
// Symbols stay private_extern: they are internal helpers, not dylib API.

.text
.p2align 2

// uint64_t crprobe_call_x8(uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2)
//   x0=fn x1=a0 x2=a1 x3=a2  ->  returns the callee's hidden result register x8
//
// x30 MUST be saved before blr: blr overwrites it with the return address
// inside this helper, and without the save this helper's own `ret` would jump

.globl _crprobe_call_x8
.private_extern _crprobe_call_x8
_crprobe_call_x8:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov x16, x0
    mov x0, x1
    mov x1, x2
    mov x2, x3
    blr x16
    mov x0, x8
    ldp x29, x30, [sp], #16
    ret

// uint64_t crprobe_selftest_x8(uint64_t a, uint64_t b)
//   returns nothing useful in x0 and a+b+1 in x8, so the bridge can prove it
//   really reads the hidden return register. Leaf function: no frame needed.
.globl _crprobe_selftest_x8
.private_extern _crprobe_selftest_x8
_crprobe_selftest_x8:
    add x8, x0, x1
    add x8, x8, #1
    mov x0, #0
    ret

// uint64_t crprobe_call5(uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4)
//   x0=fn x1..x5=a0..a4  ->  returns the callee's x0
// Used by the task-52 self-match sequence (ctor takes 5 arguments). x30 is saved
// for the same reason as in _crprobe_call_x8.
.globl _crprobe_call5
.private_extern _crprobe_call5
_crprobe_call5:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov x16, x0
    mov x0, x1
    mov x1, x2
    mov x2, x3
    mov x3, x4
    mov x4, x5
    blr x16
    ldp x29, x30, [sp], #16
    ret

// uint64_t crprobe_call_x8_arg(uint64_t fn, uint64_t a0, uint64_t a1, uint64_t x8_arg)
//   x0=fn x1=a0 x2=a1 x3=x8_arg  ->  sets x8 before the call, returns the callee's x8
// G1 deploy inject: LogicCommandParse takes its output slot in x8 (hidden return),
// exactly like the Android probe's cr_call_logic_command_parse (native_call_arm64.S);
// _crprobe_call_x8 cannot express that because it never writes x8 before blr.
.globl _crprobe_call_x8_arg
.private_extern _crprobe_call_x8_arg
_crprobe_call_x8_arg:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov x16, x0
    mov x0, x1
    mov x1, x2
    mov x8, x3
    blr x16
    mov x0, x8
    ldp x29, x30, [sp], #16
    ret

// uint64_t crprobe_call9(uint64_t fn, uint64_t a0..a7, uint64_t s8)
//   Nine integer arguments: a0..a7 land in x0..x7 and s8 is pushed as the
//   callee's first stack argument (the 9th AAPCS64 integer slot). Needed for
//   the 門0 variant-F Setup(g,&home,&profile,0,1,0,0,0, stack#9=0) call
//   (RECIPE §3(7a)); crprobe_call5 cannot express it. x30 is saved because
//   blr overwrites it.
//
//   C-level prototype: fn + 9 args = 10 params; x0=fn x1=a0 .. x7=a6,
//   caller-stack[0]=a7, caller-stack[8]=s8. Outgoing stack arg = s8 only.
.globl _crprobe_call9
.private_extern _crprobe_call9
_crprobe_call9:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    ldr x9, [x29, #16]        // a7  (param 9)
    ldr x10, [x29, #24]       // s8  (param 10)
    mov x16, x0               // fn
    mov x0, x1
    mov x1, x2
    mov x2, x3
    mov x3, x4
    mov x4, x5
    mov x5, x6
    mov x6, x7
    mov x7, x9                // x7 = a7
    str x10, [sp, #-16]!      // outgoing stack arg = s8
    blr x16
    add sp, sp, #16
    ldp x29, x30, [sp], #16
    ret

// uint64_t crprobe_call_x8_arg3(uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t x8_arg)
//   x0=fn x1=a0 x2=a1 x3=a2 x4=x8_arg  ->  sets x0..x2 and x8 before blr; returns the callee's x8

// (battle_deck_slot, player, alternate) in x0/x1/w2 and writes its 0x14-byte
// NativeCardSelection result through x8 -- exactly the Android
// cr_call_card_selection_build shape (native_call_arm64.S).
.globl _crprobe_call_x8_arg3
.private_extern _crprobe_call_x8_arg3
_crprobe_call_x8_arg3:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov x16, x0
    mov x0, x1
    mov x1, x2
    mov x2, x3
    mov x8, x4
    blr x16
    mov x0, x8
    ldp x29, x30, [sp], #16
    ret

// uint64_t crprobe_call_clock(uint64_t fn, uint64_t a0, uint32_t dt_bits)
//   x0=fn x1=a0 x2=dt(float bits) -> fmov s0, w2 ; blr x16 ; returns x0.
// The stock ReplayBattleController::clock entry takes (void *controller, float
// dt); the float lives in s0, which crprobe_call5 cannot set.  crprobe_call_clock
// exists so the byte-neutral controller-clock drive can pass 1/20 s.
.globl _crprobe_call_clock
.private_extern _crprobe_call_clock
_crprobe_call_clock:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    mov x16, x0
    mov x0, x1
    fmov s0, w2
    blr x16
    ldp x29, x30, [sp], #16
    ret
