// PROBE.EXE: reads calls from C:\CALLS.BIN, makes them and writes what comes back to C:\RESULT.BIN. See probe.py
.intel_syntax noprefix
.code16
#define HINST ds:[0x10]
#define SSEG  ds:[0x12]
#define SOFF  ds:[0x14]
#define ARENA ds:[0x16]
#define HOUT  ds:[0x18]
#define LOGN  ds:[0x1a]
#define PROCL ds:[0x1c]
#define PROCH ds:[0x1e]
#define SAVESP ds:[0x22]
#define R0 ds:[0x30]
#define R1 ds:[0x32]
#define R2 ds:[0x34]
#define R3 ds:[0x36]
#define VARS 0x100
#define MSG 0x380
#define LOG 0x400
#define LOGMAX 0x1f00
.altmacro
.macro API2 mod, ord, n
.byte 0x9a
imp_\mod\()_\ord\()_\n: .word 0xffff, 0
.endm
.macro API mod, ord
API2 \mod, \ord, %\@
.endm
.text
.globl start
start:
  xor bp, bp
  push bp
  API KERNEL, 91            // InitTask
  mov HINST, di
  push 0
  API KERNEL, 30            // WaitEvent
  push word ptr HINST
  API USER, 5               // InitApp
  push cs
  push offset fin
  push 0
  API KERNEL, 85            // _lopen
  mov bp, ax
  push 0x42                 // GlobalAlloc: the calls, at most 64K
  push 0
  push 0xfff0
  API KERNEL, 15
  push ax
  API KERNEL, 18            // GlobalLock
  mov SSEG, dx
  mov SOFF, ax
  push bp
  push dx
  push ax
  push 0xfff0
  API KERNEL, 82            // _lread
  push bp
  API KERNEL, 81            // _lclose
  push 0x42                 // the arena: strings and structures of the tests
  push 0
  push 0xfff0
  API KERNEL, 15
  push ax
  API KERNEL, 18
  mov ARENA, dx
  push cs
  push offset fout
  push 0
  API KERNEL, 83            // _lcreat
  mov HOUT, ax
next:
  call getb
  cmp al, 1
  je op_call
  cmp al, 2
  je op_fill
  cmp al, 3
  je op_dump
  cmp al, 4
  je op_pump
  cmp al, 5
  je op_setw
  cmp al, 6
  je op_getw
  cmp al, 7
  je op_log
  mov word ptr R0, 0x45     // 'E': the end was reached
  call out8
  push word ptr HOUT
  API KERNEL, 81
  mov ax, 0x4c00
  int 0x21

op_call:
  mov es, SSEG
  mov si, SOFF
  push es
  push si
  API KERNEL, 47            // GetModuleHandle
  or ax, ax
  jnz 1f
  mov es, SSEG
  mov si, SOFF
  push es
  push si
  API KERNEL, 95            // LoadLibrary
1:
  mov di, ax
  call skipz
  mov es, SSEG
  mov si, SOFF
  push di
  push es
  push si
  API KERNEL, 50            // GetProcAddress
  mov PROCL, ax
  mov PROCH, dx
  call skipz
  mov SAVESP, sp
  call getb
  xor ah, ah
  mov di, ax                // how many words
  or di, di
  jz 3f
2:
  call getv
  push ax
  dec di
  jnz 2b
3:
  mov word ptr R0, 0x4d     // 'M': there is no such function
  mov ax, PROCL
  or ax, PROCH
  jz 4f
  mov word ptr R0, 0x43     // 'C'
  xor ax, ax
  xor dx, dx
  xor cx, cx
  xor bx, bx
  mov es, ax
  cld
  .byte 0xff, 0x1e, 0x1c, 0 // call far [0x1c]
  mov cx, ss
  mov ds, cx
  mov R1, ax
  mov R2, dx
  mov ax, sp
  sub ax, SAVESP
  mov R3, ax
4:
  mov sp, SAVESP
  call getb
  xor ah, ah
  or ax, ax
  jz 5f
  mov bx, ax
  shl bx, 1
  mov ax, R1
  mov ds:[bx+VARS], ax
  mov ax, R2
  mov ds:[bx+VARS+2], ax
5:
  call out8
  jmp next

op_fill:
  call getw
  mov di, ax
  call getw
  mov cx, ax
  mov si, SOFF
  add SOFF, cx
  mov es, ARENA
  push ds
  mov ds, SSEG
  cld
  rep movsb
  pop ds
  jmp next

