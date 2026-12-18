; @file
;   Aurora CSM - 16-bit Legacy VGA / VBE 3.0 Option ROM (0xC0000).
;
;   100% standard 16-bit x86 + Bochs VBE Dispi (0x01CE/0x01CF) + standard VGA
;   ports (0x03C0-0x03DF). Contains ZERO custom hypercall ports so Windows 7
;   vgapnp.sys / hal.dll x86BiosCall (XmEmulateStream) executes INT 10h safely.
;
;   Assembled with: /opt/homebrew/bin/nasm -f bin csm_vgabios.asm -o csm_vgabios.bin
;
;   Copyright (c) 2026 Aurora Silicon
;   SPDX-License-Identifier: BSD-2-Clause-Patent

BITS 16
ORG 0x0000

; ---------------------------------------------------------------------------
; Constants
; ---------------------------------------------------------------------------
BGA_INDEX_PORT      equ 0x01CE
BGA_DATA_PORT       equ 0x01CF
BGA_REG_ID          equ 0
BGA_REG_XRES        equ 1
BGA_REG_YRES        equ 2
BGA_REG_BPP         equ 3
BGA_REG_ENABLE      equ 4
BGA_REG_BANK        equ 5
BGA_REG_VIRT_W      equ 6
BGA_REG_VIRT_H      equ 7
BGA_REG_XOFF        equ 8
BGA_REG_YOFF        equ 9

BGA_ENABLE_ON       equ 0x0001
BGA_ENABLE_LFB      equ 0x0040
BGA_ENABLE_NOCLEAR  equ 0x0080

LFB_PHYS_LO         equ 0x0000
LFB_PHYS_HI         equ 0xE000          ; 0xE0000000 = CSM_GPA_LFB_BASE

; BDA offsets (DS = 0x0040)
BDA_MODE            equ 0x49
BDA_COLS            equ 0x4A
BDA_PAGE_SIZE       equ 0x4C
BDA_PAGE_OFF        equ 0x4E
BDA_CURSOR_POS      equ 0x50            ; 8 words (page 0..7)
BDA_CURSOR_SHAPE    equ 0x60
BDA_ACTIVE_PAGE     equ 0x62
BDA_CRTC_PORT       equ 0x63
BDA_ROWS_MINUS1     equ 0x84
BDA_CHAR_HEIGHT     equ 0x85
BDA_VIDEO_CTL       equ 0x87
BDA_VIDEO_SW        equ 0x88
BDA_MODESET_CTL     equ 0x89
BDA_DCC_IDX         equ 0x8A
BDA_VBE_MODE        equ 0xF0            ; Intra-app area word: current VBE mode
BDA_VBE_DAC         equ 0xF2            ; Intra-app area byte: DAC width (6/8)

; Saved register offsets relative to BP in int10_entry:
;   push ds; push es; pusha; mov bp, sp
REG_DI              equ 0
REG_SI              equ 2
REG_BP              equ 4
REG_SP              equ 6
REG_BX              equ 8
REG_BL              equ 8
REG_BH              equ 9
REG_DX              equ 10
REG_DL              equ 10
REG_DH              equ 11
REG_CX              equ 12
REG_CL              equ 12
REG_CH              equ 13
REG_AX              equ 14
REG_AL              equ 14
REG_AH              equ 15
REG_ES              equ 16
REG_DS              equ 18
REG_IP              equ 20
REG_CS              equ 22
REG_FLAGS           equ 24

; ---------------------------------------------------------------------------
; PCI Option ROM Header (8 KiB = 16 * 512 bytes)
; ---------------------------------------------------------------------------
rom_start:
    db 0x55, 0xAA                       ; 0x00: Option ROM signature
    db 16                               ; 0x02: Size in 512-byte blocks (8 KiB)
    jmp near vga_rom_init               ; 0x03: POST entry point
    jmp near int10_entry                ; 0x06: Fixed INT 10h entry trampoline

    times (0x18 - ($ - $$)) db 0
    dw pcir_header                      ; 0x18: Offset to PCI Data Structure

    db "Aurora CSM VGA/VBE 3.0 BIOS", 0

align 4
pcir_header:
    db "PCIR"                           ; Signature
    dw 0x1234                           ; Vendor ID (Bochs/QEMU stdvga)
    dw 0x1111                           ; Device ID
    dw 0x0000                           ; Reserved / VPD
    dw 0x0018                           ; PCI Data Structure Length
    db 0x00                             ; PCI Data Structure Revision
    db 0x00, 0x00, 0x03                 ; Class code: VGA compatible controller
    dw 16                               ; Image Length (512-byte blocks)
    dw 0x0100                           ; Revision Level
    db 0x00                             ; Code Type: x86 PC-AT compatible
    db 0x80                             ; Indicator: last image
    dw 0x0000                           ; Reserved

; ---------------------------------------------------------------------------
; Option ROM Initialization Entry (0xC000:0003)
; ---------------------------------------------------------------------------
vga_rom_init:
    push ax
    push bx
    push cx
    push dx
    push di
    push ds
    push es

    ; Install INT 10h vector at 0000:0040 -> CS:int10_entry
    xor ax, ax
    mov ds, ax
    mov word [0x0040], int10_entry
    mov [0x0042], cs

    ; Initialize BDA video variables (DS = 0x0040)
    mov ax, 0x0040
    mov ds, ax
    mov byte [BDA_MODE], 0x03
    mov word [BDA_COLS], 80
    mov word [BDA_PAGE_SIZE], 0x1000
    mov word [BDA_PAGE_OFF], 0x0000
    mov di, BDA_CURSOR_POS
    mov cx, 8
    push ds
    pop es
    xor ax, ax
    rep stosw
    mov word [BDA_CURSOR_SHAPE], 0x0607
    mov byte [BDA_ACTIVE_PAGE], 0x00
    mov word [BDA_CRTC_PORT], 0x03D4
    mov byte [BDA_ROWS_MINUS1], 24
    mov word [BDA_CHAR_HEIGHT], 16
    mov byte [BDA_VIDEO_CTL], 0x60
    mov byte [BDA_VIDEO_SW], 0x09
    mov byte [BDA_MODESET_CTL], 0x51
    mov byte [BDA_DCC_IDX], 0x0B
    mov word [BDA_VBE_MODE], 0x0003
    mov byte [BDA_VBE_DAC], 6

    ; Disable BGA so VGA starts in standard 80x25 text mode
    mov ax, BGA_REG_ENABLE
    xor bx, bx
    call bga_write

    ; Load default 16-color VGA DAC palette
    call vga_load_default_palette

    ; Set CRTC cursor to (0, 0) and shape 06..07
    mov dx, 0x03D4
    mov ax, 0x060A
    out dx, ax
    mov ax, 0x070B
    out dx, ax
    mov ax, 0x000C
    out dx, ax
    mov ax, 0x000D
    out dx, ax
    mov ax, 0x000E
    out dx, ax
    mov ax, 0x000F
    out dx, ax

    ; Clear text screen 0xB800:0000
    mov ax, 0xB800
    mov es, ax
    xor di, di
    mov cx, 2000
    mov ax, 0x0720
    rep stosw

    pop es
    pop ds
    pop di
    pop dx
    pop cx
    pop bx
    pop ax
    retf

; ---------------------------------------------------------------------------
; Helper: Write Bochs BGA register (AX = index, BX = value)
; ---------------------------------------------------------------------------
bga_write:
    push dx
    mov dx, BGA_INDEX_PORT
    out dx, ax
    mov dx, BGA_DATA_PORT
    xchg ax, bx
    out dx, ax
    xchg ax, bx
    pop dx
    ret

