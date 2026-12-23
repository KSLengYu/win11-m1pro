; @file
;   Aurora CSM - 16-bit Legacy PC/AT BIOS ROM (0xFE000..0xFFFFF, CS = 0xF000).
;
;   Provides real-mode interrupt vectors, timer/IRQ handlers, IBM PC/AT system
;   configuration table, reset vector at 0xF000:FFF0, and clean hypercall stubs
;   to CsmBiosHypercall() via port 0x00E9 (non-ASCII service IDs 0x80..0x8F).
;
;   Assembled with: /opt/homebrew/bin/nasm -f bin csm_bios.asm -o csm_bios.bin
;
;   Copyright (c) 2026 Aurora Silicon
;   SPDX-License-Identifier: BSD-2-Clause-Patent

BITS 16
ORG 0xE000

; ---------------------------------------------------------------------------
; BIOS Hypercall Service IDs (written to port 0x00E9; >= 0x80 avoids ASCII)
; ---------------------------------------------------------------------------
BIOS_SVC_INT09          equ 0x81
BIOS_SVC_INT11          equ 0x82
BIOS_SVC_INT12          equ 0x83
BIOS_SVC_INT13          equ 0x84
BIOS_SVC_INT14          equ 0x85
BIOS_SVC_INT15          equ 0x86
BIOS_SVC_INT16          equ 0x87
BIOS_SVC_INT16_WAIT     equ 0x88
BIOS_SVC_INT18          equ 0x89
BIOS_SVC_INT19          equ 0x8A
BIOS_SVC_INT1A          equ 0x8B
BIOS_SVC_POST           equ 0x8C

; Macro for standard BIOS service stub:
;   Stack at OUT 0xE9, AL:
;     [SS:SP + 0] = Caller's AX (low 16 bits of RAX)
;     [SS:SP + 2] = Return IP
;     [SS:SP + 4] = Return CS
;     [SS:SP + 6] = Return FLAGS
%macro BIOS_STUB 2
%1:
    push ax
    mov al, %2
    out 0xE9, al
    pop ax
    iret
%endmacro

; ---------------------------------------------------------------------------
; 0xF000:E000 - BIOS Banner & POST Entry
; ---------------------------------------------------------------------------
bios_rom_start:
    db "Aurora CSM Legacy BIOS v1.0", 0

align 16
post_entry:
    cli
    cld
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00

    ; Notify host BIOS POST helper (initializes IVT/BDA if reset from vector)
    push ax
    mov al, BIOS_SVC_POST
    out 0xE9, al
    pop ax

    ; Call VGA Option ROM initialization at 0xC000:0003 if present (0x55 0xAA)
    mov ax, 0xC000
    mov ds, ax
    cmp word [0x0000], 0xAA55
    jne .no_vgarom
    call 0xC000:0x0003
.no_vgarom:
    xor ax, ax
    mov ds, ax
    mov es, ax
    sti
    int 0x19
.halt_forever:
    cli
    hlt
    jmp .halt_forever

; ---------------------------------------------------------------------------
; Hardware IRQ Handlers
; ---------------------------------------------------------------------------
; INT 08h (IRQ0): PIT Timer Tick (18.2 Hz)
int08_entry:
    push ax
    push ds
    mov ax, 0x0040
    mov ds, ax
    inc word [0x006C]                   ; BDA tick counter low word
    jnz .tick_no_carry
    inc word [0x006E]                   ; BDA tick counter high word
.tick_no_carry:
    ; Check 24-hour rollover (0x001800B0 ticks)
    cmp word [0x006E], 0x0018
    jne .tick_eoi
    cmp word [0x006C], 0x00B0
    jne .tick_eoi
    mov word [0x006C], 0
    mov word [0x006E], 0
    mov byte [0x0070], 1                ; Midnight overflow flag
.tick_eoi:
    mov al, 0x20                        ; Master PIC EOI
    out 0x20, al
    pop ds
    pop ax
    int 0x1C                            ; User timer tick hook
    iret

; INT 09h (IRQ1): PS/2 Keyboard Handler
BIOS_STUB int09_entry, BIOS_SVC_INT09

; Default Master PIC IRQ handler (IRQ2..IRQ7)
irq_master_eoi:
    push ax
    mov al, 0x20
    out 0x20, al
    pop ax
    iret

; INT 70h (IRQ8): RTC Handler (reads CMOS reg C + Slave/Master EOI)
int70_entry:
    push ax
    mov al, 0x0C
    out 0x70, al
    in al, 0x71
    mov al, 0x20
    out 0xA0, al
    out 0x20, al
    pop ax
    iret

; Default Slave PIC IRQ handler (IRQ9..IRQ15)
irq_slave_eoi:
    push ax
    mov al, 0x20
    out 0xA0, al
    out 0x20, al
    pop ax
    iret

; ---------------------------------------------------------------------------
; BIOS Software Interrupt Service Stubs
; ---------------------------------------------------------------------------
BIOS_STUB int11_entry, BIOS_SVC_INT11
BIOS_STUB int12_entry, BIOS_SVC_INT12
BIOS_STUB int13_entry, BIOS_SVC_INT13
BIOS_STUB int14_entry, BIOS_SVC_INT14
BIOS_STUB int15_entry, BIOS_SVC_INT15

; INT 16h: Keyboard Services (HLT-based wait for AH=00h/10h, direct for others)
int16_entry:
    cmp ah, 0x00
    je .kbd_wait
    cmp ah, 0x10
    je .kbd_wait
    push ax
    mov al, BIOS_SVC_INT16
    out 0xE9, al
    pop ax
    iret
.kbd_wait:
    push ax
.kbd_wait_loop:
    mov al, BIOS_SVC_INT16_WAIT
    out 0xE9, al
    jnc .kbd_wait_done
    sti
    hlt
    jmp .kbd_wait_loop
.kbd_wait_done:
    pop ax
    iret

BIOS_STUB int18_entry, BIOS_SVC_INT18
BIOS_STUB int19_entry, BIOS_SVC_INT19
BIOS_STUB int1a_entry, BIOS_SVC_INT1A

; INT 1Ch: User Timer Tick default no-op
int1c_entry:
    iret

; ---------------------------------------------------------------------------
; IBM PC/AT Fixed Compatibility Addresses
; ---------------------------------------------------------------------------
    times (0x06F5 - ($ - $$)) db 0x90

; 0xF000:E6F5 - System Configuration Table (returned by INT 15h AH=C0h)
sys_config_table:
    dw 0x0008                           ; Length (8 bytes)
    db 0xFC                             ; Model: PC/AT
    db 0x01                             ; Submodel
    db 0x00                             ; BIOS revision
    db 0x74                             ; Features: 2nd PIC, RTC, INT15/4F, EBDA
    db 0x00
    db 0x00
    db 0x00
    db 0x00

; 0xF000:FF53 - Standard Dummy IRET
    times (0x1F53 - ($ - $$)) db 0x00
int_dummy_iret:
    iret

; 0xF000:FFF0 - CPU Reset Vector
    times (0x1FF0 - ($ - $$)) db 0x00
reset_vector:
    jmp 0xF000:post_entry               ; 5 bytes (0xFFF0..0xFFF4)

; 0xF000:FFF5 - BIOS Release Date (8 bytes)
    db "12/08/26"                       ; 0xFFF5..0xFFFC
    db 0x00                             ; 0xFFFD
    db 0xFC                             ; 0xFFFE: System Model ID (PC/AT)
    db 0x6F                             ; 0xFFFF: Checksum byte
