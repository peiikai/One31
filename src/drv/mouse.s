# W31MOUSE.DRV: the mouse driver of Original Windows Core. Built by tools/mkdrv.py.
#
# The mouse is that of the host. The position is absolute, so the pointer is always where the Mac's is.
#
# There is no hardware and no interrupt here. USER calls Enable with the address of its procedure for mouse
# events; we hand that address to the host, which from then on calls it itself for each event. (What it takes
# is described in docs/TECHNICAL.md, "What KRNL386 3.10 needs from the host".)
#
# INT 2Fh AX=3131h is the host's own service: BX=1 the procedure is at ES:DI, BX=0 there is none any more.

.code16
.intel_syntax noprefix

# A far return that removes n bytes of arguments.
.macro FRET n                   # LLVM gives "retf" a 32-bit operand size here
    .byte 0xca
    .word \n
.endm
.globl INQUIRE, ENABLE, DISABLE, WEP

# USER asks what kind of mouse there is. Fills the MOUSEINFO at [bp+6], 14 bytes, and returns its size.
INQUIRE:                        # WORD Inquire(LPMOUSEINFO)
    push bp
    mov bp, sp
    push di
    les di, [bp+6]
    cld
    # Byte 0 is FFh: there is a mouse. Byte 1 is 0: its positions are absolute, not relative.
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

# USER is ready for mouse events.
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

# No more events, for example because Windows is exiting.
DISABLE:
    xor bx, bx
    mov ax, 0x3131
    int 0x2f
    FRET 0

# The loader calls WEP when the library is removed from memory.
WEP:
    mov ax, 1
    FRET 2