; Helper: Read Bochs BGA register (AX = index) -> AX = value
bga_read:
    push dx
    mov dx, BGA_INDEX_PORT
    out dx, ax
    mov dx, BGA_DATA_PORT
    in ax, dx
    pop dx
    ret

; Helper: Load standard 16-color CGA/EGA/VGA DAC palette
vga_load_default_palette:
    push ax
    push cx
    push dx
    push si
    mov dx, 0x03C8
    xor al, al
    out dx, al
    mov dx, 0x03C9
    mov si, default_dac_16
    mov cx, 48
.dac_loop:
    cs lodsb
    out dx, al
    loop .dac_loop
    pop si
    pop dx
    pop cx
    pop ax
    ret

; Helper: Update hardware CRTC cursor position from BDA active page
; Assumes DS = 0x0040
vga_sync_hw_cursor:
    push ax
    push bx
    push dx
    mov bl, [BDA_ACTIVE_PAGE]
    and bx, 0x0007
    shl bx, 1
    mov dx, [BDA_CURSOR_POS + bx]       ; DH = row, DL = col
    push dx
    mov al, dh
    xor ah, ah
    mul word [BDA_COLS]                 ; AX = row * cols (clobbers DX!)
    pop dx
    xor dh, dh
    add ax, dx                          ; AX = linear char offset
    mov bx, ax
    mov dx, [BDA_CRTC_PORT]
    mov al, 0x0E
    mov ah, bh
    out dx, ax
    mov al, 0x0F
    mov ah, bl
    out dx, ax
    pop dx
    pop bx
    pop ax
    ret

; ---------------------------------------------------------------------------
; INT 10h Main Dispatcher
; ---------------------------------------------------------------------------
int10_entry:
    sti
    push ds
    push es
    pusha
    mov bp, sp

    mov ax, 0x0040
    mov ds, ax

    mov ax, [bp + REG_AX]

    cmp ah, 0x4F
    je near vbe_dispatch

    cmp ah, 0x00
    je near fn_00_set_mode
    cmp ah, 0x01
    je near fn_01_set_cursor_shape
    cmp ah, 0x02
    je near fn_02_set_cursor_pos
    cmp ah, 0x03
    je near fn_03_get_cursor_pos
    cmp ah, 0x05
    je near fn_05_set_active_page
    cmp ah, 0x06
    je near fn_06_scroll_up
    cmp ah, 0x07
    je near fn_07_scroll_down
    cmp ah, 0x08
    je near fn_08_read_char_attr
    cmp ah, 0x09
    je near fn_09_write_char_attr
    cmp ah, 0x0A
    je near fn_0A_write_char_only
    cmp ah, 0x0B
    je near int10_done
    cmp ah, 0x0C
    je near fn_0C_write_pixel
    cmp ah, 0x0D
    je near fn_0D_read_pixel
    cmp ah, 0x0E
    je near fn_0E_teletype
    cmp ah, 0x0F
    je near fn_0F_get_mode
    cmp ah, 0x10
    je near fn_10_palette
    cmp ah, 0x11
    je near fn_11_font
    cmp ah, 0x12
    je near fn_12_alt_select
    cmp ah, 0x13
    je near fn_13_write_string
    cmp ah, 0x1A
    je near fn_1A_dcc
    cmp ah, 0x1B
    je near fn_1B_func_info

int10_done:
    popa
    pop es
    pop ds
    iret

; ---------------------------------------------------------------------------
; AH = 00h: Set Video Mode
; ---------------------------------------------------------------------------
fn_00_set_mode:
    mov bl, al                          ; Save original AL (bit 7 = noclear)
    and al, 0x7F
    call set_vga_mode_internal
    mov byte [bp + REG_AL], 0x30
    cmp al, 0x07
    jbe int10_done
    mov byte [bp + REG_AL], 0x20
    jmp int10_done

; Internal helper: AL = mode (0..0x7F), BL bit 7 = noclear, DS = 0x0040
set_vga_mode_internal:
    push ax
    push bx
    push cx
    push dx
    push di
    push es

    ; Always disable Bochs BGA when switching to legacy VGA mode
    push ax
    push bx
    mov ax, BGA_REG_ENABLE
    xor bx, bx
    call bga_write
    pop bx
    pop ax

    mov [BDA_MODE], al
    xor ah, ah
    mov [BDA_VBE_MODE], ax
    mov byte [BDA_ACTIVE_PAGE], 0
    mov word [BDA_PAGE_OFF], 0
    mov word [BDA_CRTC_PORT], 0x03D4

    ; Zero all 8 page cursor positions
    push ds
    pop es
    mov di, BDA_CURSOR_POS
    mov cx, 8
    push ax
    xor ax, ax
    rep stosw
    pop ax

    cmp al, 0x12
    je .mode_12
    cmp al, 0x13
    je .mode_13
    cmp al, 0x01
    jbe .mode_40x25

    ; Default: 80x25 color text mode (mode 02h, 03h, 07h)
    mov word [BDA_COLS], 80
    mov word [BDA_PAGE_SIZE], 0x1000
    mov byte [BDA_ROWS_MINUS1], 24
    mov word [BDA_CHAR_HEIGHT], 16
    ; Program VGA Graphics Controller misc reg 6 = 0x0E (text B8000)
    mov dx, 0x03CE
    mov ax, 0x0E06
    out dx, ax
    test bl, 0x80
    jnz .mode_sync_cursor
    mov ax, 0xB800
    mov es, ax
    xor di, di
    mov cx, 2000
    mov ax, 0x0720
    rep stosw
    jmp .mode_sync_cursor

.mode_40x25:
    mov word [BDA_COLS], 40
    mov word [BDA_PAGE_SIZE], 0x0800
    mov byte [BDA_ROWS_MINUS1], 24
    mov word [BDA_CHAR_HEIGHT], 16
    mov dx, 0x03CE
    mov ax, 0x0E06
    out dx, ax
    test bl, 0x80
    jnz .mode_sync_cursor
    mov ax, 0xB800
    mov es, ax
    xor di, di
    mov cx, 1000
    mov ax, 0x0720
    rep stosw
    jmp .mode_sync_cursor

.mode_12:
    ; 640x480x16 planar graphics
    mov word [BDA_COLS], 80
    mov word [BDA_PAGE_SIZE], 0x9600
    mov byte [BDA_ROWS_MINUS1], 29
    mov word [BDA_CHAR_HEIGHT], 16
    mov dx, 0x03C4
    mov ax, 0x0F02                      ; Sequencer Map Mask = all 4 planes
    out dx, ax
    mov dx, 0x03CE
    mov ax, 0x0000                      ; Set/Reset = 0
    out dx, ax
    mov ax, 0x0001                      ; Enable Set/Reset = 0
    out dx, ax
    mov ax, 0x0003                      ; Data Rotate = 0
    out dx, ax
    mov ax, 0x0005                      ; Mode = 0 (planar write mode 0)
    out dx, ax
    mov ax, 0x0506                      ; Misc = A0000 graphics
    out dx, ax
    mov ax, 0xFF08                      ; Bit Mask = 0xFF
    out dx, ax
    call vga_load_default_palette
    test bl, 0x80
    jnz .mode_sync_cursor
    mov ax, 0xA000
    mov es, ax
    xor di, di
    mov cx, 0x4B00
    xor ax, ax
    rep stosw
    jmp .mode_sync_cursor

