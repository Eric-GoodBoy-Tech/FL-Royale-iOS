// Apple arm64 adaptation of FL-Royale native_call_arm64.S:71-84.
// x0..x6 remain unchanged; recover caller x19, FP, LR and SP.
// The iOS-only SP context is the eleventh argument (stack slot 16).
// Tail entry dispatch retains the original caller LR before we call C++.
.text
.p2align 2
.globl _cr_ios_combat_heal_entry
.private_extern _cr_ios_combat_heal_entry
_cr_ios_combat_heal_entry:
    mov x9, x29
    mov x10, x30
    mov x11, sp
    sub sp, sp, #48
    str x9, [sp, #0]
    str x10, [sp, #8]
    str x11, [sp, #16]
    stp x29, x30, [sp, #32]
    mov x7, x19
    bl _cr_ios_combat_heal_bridge
    ldp x29, x30, [sp, #32]
    add sp, sp, #48
    ret

#include "action_mode1_entry_arm64.S"
