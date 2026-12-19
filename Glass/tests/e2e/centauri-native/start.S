/* SPDX-License-Identifier: MIT */
/* Bare-metal entry for the native-connect replay (QEMU virt, EL1). Same MMU
 * map as tests/e2e/centauri-scan/start.S, plus an exception vector that turns
 * any fault into a FAIL line instead of a hang, and stack helpers used by the
 * key-residue scans. */
.text
.global CenNativeReplayEntry
CenNativeReplayEntry:
    mov x0, #0x48000000
    mov sp, x0
    mov x0, #(3 << 20)
    msr cpacr_el1, x0
    isb
    adr x0, ReplayVectors
    msr vbar_el1, x0
    // The installed WDK library uses unaligned loads. Map RAM as Normal
    // memory; MMU-off Device attributes would fault despite valid buffers.
    adr x0, ReplayL1
    msr ttbr0_el1, x0
    mov x0, #0xff00
    msr mair_el1, x0
    mov x0, #0x3519
    movk x0, #0x80, lsl #16
    msr tcr_el1, x0
    dsb sy
    tlbi vmalle1
    dsb sy
    isb
    mrs x0, sctlr_el1
    orr x0, x0, #1
    msr sctlr_el1, x0
    isb
    bl CenNativeReplayMain
1:  b 1b
.global ReplaySemihost
ReplaySemihost:
    hlt #0xf000
    ret
/* Zero x0 bytes of the dead stack below the caller's stack pointer. */
.global ReplayStackWipe
ReplayStackWipe:
    mov x1, sp
    sub x2, x1, x0
1:  cmp x2, x1
    b.hs 2f
    str xzr, [x2], #8
    b 1b
2:  ret
.global ReplayStackPointer
ReplayStackPointer:
    mov x0, sp
    ret
/* Call x0(x1) 16 KiB below the caller's frame so the callee's dead frames are
 * not overwritten by the caller's later scan helpers. */
.global ReplayCallDeep
ReplayCallDeep:
    stp x29, x30, [sp, #-16]!
    mov x29, sp
    sub sp, sp, #0x4000
    mov x2, x0
    mov x0, x1
    blr x2
    mov sp, x29
    ldp x29, x30, [sp], #16
    ret
/* The fixture is /GS-. The installed parser's check helper uses x0. No
 * production binary links these test-only fail-fast/success shims. */
.global __security_check_cookie
__security_check_cookie:
    ret
.global __chkstk
__chkstk:
    ret
.global __GSHandlerCheck
 .global __report_gsfailure
__GSHandlerCheck:
__report_gsfailure:
    b ReplayUnexpectedRuntime
ReplayVectorCommon:
    mrs x1, esr_el1
    mrs x2, elr_el1
    mrs x3, far_el1
    mov x4, x30
    mov x5, #0x47000000
    mov sp, x5
    bl ReplayException
2:  b 2b
.balign 2048
ReplayVectors:
.irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15
    .balign 128
    mov x0, #\n
    b ReplayVectorCommon
.endr
.section .data
.balign 4096
ReplayL1:
    .quad 0x401
    .quad 0x40000705
    .space 4080