.mode_13:
    ; 320x200x256 linear A0000 graphics
    mov word [BDA_COLS], 40
    mov word [BDA_PAGE_SIZE], 0xFA00
    mov byte [BDA_ROWS_MINUS1], 24
    mov word [BDA_CHAR_HEIGHT], 8
    mov dx, 0x03CE
    mov ax, 0x0506                      ; A0000 graphics
    out dx, ax
    mov ax, 0x4005                      ; 256-color mode
    out dx, ax
    call vga_load_default_palette
    test bl, 0x80
    jnz .mode_sync_cursor
    mov ax, 0xA000
    mov es, ax
    xor di, di
    mov cx, 32000
    xor ax, ax
    rep stosw

.mode_sync_cursor:
    call vga_sync_hw_cursor
    pop es
    pop di
    pop dx
    pop cx
    pop bx
    pop ax
    ret

; ---------------------------------------------------------------------------
; AH = 01h: Set Cursor Shape (CX = shape)
; ---------------------------------------------------------------------------
fn_01_set_cursor_shape:
    mov cx, [bp + REG_CX]
    mov [BDA_CURSOR_SHAPE], cx
    mov dx, [BDA_CRTC_PORT]
    mov al, 0x0A
    mov ah, ch
    out dx, ax
    mov al, 0x0B
    mov ah, cl
    out dx, ax
    jmp int10_done

; ---------------------------------------------------------------------------
; AH = 02h: Set Cursor Position (BH = page, DH = row, DL = col)
; ---------------------------------------------------------------------------
fn_02_set_cursor_pos:
    mov bl, [bp + REG_BH]
    and bx, 0x0007
    shl bx, 1
    mov dx, [bp + REG_DX]
    mov [BDA_CURSOR_POS + bx], dx
    mov al, [bp + REG_BH]
    cmp al, [BDA_ACTIVE_PAGE]
    jne int10_done
    call vga_sync_hw_cursor
    jmp int10_done

; ---------------------------------------------------------------------------
; AH = 03h: Get Cursor Position & Shape (BH = page)
; ---------------------------------------------------------------------------
fn_03_get_cursor_pos:
    mov bl, [bp + REG_BH]
    and bx, 0x0007
    shl bx, 1
    mov dx, [BDA_CURSOR_POS + bx]
    mov [bp + REG_DX], dx
    mov cx, [BDA_CURSOR_SHAPE]
    mov [bp + REG_CX], cx
    mov word [bp + REG_AX], 0
    jmp int10_done

; ---------------------------------------------------------------------------
; AH = 05h: Set Active Display Page (AL = page)
; ---------------------------------------------------------------------------
fn_05_set_active_page:
    mov al, [bp + REG_AL]
    and al, 0x07
    mov [BDA_ACTIVE_PAGE], al
    xor ah, ah
    mul word [BDA_PAGE_SIZE]
    mov [BDA_PAGE_OFF], ax
    shr ax, 1                           ; CRTC start address in characters
    mov bx, ax
    mov dx, [BDA_CRTC_PORT]
    mov al, 0x0C
    mov ah, bh
    out dx, ax
    mov al, 0x0D
    mov ah, bl
    out dx, ax
    call vga_sync_hw_cursor
    jmp int10_done

; ---------------------------------------------------------------------------
; AH = 06h (Scroll Up) / AH = 07h (Scroll Down)
; AL = lines (0 = clear), BH = attr, CH,CL = top-left, DH,DL = bottom-right
; ---------------------------------------------------------------------------
fn_06_scroll_up:
fn_07_scroll_down:
    mov cx, [bp + REG_CX]               ; CH=r0, CL=c0
    mov dx, [bp + REG_DX]               ; DH=r1, DL=c1
    ; Clamp r1 and c1 to screen bounds
    mov al, [BDA_ROWS_MINUS1]
    cmp dh, al
    jbe .s_r1
    mov dh, al
.s_r1:
    mov al, [BDA_COLS]
    dec al
    cmp dl, al
    jbe .s_c1
    mov dl, al
.s_c1:
    cmp ch, dh
    ja near int10_done
    cmp cl, dl
    ja near int10_done
    mov al, [bp + REG_AL]               ; lines
    mov ah, dh
    sub ah, ch
    inc ah                              ; win_h
    cmp al, 0
    je .s_all
    cmp al, ah
    jb .s_go
.s_all:
    mov al, ah
.s_go:
    ; Determine direction from original AH (06=up, 07=down)
    cmp byte [bp + REG_AH], 0x07
    je near .s_down

    ; --- Clean Scroll Up ---
    ; r = r0 .. r1: if (r + lines <= r1) copy row (r+lines) -> r; else blank row r
    mov bl, ch                          ; bl = current row r
.su_row:
    cmp bl, dh
    ja near int10_done
    mov bh, bl
    add bh, al                          ; bh = src row = r + lines
    cmp bh, dh
    ja .su_blank
    ; Copy row bh -> row bl from col cl..dl
    push ax
    push bx
    push cx
    push dx
    mov al, bh
    call calc_vram_off                  ; DI = src offset (using col CL)
    mov si, di
    mov al, bl
    call calc_vram_off                  ; DI = dst offset (using col CL)
    xor ch, ch
    mov cl, dl
    sub cl, [bp + REG_CL]
    inc cx                              ; CX = win_w
    push ds
    mov ax, 0xB800
    mov ds, ax
    mov es, ax
    cld
    rep movsw
    pop ds
    pop dx
    pop cx
    pop bx
    pop ax
    inc bl
    jmp .su_row

.su_blank:
    push ax
    push bx
    push cx
    push dx
    mov al, bl
    call calc_vram_off                  ; DI = dst offset
    xor ch, ch
    mov cl, dl
    sub cl, [bp + REG_CL]
    inc cx                              ; CX = win_w
    mov ax, 0xB800
    mov es, ax
    mov al, 0x20
    mov ah, [bp + REG_BH]
    cld
    rep stosw
    pop dx
    pop cx
    pop bx
    pop ax
    inc bl
    jmp .su_row

    ; --- Clean Scroll Down ---
    ; r = r1 down to r0: if (r - lines >= r0) copy row (r-lines) -> r; else blank row r
.s_down:
    mov bl, dh                          ; bl = current row r
.sd_row:
    cmp bl, ch
    jb near int10_done
    mov bh, bl
    sub bh, al                          ; bh = src row = r - lines
    jb .sd_blank
    cmp bh, ch
    jb .sd_blank
    ; Copy row bh -> row bl
    push ax
    push bx
    push cx
    push dx
    mov al, bh
    call calc_vram_off
    mov si, di
    mov al, bl
    call calc_vram_off
    xor ch, ch
    mov cl, dl
    sub cl, [bp + REG_CL]
    inc cx
    push ds
    mov ax, 0xB800
    mov ds, ax
    mov es, ax
    cld
    rep movsw
    pop ds
    pop dx
    pop cx
    pop bx
    pop ax
    cmp bl, 0
    je near int10_done
    dec bl
    jmp .sd_row

.sd_blank:
    push ax
    push bx
    push cx
    push dx
    mov al, bl
    call calc_vram_off
    xor ch, ch
    mov cl, dl
    sub cl, [bp + REG_CL]
    inc cx
    mov ax, 0xB800
    mov es, ax
    mov al, 0x20
    mov ah, [bp + REG_BH]
    cld
    rep stosw
    pop dx
    pop cx
    pop bx
    pop ax
    cmp bl, 0
    je near int10_done
    dec bl
    jmp .sd_row

; Helper: DS = 0x0040, AL = row, CL = col -> DI = BDA_PAGE_OFF + (row*cols + col)*2
calc_vram_off:
    push ax
    push dx
    xor ah, ah
    mul word [BDA_COLS]
    xor dh, dh
    mov dl, cl
    add ax, dx
    shl ax, 1
    add ax, [BDA_PAGE_OFF]
    mov di, ax
    pop dx
    pop ax
    ret

