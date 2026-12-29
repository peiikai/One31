# gendisp.py > display.s : the entry points of W31DISP.DRV. Each hands its call to the host (INT 2Fh AX=3132h, BX=ordinal),
# which reads the parameters from the stack at BP+6. If the host needs a segment that is not in memory it returns
# carry and the selector in DX; loading it here makes Windows fetch it, then the call is repeated.
F=dict(BITBLT=(1,32),COLORINFO=(2,12),CONTROL=(3,14),DISABLE=(4,4),ENABLE=(5,18),OUTPUT=(8,28),PIXEL=(9,16),REALIZEOBJECT=(10,18),STRBLT=(11,30),SCANLR=(12,14),EXTTEXTOUT=(14,40),GETCHARWIDTH=(15,24),FASTBORDER=(17,28),DEVICEBITMAPBITS=(19,26),SETDIBITSTODEVICE=(21,32),SETPALETTE=(22,8),GETPALETTE=(23,8),SETPALETTETRANSLATE=(24,4),GETPALETTETRANSLATE=(25,4),UPDATECOLORS=(26,12),STRETCHBLT=(27,40),STRETCHDIBITS=(28,50),INQUIRE=(101,4),SETCURSOR=(102,4),MOVECURSOR=(103,4),CHECKCURSOR=(104,0),USERREPAINTDISABLE=(500,2))
C=dict(ENUMDFONTS=(6,16,1),DEVICEMODE=(13,12,-1),DEVICEBITMAP=(16,14,0),SETATTRIBUTE=(18,12,0),WEP=(499,2,1)) # fixed answers
import sys
if len(sys.argv)>1: print(' '.join('%s=%d'%(k,v[0]) for k,v in [*F.items(),*C.items(),('ENUMOBJ',(7,))])); sys.exit()
print('''.code16
.intel_syntax noprefix
.macro FRET n
    .byte 0xca
    .word \\n
.endm
.macro HOST name, id, args
.globl \\name
\\name:
    push bp
    mov bp, sp
    push ds
    push si
    push di
1:  mov bx, \\id
    mov ax, 0x3132
    int 0x2f
    jnc 2f
    mov es, dx
    jmp 1b
2:  pop di
    pop si
    pop ds
    pop bp
    FRET \\args
.endm
.macro CONST name, value, args
.globl \\name
\\name:
    mov ax, \\value
    cwd
    FRET \\args
.endm''')
for k,(o,a) in F.items(): print('    HOST %s, %d, %d'%(k,o,a))
for k,(o,a,v) in C.items(): print('    CONST %s, %d, %d'%(k,v,a))
print('''.globl ENUMOBJ
ENUMOBJ:                    # EnumObj(device, style [bp+14], callback [bp+10], data [bp+6])
    push bp
    mov bp, sp
    push ds
    push si
    push di
    sub sp, 16
    xor si, si
1:  mov di, sp              # the host writes object number SI to SS:DI, AX = 0 after the last
    mov bx, 7
    mov ax, 0x3132
    int 0x2f
    or ax, ax
    jz 3f
    inc si
    push ss
    push di
    push word ptr [bp+8]
    push word ptr [bp+6]
    .byte 0xff, 0x5e, 10    # call far [bp+10]
    or ax, ax
    jnz 1b
    jmp 4f
3:  mov ax, 1
4:  add sp, 16
    pop di
    pop si
    pop ds
    pop bp
    FRET 14''')
