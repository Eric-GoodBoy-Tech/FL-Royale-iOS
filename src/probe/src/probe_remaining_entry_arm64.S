
// remaining_runtime_arm64.S:7-55 (Apple ARM64).
//
// The build-time leaf (patch_remaining_carrier.py) branches here through the
// granted writable slot with the caller's LR and argument registers untouched.
// These shims add only what a C bridge cannot read: the caller LR (x30) and,
// for the resource producers, the preserved x19 source. The spawn helper
// preserves the complete integer/SIMD argument ABI, calls its bridge and then
// tail-branches the original helper, exactly like the Android entry.
.text
.p2align 2

.globl _remaining_resource_whole_carrier
_remaining_resource_whole_carrier:
    mov x3, x30
    mov x4, x19
    adrp x16, _g_remaining_resource_whole_bridge@PAGE
    ldr x16, [x16, _g_remaining_resource_whole_bridge@PAGEOFF]
    br x16

.globl _remaining_resource_fixed_carrier
_remaining_resource_fixed_carrier:
    mov x3, x30
    mov x4, x19
    adrp x16, _g_remaining_resource_fixed_bridge@PAGE
    ldr x16, [x16, _g_remaining_resource_fixed_bridge@PAGEOFF]
    br x16

.globl _remaining_spawn_helper_carrier
_remaining_spawn_helper_carrier:
    sub sp, sp, #0xd0
    stp x0, x1, [sp, #0x00]
    stp x2, x3, [sp, #0x10]
    stp x4, x5, [sp, #0x20]
    stp x6, x7, [sp, #0x30]
    stp x8, x30, [sp, #0x40]
    stp q0, q1, [sp, #0x50]
    stp q2, q3, [sp, #0x70]
    stp q4, q5, [sp, #0x90]
    stp q6, q7, [sp, #0xb0]
    mov x3, x30
    adrp x16, _g_remaining_spawn_helper_bridge@PAGE
    ldr x16, [x16, _g_remaining_spawn_helper_bridge@PAGEOFF]
    blr x16
    ldp q6, q7, [sp, #0xb0]
    ldp q4, q5, [sp, #0x90]
    ldp q2, q3, [sp, #0x70]
    ldp q0, q1, [sp, #0x50]
    ldp x8, x30, [sp, #0x40]
    ldp x6, x7, [sp, #0x30]
    ldp x4, x5, [sp, #0x20]
    ldp x2, x3, [sp, #0x10]
    ldp x0, x1, [sp, #0x00]
    add sp, sp, #0xd0
    adrp x16, _g_remaining_spawn_helper_original@PAGE
    ldr x16, [x16, _g_remaining_spawn_helper_original@PAGEOFF]
    br x16