; Helper: DS = 0x0040, BL = page (0..7) -> DI = page_off + cursor_cell*2
calc_page_cursor_off:
    push ax
    push bx
    push dx
    and bx, 0x0007
    push bx
    mov ax, bx
    mul word [BDA_PAGE_SIZE]
    mov di, ax                          ; DI = page base offset
    pop bx
    shl bx, 1
    mov dx, [BDA_CURSOR_POS + bx]       ; DH = row, DL = col
    push dx
    mov al, dh
    xor ah, ah
    mul word [BDA_COLS]                 ; clobbers DX!
    pop dx
    xor dh, dh
    add ax, dx
    shl ax, 1
    add di, ax
    pop dx
    pop bx
    pop ax
    ret

; ---------------------------------------------------------------------------
; AH = 08h: Read Character and Attribute at Cursor (BH = page)
; ---------------------------------------------------------------------------
fn_08_read_char_attr:
    mov bl, [bp + REG_BH]
    call calc_page_cursor_off
    mov ax, 0xB800
    mov es, ax
    mov ax, [es:di]
    mov [bp + REG_AX], ax
    jmp int10_done

; ---------------------------------------------------------------------------
; AH = 09h: Write Character and Attribute at Cursor (AL=ch, BH=page, BL=attr, CX=cnt)
; ---------------------------------------------------------------------------
fn_09_write_char_attr:
    mov cx, [bp + REG_CX]
    test cx, cx
    jz near int10_done
    mov bl, [bp + REG_BH]
    call calc_page_cursor_off
    mov ax, 0xB800
    mov es, ax
    mov al, [bp + REG_AL]
    mov ah, [bp + REG_BL]
    cld
    rep stosw
    jmp int10_done

; ---------------------------------------------------------------------------
; AH = 0Ah: Write Character Only at Cursor (AL=ch, BH=page, CX=cnt)
; ---------------------------------------------------------------------------
fn_0A_write_char_only:
    mov cx, [bp + REG_CX]
    test cx, cx
    jz near int10_done
    mov bl, [bp + REG_BH]
    call calc_page_cursor_off
    mov ax, 0xB800
    mov es, ax
    mov al, [bp + REG_AL]
.wr_ch_loop:
    mov [es:di], al
    add di, 2
    loop .wr_ch_loop
    jmp int10_done

; ---------------------------------------------------------------------------
; AH = 0Ch / 0Dh: Write / Read Pixel (Mode 13h support)
; ---------------------------------------------------------------------------
fn_0C_write_pixel:
    cmp byte [BDA_MODE], 0x13
    jne near int10_done
    mov ax, [bp + REG_DX]
    mov bx, 320
    mul bx
    add ax, [bp + REG_CX]
    mov di, ax
    mov ax, 0xA000
    mov es, ax
    mov al, [bp + REG_AL]
    mov [es:di], al
    jmp int10_done

fn_0D_read_pixel:
    cmp byte [BDA_MODE], 0x13
    jne near int10_done
    mov ax, [bp + REG_DX]
    mov bx, 320
    mul bx
    add ax, [bp + REG_CX]
    mov di, ax
    mov ax, 0xA000
    mov es, ax
    mov al, [es:di]
    mov [bp + REG_AL], al
    jmp int10_done

; ---------------------------------------------------------------------------
; AH = 0Eh: Teletype Output (AL = char, BH = page, BL = color)
; ---------------------------------------------------------------------------
fn_0E_teletype:
    mov al, [bp + REG_AL]
    mov bl, [BDA_ACTIVE_PAGE]
    call tty_output_char
    jmp int10_done

; Internal TTY helper: DS = 0x0040, AL = char, BL = page
tty_output_char:
    push ax
    push bx
    push cx
    push dx
    push si
    push di
    push es

    and bx, 0x0007
    mov si, bx
    shl si, 1
    mov dx, [BDA_CURSOR_POS + si]       ; DH = row, DL = col

    cmp al, 0x07                        ; BEL
    je near .tty_done
    cmp al, 0x08                        ; BS
    je .tty_bs
    cmp al, 0x0A                        ; LF
    je .tty_lf
    cmp al, 0x0D                        ; CR
    je .tty_cr

    ; Printable character: write to 0xB800 preserving existing attr (or 0x07 if 0)
    push ax
    push dx
    mov ax, bx
    mul word [BDA_PAGE_SIZE]            ; clobbers DX!
    mov di, ax
    pop dx
    push dx
    mov al, dh
    xor ah, ah
    mul word [BDA_COLS]                 ; clobbers DX!
    pop dx
    xor ch, ch
    mov cl, dl
    add ax, cx
    shl ax, 1
    add di, ax
    mov ax, 0xB800
    mov es, ax
    pop ax
    mov [es:di], al
    cmp byte [es:di + 1], 0
    jne .tty_attr_ok
    mov byte [es:di + 1], 0x07
.tty_attr_ok:
    inc dl
    cmp dl, [BDA_COLS]
    jb .tty_store
    xor dl, dl
    jmp .tty_lf

.tty_bs:
    cmp dl, 0
    je .tty_store
    dec dl
    jmp .tty_store

.tty_cr:
    xor dl, dl
    jmp .tty_store

.tty_lf:
    inc dh
    cmp dh, [BDA_ROWS_MINUS1]
    jbe .tty_store
    ; Scroll active page up 1 line
    mov dh, [BDA_ROWS_MINUS1]
    push dx
    mov ax, bx
    mul word [BDA_PAGE_SIZE]
    mov di, ax                          ; DI = start of page
    mov ax, [BDA_COLS]
    shl ax, 1                           ; AX = bytes per row
    mov si, di
    add si, ax                          ; SI = row 1
    ; Copy rows 1..rows-1 to 0..rows-2
    xor ah, ah
    mov al, [BDA_ROWS_MINUS1]
    mul word [BDA_COLS]
    mov cx, ax                          ; words to copy
    push ds
    mov ax, 0xB800
    mov ds, ax
    mov es, ax
    cld
    rep movsw
    pop ds
    ; Clear bottom row with 0x0720
    mov cx, [BDA_COLS]
    mov ax, 0x0720
    rep stosw
    pop dx

.tty_store:
    mov si, bx
    shl si, 1
    mov [BDA_CURSOR_POS + si], dx
    cmp bl, [BDA_ACTIVE_PAGE]
    jne .tty_done
    call vga_sync_hw_cursor

.tty_done:
    pop es
    pop di
    pop si
    pop dx
    pop cx
    pop bx
    pop ax
    ret

; ---------------------------------------------------------------------------
; AH = 0Fh: Get Current Video Mode
; ---------------------------------------------------------------------------
fn_0F_get_mode:
    mov al, [BDA_MODE]
    mov ah, [BDA_COLS]
    mov [bp + REG_AX], ax
    mov bl, [BDA_ACTIVE_PAGE]
    mov [bp + REG_BH], bl
    jmp int10_done

; ---------------------------------------------------------------------------
; AH = 10h: Palette / DAC Registers
; ---------------------------------------------------------------------------
fn_10_palette:
    cmp al, 0x00
    je .pal_set_one
    cmp al, 0x10
    je .pal_set_dac_one
    cmp al, 0x12
    je .pal_set_dac_blk
    cmp al, 0x15
    je .pal_get_dac_one
    cmp al, 0x17
    je .pal_get_dac_blk
    jmp int10_done

.pal_set_one:
    mov dx, 0x03DA
    in al, dx                           ; Reset attr flip-flop
    mov dx, 0x03C0
    mov al, [bp + REG_BL]
    out dx, al
    mov al, [bp + REG_BH]
    out dx, al
    mov al, 0x20
    out dx, al
    jmp int10_done

