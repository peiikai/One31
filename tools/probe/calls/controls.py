C=lambda c,t,s,x,y,w,h,i,p: U.CreateWindow(c,t,L(0x50000000|s),x,y,w,h,p,i,inst,L(0))
U.RegisterClass(IO(S(0,CB('wnd'),0,0,inst,0,0,6,L(0),'PC2'),show=lambda d:b''),ret='b')
w=U.CreateWindow('PC2','Controls',L(0x10cf0000),0,0,600,500,0,0,inst,L(0)); g.pump(); g.log('x',{'none'})
def m(h,msg,a=0,b=0,ret='l',note=''): return U.SendMessage(h,msg,a,b if not isinstance(b,int) else L(b),ret=ret,note=note)
only={'COMMAND','HSCROLL','VSCROLL','CHARTOITEM','VKEYTOITEM','DRAWITEM','MEASUREITEM','COMPAREITEM','DELETEITEM'}
def note(t): g.pump(); g.log(t,only)
# buttons
for st in range(0,12):
    b=C('BUTTON','&Push',st,10,10,80,20,100+st,w); m(b,0x87,note='dialog code'); m(b,0x400); m(b,0x401,1); m(b,0x400); m(b,0x401,2); m(b,0x400); m(b,0x402); m(b,0x403,1); m(b,0x402); note('button %d'%st); m(b,0x201,1,(5<<16)|5); m(b,0x202,0,(5<<16)|5); m(b,0x400); note('click'); m(b,0x100,32); m(b,0x101,32); m(b,0x400); note('space'); m(b,0x404,3); U.GetWindowLong(b,-16,ret='l'); U.DestroyWindow(b); note('gone')
# edit, one line
E=0x400
e=C('EDIT','Hello',0x80,10,10,200,24,1,w); m(e,0x87); m(e,E+0); m(e,E+1,0,(3<<16)|1); m(e,E+0); m(e,E+18,0,'XYZ'); note('replace'); U.GetWindowText(e,Out(30),30); m(e,E+0); m(e,E+8); m(e,E+9); m(e,E+10); m(e,E+22); note('undo'); m(e,E+23); U.GetWindowText(e,Out(30),30); m(e,E+21,6); m(e,0xc,0,'0123456789'); U.GetWindowText(e,Out(30),30); note('limit'); m(e,0x102,ord('q')); U.GetWindowText(e,Out(30),30); note('full'); m(e,E+1,0,0xffff<<16&0xffffffff); m(e,E+0)
for k in (0x24,0x27,0x27,0x23,0x25,0x2e,0x26): m(e,0x100,k); m(e,E+0,note='after key %x'%k)
m(e,0x102,8); U.GetWindowText(e,Out(30),30); m(e,0x102,13); m(e,0x102,9); U.GetWindowText(e,Out(30),30); note('keys'); m(e,E+31,1); m(e,0x102,65); U.GetWindowText(e,Out(30),30); m(e,E+28 if 0 else E+17); m(e,E+20); U.DestroyWindow(e); note('gone')
# edit, many lines
T='First line\r\nSecond\r\n\r\nLast one'
e=C('EDIT',T,0x44|0x200000,10,10,300,100,2,w); note('made'); m(e,0x87); m(e,E+10)
for i in (0,1,2,3,4,-1): m(e,E+11,i,note='line start'); m(e,E+20,b=IO(b'\x14\0'+bytes(18)),a=i,note='get line')
for i in (0,5,10,11,12,20,22,33,-1): m(e,E+25,i,note='line from char'); m(e,E+17,i,note='line length')
m(e,E+1,0,(16<<16)|13); m(e,0x303 if 0 else E+18,0,'a\r\nb'); U.GetWindowText(e,Out(60),60); m(e,E+10); m(e,E+0); note('replace'); m(e,E+22); U.GetWindowText(e,Out(60),60); m(e,E+6,0,1); m(e,E+14 if 0 else E+8); m(e,E+24,1); m(e,E+13,ret='b'); U.DestroyWindow(e); note('gone')
# list boxes
for st in (1,3,9,0x803,0x401,0x81):
    l=C('LISTBOX','',st|0x800000,10,10,150,103,3,w); U.GetWindowRect(l,Out(8)); m(l,0x87); note('list %x'%st)
    for t in ('pear','Apple','fig','banana','\xe4pfel','apple','Zoo','1st'): m(l,E+1,0,t)
    m(l,E+2,1,'inserted'); m(l,E+2,-1,'end'); m(l,E+2,99,'bad'); m(l,E+12); m(l,E+9); m(l,E+7,2); m(l,E+9); m(l,E+8,2)
    for i in range(3): m(l,E+10,i,Out(20)); m(l,E+11,i)
    m(l,E+10,50,Out(20)); m(l,E+13,-1,'ba'); m(l,E+13,3,'a'); m(l,E+13,-1,'zz'); m(l,E+16 if 0 else E+35,-1,'fig'); m(l,E+27,1,1234); m(l,E+26,1); m(l,E+26,60); m(l,E+25,1,Out(8)); m(l,E+25,60,Out(8)); m(l,E+3,0); m(l,E+3,60); m(l,E+6,1,2); m(l,E+17); m(l,E+18,4,Out(8)); m(l,E+15); m(l,E+24,3,ret='x'); m(l,E+15); m(l,E+34); m(l,E+33,0); m(l,E+32)
    m(l,0x201,1,(20<<16)|20); m(l,0x202,0,(20<<16)|20); m(l,E+9); note('click'); m(l,0x203,1,(20<<16)|20); m(l,0x202,0,(20<<16)|20); note('double')
    for k in (0x28,0x28,0x23,0x24,0x22,0x26): m(l,0x100,k); m(l,E+9,note='after key %x'%k); m(l,E+15)
    m(l,0x102,ord('f')); m(l,E+9); note('keys'); m(l,E+5); m(l,E+12); m(l,E+9); m(l,E+3,0); U.DestroyWindow(l); note('gone')
