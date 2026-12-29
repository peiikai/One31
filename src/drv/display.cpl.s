# W31DISP.CPL: "Display" in the Control Panel of Original Windows Core.
#
# Lets the user choose the screen size and the number of colors, writes them to SYSTEM.INI ([one31] screen=,
# colors=) and offers to restart Windows, since they are only read at the start.
#
# INT 2Fh AX=3133h is the host's service (settingsCall in src/host.cpp):
#   BX=0  CX=3133h if there, AX = number of sizes, DX = chosen size, SI = 1 for millions of colors
#   BX=1  text of size CX to ES:DI
#   BX=2  choose size CX, colors DX: AX = 1 if that is a change,
#         ES:DI = "1024x768", ES:DI+16 = "millions" or "256" for SYSTEM.INI
#
# Built by tools/mkdrv.py; the icon and the two dialogs come from tools/cplres.py. Numbers in the dialogs:
#   1 OK, 2 Cancel, 100 list of sizes, 101 256 colors, 102 millions of colors
#
# There is one segment, for code and texts, and no data segment. Variables are on the stack.

.code16
.intel_syntax noprefix

# A far return that removes n bytes of arguments.
.macro FRET n
    .byte 0xca
    .word \n
.endm
.macro API mod, ord             # far call of a Windows function, filled in by the loader
    .byte 0x9a
imp_\mod\()_\ord\()_\@:
    .word 0xffff, 0
.endm
.macro PUSHS label              # far pointer to a text in this segment
    push cs
    push offset \label
.endm

# The loader calls WEP when the library is removed from memory.
.globl CPLAPPLET, DLGPROC, ASKPROC, WEP
WEP:
    mov ax, 1
    FRET 2

# LONG CPlApplet(HWND [bp+16], msg [bp+14], LONG [bp+10], LONG [bp+6])
# The Control Panel calls this for everything. Values of msg that matter: 1 is it usable, 2 how many items, 8
# name and icon, 5 the user opened it. The result is in DX:AX; `cwd` fills DX.
CPLAPPLET:
    push bp
    mov bp, sp
    sub sp, 2
    push si
    push di
    push ds
    mov ax, [bp+14]
    cmp ax, 1                   # CPL_INIT: only with our host
    je 1f
    cmp ax, 2                   # CPL_GETCOUNT
    je 2f
    cmp ax, 8                   # CPL_NEWINQUIRE
    je 8f
    cmp ax, 5                   # CPL_DBLCLK
    je 5f
0:  xor ax, ax
9:  cwd
    pop ds
    pop di
    pop si
    mov sp, bp
    pop bp
    FRET 12
# CPL_INIT: ask the host whether it is there, and refuse if not. Falls through to the count, which is also 1.
1:  xor bx, bx
    xor cx, cx
    mov ax, 0x3133
    int 0x2f
    cmp cx, 0x3133
    jne 0b
2:  mov ax, 1
    jmp 9b
# CPL_NEWINQUIRE: fill the NEWCPLINFO at [bp+6], 242 bytes: size, flags, help context and data (4 bytes each),
# icon (2), then the three texts, which lie ready at `name`.
8:  call module                 # fill NEWCPLINFO at [bp+6]
    push ax
    push 0
    push 1
    API USER, 174               # LoadIcon
    les di, [bp+6]
    cld
    push ax
    mov ax, 242
    stosw
    xor ax, ax
    mov cx, 7                   # size high word, flags, help context, data
    rep stosw
    pop ax
    stosw
    push cs
    pop ds
    mov si, offset name
    mov cx, 112                 # name 32, info 64, help file 128
    rep movsw
    jmp 0b
# CPL_DBLCLK: dialog 1. It returns 2 if the user saved something that differs from before.
5:  call module
    mov [bp-2], ax
    push ax
    push 0
    push 1
    push [bp+16]
    PUSHS DLGPROC
    API USER, 87                # DialogBox
    cmp ax, 2                   # saved, and different from before
    jne 0b
    # Then dialog 2 asks whether to restart now.
    push [bp-2]
    push 0
    push 2
    push [bp+16]
    PUSHS ASKPROC
    API USER, 87
    cmp ax, 1
    jne 0b
    # ExitWindows(42h, 0) ends Windows with the code 42h; the Mac app sees it and starts again.
    push 0
    push 0x42                   # EW_RESTARTWINDOWS
    push 0
    API USER, 7                 # ExitWindows
    jmp 0b