.pal_set_dac_one:
    mov dx, 0x03C8
    mov al, [bp + REG_BL]
    out dx, al
    mov dx, 0x03C9
    mov al, [bp + REG_DH]
    out dx, al
    mov al, [bp + REG_CH]
    out dx, al
    mov al, [bp + REG_CL]
    out dx, al
    jmp int10_done

.pal_set_dac_blk:
    mov cx, [bp + REG_CX]
    test cx, cx
    jz near int10_done
    mov dx, 0x03C8
    mov al, [bp + REG_BL]
    out dx, al
    mov dx, 0x03C9
    mov es, [bp + REG_ES]
    mov si, [bp + REG_DX]
.pal_blk_w:
    mov al, [es:si]
    out dx, al
    mov al, [es:si + 1]
    out dx, al
    mov al, [es:si + 2]
    out dx, al
    add si, 3
    loop .pal_blk_w
    jmp int10_done

.pal_get_dac_one:
    mov dx, 0x03C7
    mov al, [bp + REG_BL]
    out dx, al
    mov dx, 0x03C9
    in al, dx
    mov [bp + REG_DH], al
    in al, dx
    mov [bp + REG_CH], al
    in al, dx
    mov [bp + REG_CL], al
    jmp int10_done

.pal_get_dac_blk:
    mov cx, [bp + REG_CX]
    test cx, cx
    jz near int10_done
    mov dx, 0x03C7
    mov al, [bp + REG_BL]
    out dx, al
    mov dx, 0x03C9
    mov es, [bp + REG_ES]
    mov di, [bp + REG_DX]
.pal_blk_r:
    in al, dx
    mov [es:di], al
    in al, dx
    mov [es:di + 1], al
    in al, dx
    mov [es:di + 2], al
    add di, 3
    loop .pal_blk_r
    jmp int10_done

; ---------------------------------------------------------------------------
; AH = 11h: Character Generator / Font Info
; ---------------------------------------------------------------------------
fn_11_font:
    cmp al, 0x30
    je .font_get_info
    cmp al, 0x12
    je .font_8x8
    cmp al, 0x02
    je .font_8x8
    cmp al, 0x14
    je .font_8x16
    cmp al, 0x04
    je .font_8x16
    cmp al, 0x11
    je .font_8x14
    cmp al, 0x01
    je .font_8x14
    jmp int10_done

.font_8x8:
    mov word [BDA_CHAR_HEIGHT], 8
    mov byte [BDA_ROWS_MINUS1], 49
    jmp int10_done

.font_8x14:
    mov word [BDA_CHAR_HEIGHT], 14
    mov byte [BDA_ROWS_MINUS1], 24
    jmp int10_done

.font_8x16:
    mov word [BDA_CHAR_HEIGHT], 16
    mov byte [BDA_ROWS_MINUS1], 24
    jmp int10_done

.font_get_info:
    mov ax, [BDA_CHAR_HEIGHT]
    mov [bp + REG_CX], ax
    mov al, [BDA_ROWS_MINUS1]
    mov [bp + REG_DL], al
    mov [bp + REG_ES], cs
    mov word [bp + REG_BP], rom_font_stub
    jmp int10_done

; ---------------------------------------------------------------------------
; AH = 12h: Video Subsystem Configuration
; ---------------------------------------------------------------------------
fn_12_alt_select:
    mov bl, [bp + REG_BL]
    cmp bl, 0x10
    je .alt_ega_info
    cmp bl, 0x30
    je .alt_ok
    cmp bl, 0x34
    je .alt_ok
    cmp bl, 0x36
    je .alt_ok
    jmp int10_done

.alt_ega_info:
    mov byte [bp + REG_BH], 0x00        ; Color mode
    mov byte [bp + REG_BL], 0x03        ; 256 KiB VGA memory
    mov byte [bp + REG_CH], 0x00
    mov byte [bp + REG_CL], 0x09        ; VGA switches
    jmp int10_done

.alt_ok:
    mov byte [bp + REG_AL], 0x12
    jmp int10_done

; ---------------------------------------------------------------------------
; AH = 13h: Write String
; AL = mode (bit0=update cursor, bit1=char+attr pairs)
; BH = page, BL = attr, CX = length, DH,DL = row,col, ES:BP = string
; ---------------------------------------------------------------------------
fn_13_write_string:
    mov cx, [bp + REG_CX]
    test cx, cx
    jz near int10_done

    mov bl, [bp + REG_BH]
    and bx, 0x0007
    mov si, bx
    shl si, 1
    push word [BDA_CURSOR_POS + si]     ; Save original cursor pos

    ; Set cursor to DH,DL
    mov dx, [bp + REG_DX]
    mov [BDA_CURSOR_POS + si], dx

    mov es, [bp + REG_ES]
    mov di, [bp + REG_BP]               ; ES:DI = caller string
    mov ah, [bp + REG_AL]               ; AH = write mode

.ws_loop:
    mov al, [es:di]
    inc di
    test ah, 0x02
    jz .ws_no_attr
    mov dl, [es:di]                     ; Per-char attribute
    inc di
    jmp .ws_write
.ws_no_attr:
    mov dl, [bp + REG_BL]               ; Fixed attribute in BL
.ws_write:
    ; Control chars handled by tty_output_char; printable writes attr too
    cmp al, 0x07
    je .ws_ctl
    cmp al, 0x08
    je .ws_ctl
    cmp al, 0x0A
    je .ws_ctl
    cmp al, 0x0D
    je .ws_ctl
    ; Pre-set attribute at current cursor cell before tty_output_char
    push ax
    push di
    push es
    mov bl, [bp + REG_BH]
    call calc_page_cursor_off
    mov ax, 0xB800
    mov es, ax
    mov [es:di + 1], dl
    pop es
    pop di
    pop ax
.ws_ctl:
    mov bl, [bp + REG_BH]
    call tty_output_char
    loop .ws_loop

    pop dx                              ; Restore original cursor pos
    test byte [bp + REG_AL], 0x01
    jnz .ws_keep_cur
    mov [BDA_CURSOR_POS + si], dx
.ws_keep_cur:
    call vga_sync_hw_cursor
    jmp int10_done

; ---------------------------------------------------------------------------
; AH = 1Ah: Display Combination Code
; ---------------------------------------------------------------------------
fn_1A_dcc:
    cmp al, 0x00
    jne .dcc_set
    mov byte [bp + REG_AL], 0x1A
    mov word [bp + REG_BX], 0x0008      ; Active = VGA color analog, Inactive = none
    jmp int10_done
.dcc_set:
    mov byte [bp + REG_AL], 0x1A
    jmp int10_done

; ---------------------------------------------------------------------------
; AH = 1Bh: Functionality / State Information (64-byte buffer at ES:DI)
; ---------------------------------------------------------------------------
fn_1B_func_info:
    mov es, [bp + REG_ES]
    mov di, [bp + REG_DI]
    push di
    xor ax, ax
    mov cx, 32
    cld
    rep stosw
    pop di
    mov word [es:di + 0x00], vga_static_func_tbl
    mov [es:di + 0x02], cs
    mov al, [BDA_MODE]
    mov [es:di + 0x04], al
    mov ax, [BDA_COLS]
    mov [es:di + 0x05], ax
    mov ax, [BDA_PAGE_SIZE]
    mov [es:di + 0x07], ax
    mov ax, [BDA_PAGE_OFF]
    mov [es:di + 0x09], ax
    mov ax, [BDA_CURSOR_POS]
    mov [es:di + 0x0B], ax
    mov ax, [BDA_CURSOR_SHAPE]
    mov [es:di + 0x1B], ax
    mov al, [BDA_ACTIVE_PAGE]
    mov [es:di + 0x1D], al
    mov ax, [BDA_CRTC_PORT]
    mov [es:di + 0x1E], ax
    mov al, [BDA_ROWS_MINUS1]
    inc al
    mov [es:di + 0x22], al
    mov ax, [BDA_CHAR_HEIGHT]
    mov [es:di + 0x23], ax
    mov byte [es:di + 0x25], 0x08       ; Active DCC = VGA color
    mov word [es:di + 0x27], 16         ; Colors supported
    mov byte [es:di + 0x29], 8          ; Pages
    mov byte [es:di + 0x2A], 2          ; 400 scan lines
    mov byte [es:di + 0x31], 3          ; 256 KiB memory
    mov byte [bp + REG_AL], 0x1B
    jmp int10_done

