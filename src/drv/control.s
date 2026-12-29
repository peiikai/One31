# W31CTL.EXE: a program without a window, loaded by Program Manager. Twice a second it asks the host (INT 2Fh AX=3133h) whether
# the Mac wants Windows to exit, and then does it the proper way: every program can ask about its unsaved work.
#   BX=3  AX = 1: exit now, 3133h in CX if the host is there        BX=4  a program said no, Windows goes on
.code16
.intel_syntax noprefix
.altmacro
.macro API2 mod, ord, n
    .byte 0x9a
imp_\mod\()_\ord\()_\n:
    .word 0xffff, 0
.endm
.macro API mod, ord
    API2 \mod, \ord, %\@
.endm
.text
.globl start
start:
    xor bp, bp
    push bp
    API KERNEL, 91              # InitTask
    mov ds:[0x10], di
    push 0
    API KERNEL, 30              # WaitEvent
    push word ptr ds:[0x10]
    API USER, 5                 # InitApp
    call ask
    cmp cx, 0x3133
    jne quit                    # not under One31
    push 0
    push 0
    push 500
    push 0
    push 0
    API USER, 10                # SetTimer
next:
    push ds
    push 0x100
    push 0
    push 0
    push 0
    API USER, 108               # GetMessage
    or ax, ax
    jz quit
    call ask
    cmp ax, 1
    jne next
    push 0
    push 0
    push 0
    API USER, 7                 # ExitWindows
    mov bx, 4
    mov ax, 0x3133
    int 0x2f
    jmp next
quit:
    mov ax, 0x4c00
    int 0x21
ask:
    xor cx, cx
    mov bx, 3
    mov ax, 0x3133
    int 0x2f
    ret