op_dump:
  call getw
  mov di, ax
  call getw
  mov word ptr R0, 0x44     // 'D'
  mov R1, ax
  mov si, ax
  call out8
  push word ptr HOUT
  push word ptr ARENA
  push di
  push si
  API KERNEL, 86            // _lwrite
  jmp next

op_pump:                    // takes messages until there are none
  call getw
  mov di, ax
1:
  push ds
  push MSG
  push 0
  push 0
  push 0
  push 1
  API USER, 109             // PeekMessage
  or ax, ax
  jz next
  push ds
  push MSG
  API USER, 113
  push ds
  push MSG
  API USER, 114
  dec di
  jnz 1b
  jmp next

op_setw:
  call getw
  mov di, ax
  call getv
  mov es, ARENA
  mov es:[di], ax
  jmp next

op_getw:
  call getw
  mov di, ax
  call getb
  xor ah, ah
  mov bx, ax
  shl bx, 1
  mov es, ARENA
  mov ax, es:[di]
  mov ds:[bx+VARS], ax
  jmp next

op_log:
  mov word ptr R0, 0x4c     // 'L'
  mov ax, LOGN
  mov R1, ax
  mov si, ax
  call out8
  or si, si
  jz next
  push word ptr HOUT
  push ds
  push LOG
  push si
  API KERNEL, 86
  mov word ptr LOGN, 0
  jmp next

getb:
  push es
  push si
  mov es, SSEG
  mov si, SOFF
  mov al, es:[si]
  inc word ptr SOFF
  pop si
  pop es
  ret
getw:
  push bx
  call getb
  mov bl, al
  call getb
  mov ah, al
  mov al, bl
  pop bx
  ret
getv:                       // a kind and a word: 0 itself, 1 a kept result, 2 the arena, 3 our code, 4 our instance
  push bx
  call getb
  mov bl, al
  call getw
  cmp bl, 1
  jne 1f
  mov bx, ax
  shl bx, 1
  mov ax, ds:[bx+VARS]
  jmp 9f
1:
  cmp bl, 2
  jne 2f
  mov ax, ARENA
2:
  cmp bl, 3
  jne 3f
  mov ax, cs
3:
  cmp bl, 4
  jne 9f
  mov ax, HINST
9:
  pop bx
  ret
skipz:
  call getb
  or al, al
  jnz skipz
  ret
out8:
  push word ptr HOUT
  push ds
  push 0x30
  push 8
  API KERNEL, 86
  ret

// callbacks: write down the words they get. SS is our data segment in every callback of our own task
logit:                      // cx words at ss:bp+6, al the number of the callback
  push si
  push di
  push es
  mov si, ss
  mov ds, si
  mov es, si
  mov bx, LOGN
  cmp bx, LOGMAX
  ja 1f
  mov ah, cl
  lea di, [bx+LOG]
  cld
  stosw
  lea si, [bp+6]
  rep movsw
  sub di, LOG
  mov LOGN, di
1:
  pop es
  pop di
  pop si
  ret
.macro CB name, id, words, result
.globl \name
\name:
  push bp
  mov bp, sp
  push ds
  mov al, \id
  mov cx, \words
  call logit
  mov ax, \result
  xor dx, dx
  pop ds
  pop bp
  .byte 0xca
  .word 2*\words
.endm
CB cb3, 3, 3, 1             // EnumWindows, EnumProps with a segment for the name
CB cb4, 4, 4, 1             // LineDDA, EnumObjects
CB cb5, 5, 5, 1             // timers, dialogs that say yes
CB dlg0, 6, 5, 0            // dialogs that say no
CB cb7, 7, 7, 1             // EnumFonts, EnumFontFamilies
CB cb8, 8, 8, 1             // EnumMetaFile
.globl wnd
wnd:                        // a window procedure: writes down, then DefWindowProc
  push bp
  mov bp, sp
  push ds
  mov al, 1
  mov cx, 5
  call logit
  push [bp+14]
  push [bp+12]
  push [bp+10]
  push [bp+8]
  push [bp+6]
  API USER, 107
  pop ds
  pop bp
  .byte 0xca
  .word 10
.globl wnd1
wnd1:                       // a window procedure that answers 1 to everything but creation
  push bp
  mov bp, sp
  push ds
  mov al, 2
  mov cx, 5
  call logit
  mov ax, 1
  xor dx, dx
  pop ds
  pop bp
  .byte 0xca
  .word 10
fin: .asciz "C:\\CALLS.BIN"
fout: .asciz "C:\\RESULT.BIN"