; ---------------------------------------------------------------------------
; VBE 2.0 / 3.0 Dispatcher (AH = 4Fh)
; ---------------------------------------------------------------------------
vbe_dispatch:
    cmp al, 0x00
    je near vbe_4F00_ctrl_info
    cmp al, 0x01
    je near vbe_4F01_mode_info
    cmp al, 0x02
    je near vbe_4F02_set_mode
    cmp al, 0x03
    je near vbe_4F03_get_mode
    cmp al, 0x04
    je near vbe_4F04_state
    cmp al, 0x05
    je near vbe_4F05_window
    cmp al, 0x06
    je near vbe_4F06_scanline
    cmp al, 0x07
    je near vbe_4F07_disp_start
    cmp al, 0x08
    je near vbe_4F08_dac_format
    cmp al, 0x09
    je near vbe_4F09_palette
    cmp al, 0x0A
    je near vbe_fail
    cmp al, 0x15
    je near vbe_4F15_ddc

vbe_fail:
    mov word [bp + REG_AX], 0x014F
    jmp int10_done

vbe_ok:
    mov word [bp + REG_AX], 0x004F
    jmp int10_done

; Helper: Lookup mode AX (masked 0x3FFF) in vbe_mode_table -> SI points to entry, CF=0 found / CF=1 not found
; Entry layout (8 bytes): dw mode, dw xres, dw yres, dw bpp
vbe_find_mode:
    and ax, 0x3FFF
    mov si, vbe_mode_table
.vm_loop:
    mov bx, [cs:si]
    cmp bx, 0xFFFF
    je .vm_not_found
    cmp bx, ax
    je .vm_found
    add si, 8
    jmp .vm_loop
.vm_found:
    clc
    ret
.vm_not_found:
    stc
    ret

; --- AX = 4F00h: Return VBE Controller Information ---
vbe_4F00_ctrl_info:
    mov es, [bp + REG_ES]
    mov di, [bp + REG_DI]

    ; Check if caller passed "VBE2" -> clear 512 bytes, else 256 bytes
    mov cx, 128
    cmp word [es:di], "VB"
    jne .ci_clear
    cmp word [es:di + 2], "E2"
    jne .ci_clear
    mov cx, 256
.ci_clear:
    push di
    xor ax, ax
    cld
    rep stosw
    pop di

    mov word [es:di + 0], "VE"
    mov word [es:di + 2], "SA"
    mov word [es:di + 4], 0x0300        ; VBE 3.0
    mov word [es:di + 6], vbe_oem_str
    mov [es:di + 8], cs
    mov word [es:di + 10], 0x0001       ; Capabilities: DAC switchable 6/8
    mov word [es:di + 12], 0x0000
    mov word [es:di + 14], vbe_mode_list
    mov [es:di + 16], cs
    mov word [es:di + 18], 256          ; 256 * 64 KiB = 16 MiB
    mov word [es:di + 20], 0x0100       ; OemSoftwareRev
    mov word [es:di + 22], vbe_vendor_str
    mov [es:di + 24], cs
    mov word [es:di + 26], vbe_product_str
    mov [es:di + 28], cs
    mov word [es:di + 30], vbe_rev_str
    mov [es:di + 32], cs
    jmp vbe_ok

; --- AX = 4F01h: Return VBE Mode Information (CX = mode, ES:DI = 256B buf) ---
vbe_4F01_mode_info:
    mov ax, [bp + REG_CX]
    call vbe_find_mode
    jc near vbe_fail

    mov es, [bp + REG_ES]
    mov di, [bp + REG_DI]
    push di
    xor ax, ax
    mov cx, 128
    cld
    rep stosw
    pop di

    mov ax, [cs:si + 2]                 ; xres
    mov bx, [cs:si + 4]                 ; yres
    mov cx, [cs:si + 6]                 ; bpp (16 or 32)

    mov word [es:di + 0x00], 0x009B     ; ModeAttributes: supported|opt|color|gfx|LFB
    mov byte [es:di + 0x02], 0x07       ; WinAAttributes
    mov byte [es:di + 0x03], 0x00       ; WinBAttributes
    mov word [es:di + 0x04], 64         ; WinGranularity (64K)
    mov word [es:di + 0x06], 64         ; WinSize (64K)
    mov word [es:di + 0x08], 0xA000     ; WinASegment
    mov word [es:di + 0x0A], 0x0000     ; WinBSegment
    mov word [es:di + 0x0C], vbe_win_func
    mov [es:di + 0x0E], cs

    ; BytesPerScanLine = xres * (bpp / 8)
    mov dx, cx
    shr dx, 3                           ; bytes_per_pixel (2 or 4)
    push ax
    mul dx                              ; AX = BytesPerScanLine
    mov [es:di + 0x10], ax
    mov [es:di + 0x32], ax              ; LinBytesPerScanLine
    pop ax

    mov [es:di + 0x12], ax              ; XResolution
    mov [es:di + 0x14], bx              ; YResolution
    mov byte [es:di + 0x16], 8          ; XCharSize
    mov byte [es:di + 0x17], 16         ; YCharSize
    mov byte [es:di + 0x18], 1          ; NumberOfPlanes
    mov [es:di + 0x19], cl              ; BitsPerPixel
    mov byte [es:di + 0x1A], 1          ; NumberOfBanks
    mov byte [es:di + 0x1B], 6          ; MemoryModel = Direct Color
    mov byte [es:di + 0x1C], 0          ; BankSize
    mov byte [es:di + 0x1D], 1          ; NumberOfImagePages
    mov byte [es:di + 0x1E], 1          ; Reserved1 (1 for VBE 3.0)

    cmp cl, 16
    je .mi_16bpp

    ; 32bpp: BGRA / XRGB8888 (R=8@16, G=8@8, B=8@0, Rsvd=8@24)
    mov byte [es:di + 0x1F], 8
    mov byte [es:di + 0x20], 16
    mov byte [es:di + 0x21], 8
    mov byte [es:di + 0x22], 8
    mov byte [es:di + 0x23], 8
    mov byte [es:di + 0x24], 0
    mov byte [es:di + 0x25], 8
    mov byte [es:di + 0x26], 24
    ; Linear masks (VBE 3.0)
    mov byte [es:di + 0x36], 8
    mov byte [es:di + 0x37], 16
    mov byte [es:di + 0x38], 8
    mov byte [es:di + 0x39], 8
    mov byte [es:di + 0x3A], 8
    mov byte [es:di + 0x3B], 0
    mov byte [es:di + 0x3C], 8
    mov byte [es:di + 0x3D], 24
    jmp .mi_lfb

