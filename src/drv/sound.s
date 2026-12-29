# W31SND.DRV: wave output and MIDI output; W31MAP.DRV: the same in the place of the MIDI Mapper. All work is done by the host's
# service, INT 2Fh AX=3134h:
#   BX=1 wodMessage, BX=2 modMessage: arguments in the frame at SS:BP, result in DX:AX
#   BX=3 next notification: fills the arguments of DriverCallback at ES:DI, AX = 0 when there is none
#   BX=4 ES:DI = procedure to call when notifications are waiting, BX=5 it is gone
.code16
.intel_syntax noprefix
.macro FRET n                   # LLVM gives "retf" a 32-bit operand size here
    .byte 0xca
    .word \n
.endm
.macro API mod, ord
    .byte 0x9a
imp_\mod\()_\ord\()_\@:
    .word 0xffff, 0
.endm
.globl WEP, DRIVERPROC, WODMESSAGE, MODMESSAGE
WEP:
    mov ax, 1
    FRET 2

# LRESULT DriverProc(DWORD id, HDRVR, UINT msg [bp+14], LPARAM, LPARAM)
DRIVERPROC:
    push bp
    mov bp, sp
    push di
    mov ax, [bp+14]
    cmp ax, 6                   # DRV_FREE
    mov bx, 4
    jne 2f
    inc bx
2:  push cs
    pop es
    mov di, offset notify
    mov ax, 0x3134
    int 0x2f
    mov ax, 1
    mov cx, [bp+14]
    cmp cx, 8                   # DRV_QUERYCONFIGURE: nothing to configure
    jne 3f
    xor ax, ax
3:  cmp cx, 9                   # DRV_INSTALL, DRV_REMOVE: restart Windows
    je 4f
    cmp cx, 10
    jne 5f
4:  mov ax, 2
5:  xor dx, dx
    pop di
    pop bp
    FRET 16

# DWORD xxxMessage(UINT id [bp+20], UINT msg [bp+18], DWORD user [bp+14], DWORD [bp+10], DWORD [bp+6])
WODMESSAGE:
    mov bx, 1
    jmp message
MODMESSAGE:
    mov bx, 2
message:
    push bp
    mov bp, sp
    push si
    push di
    mov ax, 0x3134
    int 0x2f
    push dx
    push ax
    push cs
    .byte 0xe8                  # near call: the procedure returns far
    .word notify-(.-WEP)-2
    pop ax
    pop dx
    pop di
    pop si
    pop bp
    FRET 16

notify:                         # hands out all waiting notifications; also called as an interrupt
    push si
    push di
    push ds
1:  sub sp, 22
    mov di, sp
    push ss
    pop es
    mov bx, 3
    mov ax, 0x3134
    int 0x2f
    or ax, ax
    jz 2f
    API MMSYSTEM, 31            # DriverCallback(callback, flags, device, msg, user, param1, param2)
    jmp 1b
2:  add sp, 22
    pop ds
    pop di
    pop si
    FRET 0
