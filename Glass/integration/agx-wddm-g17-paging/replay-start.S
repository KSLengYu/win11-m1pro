/* SPDX-License-Identifier: MIT */
/* Bare EL1 entry for the paging replay: stack, FP/SIMD on (the production
 * driver is built without -mgeneral-regs-only), x18 at a zeroed fake KPCR,
 * and an exception vector that reports and exits instead of hanging. */
.text
.p2align 2
.globl AgxwReplayEntry
AgxwReplayEntry:
    mov x0, #0x48000000
    mov sp, x0
    mov x0, #(3 << 20)
    msr cpacr_el1, x0
    isb
    adrp x0, AgxwReplayVectors
    add x0, x0, :lo12:AgxwReplayVectors
    msr vbar_el1, x0
    isb
    adrp x18, AgxwReplayKpcr
    add x18, x18, :lo12:AgxwReplayKpcr
    bl AgxwReplayMain
1:  b 1b

.macro vec n
.p2align 7
    mov x0, #\n
    mrs x1, esr_el1
    mrs x2, far_el1
    mrs x3, elr_el1
    mov x4, x30
    b AgxwReplayException
.endm

.p2align 11
.globl AgxwReplayVectors
AgxwReplayVectors:
    vec 0
    vec 1
    vec 2
    vec 3
    vec 4
    vec 5
    vec 6
    vec 7
    vec 8
    vec 9
    vec 10
    vec 11
    vec 12
    vec 13
    vec 14
    vec 15

.bss
.p2align 12
.globl AgxwReplayKpcr
AgxwReplayKpcr:
    .space 0x4000