# combo boxes
for st in (1,2,3,0x102):
    l=C('COMBOBOX','',st|0x200000,10,10,150,100,4,w); U.GetWindowRect(l,Out(8)); U.GetClientRect(l,Out(8)); m(l,0x87); note('combo %x'%st)
    for t in ('pear','Apple','fig','banana'): m(l,E+3,0,t)
    m(l,E+6); m(l,E+7); m(l,E+14,1); m(l,E+7); U.GetWindowText(l,Out(20),20); m(l,E+8,1,Out(20)); m(l,E+9,1); m(l,E+12,-1,'fi'); m(l,E+13,-1,'ban'); m(l,E+13,-1,'zz'); m(l,E+0); m(l,E+2,(0),(2<<16)); m(l,E+0); m(l,E+17,1,99); m(l,E+16,1); m(l,E+4,0); m(l,E+18,0,Out(8)); m(l,E+20); m(l,E+21,1); m(l,E+22); m(l,E+23); note('sel'); m(l,E+15,1); m(l,E+23); m(l,E+18,0,Out(8)); note('drop'); m(l,E+15,0); note('shut'); m(l,0x100,0x28); m(l,E+7); note('key'); m(l,0xc,0,'typed'); U.GetWindowText(l,Out(20),20); m(l,E+7); note('text'); m(l,E+11); m(l,E+6); m(l,E+7); U.DestroyWindow(l); note('gone')
# scroll bars and static
s=C('SCROLLBAR','',0,10,10,150,16,5,w); m(s,0x87); U.SetScrollRange(s,2,0,100,1); U.SetScrollPos(s,2,30,1); note('bar'); m(s,0x100,0x22); m(s,0x101,0x22); note('page key'); U.GetScrollPos(s,2); U.EnableScrollBar(s,2,3); U.EnableScrollBar(s,2,3); U.EnableScrollBar(s,2,0); U.DestroyWindow(s)
s=C('STATIC','te&xt',0,10,10,50,16,6,w); m(s,0x87); m(s,0xe); m(s,0x84,0,0x00200020); U.DestroyWindow(s); note('end'); U.DestroyWindow(w)
