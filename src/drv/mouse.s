# W31MOUSE.DRV: the mouse of the host. The position is absolute, so the pointer is
# always where the Mac's is. INT 2Fh AX=3131h is the host's own service.
.code16
.intel_syntax noprefix
.macro FRET n                   # LLVM gives "retf" a 32-bit operand size here
    .byte 0xca
    .word \n
.endm
.globl INQUIRE, ENABLE, DISABLE, WEP
INQUIRE:                        # WORD Inquire(LPMOUSEINFO)
    push bp
    mov bp, sp
    push di
    les di, [bp+6]
    cld
    mov ax, 0x00ff              # msExist, msRelative
    stosw
    mov ax, 2                   # buttons
    stosw
    mov ax, 60                  # events per second
    stosw
    xor ax, ax                  # thresholds, resolutions
    stosw
    stosw
    stosw
    stosw
    mov ax, 14
    pop di
    pop bp
    FRET 4
ENABLE:                         # void Enable(FARPROC event procedure)
    push bp
    mov bp, sp
    push di
    les di, [bp+6]
    mov bx, 1
    mov ax, 0x3131
    int 0x2f
    pop di
    pop bp
    FRET 4
DISABLE:
    xor bx, bx
    mov ax, 0x3131
    int 0x2f
    FRET 0
WEP:
    mov ax, 1
    FRET 2
