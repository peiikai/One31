# W31CTL.EXE: a program without a window, so that the Mac can ask Windows to exit.
#
# Program Manager loads it at the start (load= in WIN.INI, see prepareDrive in src/setup.cpp). Twice a second
# it asks the host whether the Mac wants Windows to exit, and then does it the proper way: with ExitWindows
# every program can ask about its unsaved work. The other side is src/leave.h, for both modes.
#
# The service is INT 2Fh AX=3133h:
#   BX=3  AX = 1: exit now, 3133h in CX if the host is there
#   BX=4  a program said no, Windows goes on
#
# tools/probe/mkexe.py builds it. It turns each label imp_MODULE_number_n into an entry that the Windows
# loader fills with the address of that function. Functions are called by number; the names are in the
# comments. Arguments are pushed from left to right, and the function removes them.
#
# The data segment is empty: 10h holds our instance handle, 100h the message.

.code16
.intel_syntax noprefix
.altmacro

# API KERNEL, 91 makes a far call (9Ah) with an address for the loader to fill in. \@ counts the uses of a
# macro, so each call gets a label of its own; .altmacro and API2 are needed to pass that number on.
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

# What every Windows program does first: InitTask, then WaitEvent(0) and InitApp(instance). InitTask returns
# the instance handle in DI.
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
    # SetTimer(0, 0, 500, 0): a WM_TIMER message every 500 ms, without a window.
    push 0
    push 0
    push 500
    push 0
    push 0
    API USER, 10                # SetTimer
# GetMessage(DS:100h, 0, 0, 0): any message will do as a reason to ask. 0 means WM_QUIT.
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
    # ExitWindows(0, 0). It returns only when a program said no.
    push 0
    push 0
    push 0
    API USER, 7                 # ExitWindows
    mov bx, 4
    mov ax, 0x3133
    int 0x2f
    jmp next

# DOS: end with code 0.
quit:
    mov ax, 0x4c00
    int 0x21

# Asks the host. CX stays 0 if nobody answers.
ask:
    xor cx, cx
    mov bx, 3
    mov ax, 0x3133
    int 0x2f
    ret