.mi_16bpp:
    ; 16bpp: RGB565 (R=5@11, G=6@5, B=5@0, Rsvd=0@0)
    mov byte [es:di + 0x1F], 5
    mov byte [es:di + 0x20], 11
    mov byte [es:di + 0x21], 6
    mov byte [es:di + 0x22], 5
    mov byte [es:di + 0x23], 5
    mov byte [es:di + 0x24], 0
    mov byte [es:di + 0x25], 0
    mov byte [es:di + 0x26], 0
    ; Linear masks (VBE 3.0)
    mov byte [es:di + 0x36], 5
    mov byte [es:di + 0x37], 11
    mov byte [es:di + 0x38], 6
    mov byte [es:di + 0x39], 5
    mov byte [es:di + 0x3A], 5
    mov byte [es:di + 0x3B], 0
    mov byte [es:di + 0x3C], 0
    mov byte [es:di + 0x3D], 0

.mi_lfb:
    mov byte [es:di + 0x27], 0x00       ; DirectColorModeInfo
    mov word [es:di + 0x28], LFB_PHYS_LO
    mov word [es:di + 0x2A], LFB_PHYS_HI
    mov byte [es:di + 0x34], 1          ; BnkNumberOfImagePages
    mov byte [es:di + 0x35], 1          ; LinNumberOfImagePages
    mov word [es:di + 0x3E], 0x6800     ; MaxPixelClock = 160 MHz (0x09896800)
    mov word [es:di + 0x40], 0x0989
    jmp vbe_ok

; --- AX = 4F02h: Set VBE Mode (BX = mode | flags) ---
vbe_4F02_set_mode:
    mov dx, [bp + REG_BX]
    mov ax, dx
    and ax, 0x3FFF
    cmp ax, 0x0100
    jae .sm_vbe

    ; Standard VGA mode (< 0x0100)
    xor bl, bl
    test dx, 0x8000
    jz .sm_vga_clr
    mov bl, 0x80
.sm_vga_clr:
    call set_vga_mode_internal
    mov [BDA_VBE_MODE], dx
    jmp vbe_ok

.sm_vbe:
    call vbe_find_mode
    jc near vbe_fail

    ; 1. Disable BGA first
    mov ax, BGA_REG_ENABLE
    xor bx, bx
    call bga_write

    ; 2. Program XRES, YRES, BPP, VIRT_W, VIRT_H, XOFF, YOFF, BANK
    mov ax, BGA_REG_XRES
    mov bx, [cs:si + 2]
    call bga_write

    mov ax, BGA_REG_YRES
    mov bx, [cs:si + 4]
    call bga_write

    mov ax, BGA_REG_BPP
    mov bx, [cs:si + 6]
    call bga_write

    mov ax, BGA_REG_VIRT_W
    mov bx, [cs:si + 2]
    call bga_write

    mov ax, BGA_REG_VIRT_H
    mov bx, [cs:si + 4]
    call bga_write

    mov ax, BGA_REG_XOFF
    xor bx, bx
    call bga_write

    mov ax, BGA_REG_YOFF
    xor bx, bx
    call bga_write

    mov ax, BGA_REG_BANK
    xor bx, bx
    call bga_write

    ; 3. Enable BGA with LFB (+ NOCLEAR if BX bit 15 set)
    mov bx, BGA_ENABLE_ON | BGA_ENABLE_LFB
    test dx, 0x8000
    jz .sm_en
    or bx, BGA_ENABLE_NOCLEAR
.sm_en:
    mov ax, BGA_REG_ENABLE
    call bga_write

    ; 4. Update BDA state
    mov [BDA_VBE_MODE], dx
    mov byte [BDA_MODE], 0x6A
    mov ax, [cs:si + 2]
    shr ax, 3
    mov [BDA_COLS], ax
    mov ax, [cs:si + 4]
    shr ax, 4
    dec ax
    mov [BDA_ROWS_MINUS1], al
    mov word [BDA_CHAR_HEIGHT], 16
    jmp vbe_ok

; --- AX = 4F03h: Return Current VBE Mode ---
vbe_4F03_get_mode:
    mov ax, [BDA_VBE_MODE]
    mov [bp + REG_BX], ax
    jmp vbe_ok

; --- AX = 4F04h: Save / Restore State ---
vbe_4F04_state:
    cmp byte [bp + REG_DL], 0x00
    jne near vbe_ok
    mov word [bp + REG_BX], 1
    jmp vbe_ok

; --- AX = 4F05h: Display Window Control ---
vbe_4F05_window:
    cmp byte [bp + REG_BL], 0x00        ; Window A only
    jne near vbe_fail
    cmp byte [bp + REG_BH], 0x00
    je .win_set
    cmp byte [bp + REG_BH], 0x01
    je .win_get
    jmp vbe_fail
.win_set:
    mov ax, BGA_REG_BANK
    mov bx, [bp + REG_DX]
    call bga_write
    jmp vbe_ok
.win_get:
    mov ax, BGA_REG_BANK
    call bga_read
    mov [bp + REG_DX], ax
    jmp vbe_ok

; Far-callable Window Function Pointer (same contract as AX=4F05h)
vbe_win_func:
    mov ax, 0x4F05
    int 0x10
    retf

; --- AX = 4F06h: Get / Set Logical Scan Line Length ---
vbe_4F06_scanline:
    mov ax, BGA_REG_BPP
    call bga_read
    shr ax, 3                           ; bytes_per_pixel
    cmp ax, 0
    jne .sl_bpp_ok
    mov ax, 4
.sl_bpp_ok:
    mov si, ax                          ; SI = bytes_per_pixel

    mov bl, [bp + REG_BL]
    cmp bl, 0x00
    je .sl_set_px
    cmp bl, 0x02
    je .sl_set_bytes
    cmp bl, 0x01
    je .sl_report
    cmp bl, 0x03
    je .sl_max
    jmp vbe_fail

.sl_set_px:
    mov ax, BGA_REG_VIRT_W
    mov bx, [bp + REG_CX]
    call bga_write
    jmp .sl_report

.sl_set_bytes:
    mov ax, [bp + REG_CX]
    xor dx, dx
    div si                              ; AX = pixels
    mov bx, ax
    mov ax, BGA_REG_VIRT_W
    call bga_write
    jmp .sl_report

.sl_max:
    mov word [bp + REG_BX], 16384
    mov word [bp + REG_CX], 4096
    mov word [bp + REG_DX], 4096
    jmp vbe_ok

.sl_report:
    mov ax, BGA_REG_VIRT_W
    call bga_read
    mov [bp + REG_CX], ax               ; CX = pixels per scan line
    mul si
    mov [bp + REG_BX], ax               ; BX = bytes per scan line
    mov ax, BGA_REG_VIRT_H
    call bga_read
    mov [bp + REG_DX], ax               ; DX = max scan lines
    jmp vbe_ok

; --- AX = 4F07h: Get / Set Display Start ---
vbe_4F07_disp_start:
    mov bl, [bp + REG_BL]
    cmp bl, 0x00
    je .ds_set
    cmp bl, 0x80
    je .ds_set
    cmp bl, 0x01
    je .ds_get
    jmp vbe_fail
.ds_set:
    mov ax, BGA_REG_XOFF
    mov bx, [bp + REG_CX]
    call bga_write
    mov ax, BGA_REG_YOFF
    mov bx, [bp + REG_DX]
    call bga_write
    jmp vbe_ok
.ds_get:
    mov byte [bp + REG_BH], 0
    mov ax, BGA_REG_XOFF
    call bga_read
    mov [bp + REG_CX], ax
    mov ax, BGA_REG_YOFF
    call bga_read
    mov [bp + REG_DX], ax
    jmp vbe_ok

; --- AX = 4F08h: Get / Set DAC Palette Format ---
vbe_4F08_dac_format:
    mov bl, [bp + REG_BL]
    cmp bl, 0x00
    je .df_set
    cmp bl, 0x01
    je .df_get
    jmp vbe_fail