module:                         # AX = our module handle
    PUSHS modname
    API KERNEL, 47
    ret

# BOOL dialog(HWND [bp+14], msg [bp+12], WORD [bp+10], LONG [bp+6])
# The dialog with the settings. Messages: 110h WM_INITDIALOG, 111h WM_COMMAND with the number of the control
# in [bp+10]. Returns 1 for a message that was handled.
DLGPROC:
    push bp
    mov bp, sp
    sub sp, 80                  # [bp-80] text, [bp-64] second text
    push si
    push di
    mov ax, [bp+12]
    cmp ax, 0x110
    je init
    cmp ax, 0x111
    je command
no: xor ax, ax
out:
    pop di
    pop si
    mov sp, bp
    pop bp
    FRET 10
init:
    # Fill the list: ask for the text of each size and add it. BX=0 is asked again in each round, so that at
    # the end DX and SI hold the current size and colors.
    xor di, di                  # DI = size number
1:  xor bx, bx
    mov ax, 0x3133
    int 0x2f
    cmp di, ax
    jae 2f
    mov cx, di
    push di
    push ss
    pop es
    lea di, [bp-80]
    mov bx, 1
    mov ax, 0x3133
    int 0x2f
    push [bp+14]                # SendDlgItemMessage(CB_ADDSTRING)
    push 100
    push 0x403
    push 0
    push ss
    push di
    API USER, 101
    pop di
    inc di
    jmp 1b
# Select the current size (DX) in the list. The button of the colors is number 101 + SI.
2:  add si, 101
    push si
    push [bp+14]
    push 100
    push 0x40e                  # CB_SETCURSEL
    push dx
    push 0
    push 0
    API USER, 101
    pop si
    push [bp+14]
    push 101
    push 102
    push si
    API USER, 96                # CheckRadioButton
yes:
    mov ax, 1
    jmp out
command:
    mov ax, [bp+10]
    cmp ax, 2
    je cancel
    cmp ax, 1
    jne no
    # OK: DX = 1 for millions of colors, CX = number of the size.
    push [bp+14]
    push 102
    API USER, 98                # IsDlgButtonChecked
    push ax
    push [bp+14]
    push 100
    push 0x407                  # CB_GETCURSEL
    push 0
    push 0
    push 0
    API USER, 101
    mov cx, ax
    pop dx
    push ss
    pop es
    lea di, [bp-80]
    mov bx, 2
    mov ax, 0x3133
    int 0x2f
    # The host says that nothing has changed: like Cancel.
    or ax, ax
    jz cancel
    # Write both lines to SYSTEM.INI; the host has put their values at [bp-80] and [bp-64].
    PUSHS section
    PUSHS keysize
    push ss
    lea ax, [bp-80]
    push ax
    PUSHS inifile
    API KERNEL, 129             # WritePrivateProfileString
    PUSHS section
    PUSHS keycol
    push ss
    lea ax, [bp-64]
    push ax
    PUSHS inifile
    API KERNEL, 129
    mov ax, 2
    jmp end
# EndDialog with the result: 2 saved, 0 not.
cancel:
    xor ax, ax
end:
    push [bp+14]
    push ax
    API USER, 88                # EndDialog
    jmp yes

# The question of dialog 2. EndDialog returns the number of the button. The jumps go into DLGPROC, whose
# end fits here too: both procedures save DI last and SI before it, and take the same arguments.
ASKPROC:
    push bp
    mov bp, sp
    push si
    push di
    mov ax, [bp+12]
    cmp ax, 0x110
    je yes
    cmp ax, 0x111
    jne no
    mov ax, [bp+10]
    cmp ax, 1
    je end
    cmp ax, 2
    je end
    jmp no

# Texts. The three from `name` on are one block of 224 bytes, copied into NEWCPLINFO.
modname: .asciz "W31CPL"
section: .asciz "one31"
keysize: .asciz "screen"
keycol:  .asciz "colors"
inifile: .asciz "SYSTEM.INI"
name:    .ascii "Display"
    .fill 25, 1, 0
info:    .ascii "Changes the screen size and the number of colors"
    .fill 144, 1, 0