.df_set:
    mov al, [bp + REG_BH]
    cmp al, 8
    je .df_store
    mov al, 6
.df_store:
    mov [BDA_VBE_DAC], al
    mov [bp + REG_BH], al
    jmp vbe_ok
.df_get:
    mov al, [BDA_VBE_DAC]
    mov [bp + REG_BH], al
    jmp vbe_ok

; --- AX = 4F09h: Get / Set Palette Data ---
vbe_4F09_palette:
    jmp vbe_ok

; --- AX = 4F15h: VBE/DDC (EDID) ---
vbe_4F15_ddc:
    mov bl, [bp + REG_BL]
    cmp bl, 0x00
    je .ddc_caps
    cmp bl, 0x01
    je .ddc_edid
    jmp vbe_fail

.ddc_caps:
    mov word [bp + REG_BX], 0x0103      ; BH=1s, BL=DDC1+DDC2
    jmp vbe_ok

.ddc_edid:
    cmp word [bp + REG_DX], 0
    jne near vbe_fail
    mov es, [bp + REG_ES]
    mov di, [bp + REG_DI]
    mov si, edid_block_128
    mov cx, 64
    push ds
    push cs
    pop ds
    cld
    rep movsw
    pop ds
    jmp vbe_ok

; ---------------------------------------------------------------------------
; Read-Only Data Tables
; ---------------------------------------------------------------------------
vbe_oem_str:     db "Aurora CSM VBE 3.0", 0
vbe_vendor_str:  db "Aurora Silicon", 0
vbe_product_str: db "Aurora Virtual VGA", 0
vbe_rev_str:     db "1.0", 0

; Mode number list returned via AX=4F00h VideoModePtr
vbe_mode_list:
    dw 0x0115                           ; 800x600x32
    dw 0x0118                           ; 1024x768x32
    dw 0x011B                           ; 1280x1024x32
    dw 0x0140                           ; 640x480x32
    dw 0x0141                           ; 1280x800x32
    dw 0x0114                           ; 800x600x16
    dw 0x0117                           ; 1024x768x16
    dw 0x0111                           ; 640x480x16
    dw 0xFFFF

; Mode table entries: dw mode, dw xres, dw yres, dw bpp
vbe_mode_table:
    dw 0x0115,  800,  600, 32
    dw 0x0118, 1024,  768, 32
    dw 0x011B, 1280, 1024, 32
    dw 0x0140,  640,  480, 32
    dw 0x0141, 1280,  800, 32
    dw 0x0114,  800,  600, 16
    dw 0x0117, 1024,  768, 16
    dw 0x0111,  640,  480, 16
    dw 0xFFFF,    0,    0,  0

; Default 16-color VGA 6-bit DAC palette (R, G, B)
default_dac_16:
    db 0x00, 0x00, 0x00                 ; 0  Black
    db 0x00, 0x00, 0x2A                 ; 1  Blue
    db 0x00, 0x2A, 0x00                 ; 2  Green
    db 0x00, 0x2A, 0x2A                 ; 3  Cyan
    db 0x2A, 0x00, 0x00                 ; 4  Red
    db 0x2A, 0x00, 0x2A                 ; 5  Magenta
    db 0x2A, 0x15, 0x00                 ; 6  Brown
    db 0x2A, 0x2A, 0x2A                 ; 7  Light Gray
    db 0x15, 0x15, 0x15                 ; 8  Dark Gray
    db 0x15, 0x15, 0x3F                 ; 9  Light Blue
    db 0x15, 0x3F, 0x15                 ; 10 Light Green
    db 0x15, 0x3F, 0x3F                 ; 11 Light Cyan
    db 0x3F, 0x15, 0x15                 ; 12 Light Red
    db 0x3F, 0x15, 0x3F                 ; 13 Light Magenta
    db 0x3F, 0x3F, 0x15                 ; 14 Yellow
    db 0x3F, 0x3F, 0x3F                 ; 15 White

; Static Functionality Table (AH=1Bh)
vga_static_func_tbl:
    db 0xFF, 0xE0, 0x0F                 ; Supported modes 00h..13h
    dd 0                                ; Reserved
    db 0x07                             ; Scan lines: 200, 350, 400
    db 0x08, 0x02                       ; Font blocks
    db 0xFF, 0x0E                       ; Misc flags
    dw 0
    db 0x00, 0x00

; Valid 128-byte EDID 1.3 block for Aurora Virtual Display (checksum verified at build)
edid_block_128:
    db 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00  ; 0x00: Header
    db 0x06, 0xB2                                      ; 0x08: Mfg ID "AUR"
    db 0x01, 0x00                                      ; 0x0A: Product code 0x0001
    db 0x01, 0x00, 0x00, 0x00                          ; 0x0C: Serial number 1
    db 0x01, 0x24                                      ; 0x10: Week 1, Year 2026 (1990+36)
    db 0x01, 0x03                                      ; 0x12: EDID 1.3
    db 0x80                                            ; 0x14: Digital input
    db 0x22, 0x1B                                      ; 0x15: 34cm x 27cm
    db 0x78                                            ; 0x17: Gamma 2.2
    db 0x0A                                            ; 0x18: RGB color, preferred timing
    ; Chromaticity (10 bytes: 0x19..0x22)
    db 0xEE, 0x91, 0xA3, 0x54, 0x4C, 0x99, 0x26, 0x0F, 0x50, 0x54
    ; Established timings (3 bytes: 0x23..0x25): 640x480@60, 800x600@60, 1024x768@60
    db 0x21, 0x08, 0x00
    ; Standard timings (16 bytes: 0x26..0x35)
    db 0x81, 0x80                                      ; 1280x1024 @ 60Hz (5:4)
    db 0x81, 0x00                                      ; 1280x800  @ 60Hz (16:10)
    db 0x61, 0x40                                      ; 1024x768  @ 60Hz (4:3)
    db 0x45, 0x40                                      ; 800x600   @ 60Hz (4:3)
    db 0x31, 0x40                                      ; 640x480   @ 60Hz (4:3)
    db 0x01, 0x01
    db 0x01, 0x01
    db 0x01, 0x01
    ; Detailed Timing Descriptor #1 (0x36..0x47): 1024x768 @ 60Hz (65.00 MHz)
    db 0x64, 0x19, 0x00, 0x40, 0x41, 0x00, 0x26, 0x30
    db 0x18, 0x88, 0x36, 0x00, 0x54, 0x0E, 0x11, 0x00
    db 0x00, 0x18
    ; Descriptor #2 (0x48..0x59): Monitor Name "Aurora CSM\n"
    db 0x00, 0x00, 0x00, 0xFC, 0x00
    db "Aurora CSM", 0x0A, "  "
    ; Descriptor #3 (0x5A..0x6B): Range Limits
    db 0x00, 0x00, 0x00, 0xFD, 0x00
    db 0x32, 0x4B, 0x1E, 0x50, 0x0F, 0x00, 0x0A, 0x20
    db 0x20, 0x20, 0x20, 0x20, 0x20
    ; Descriptor #4 (0x6C..0x7D): Dummy
    db 0x00, 0x00, 0x00, 0x10, 0x00
    times 13 db 0x00
    db 0x00                                            ; 0x7E: Extension flag = 0
    ; 0x7F: Checksum byte (computed so sum of 128 bytes & 0xFF == 0)
    db 0x2F

; Compact placeholder 8x16 font area for INT 10h AH=11h AL=30h pointer
align 16
rom_font_stub:
    times 256 db 0x00

; Pad to 8191 bytes; final byte (offset 8191) is ROM checksum filled by generator
    times (8191 - ($ - $$)) db 0x00
    db 0xCA
