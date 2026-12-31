# the owner of a window lies 6 bytes into its data in the segment that is the desktop's instance; Civilization II's encyclopedia reads and changes it there
U.RegisterClass(IO(S(0,CB('wnd'),0,0,inst,0,0,6,L(0),'PO1'),show=lambda d:b''),ret='b')
a,b=[U.CreateWindow('PO1',t,L(0x10cf0000),10,10,300,200,0,0,inst,L(0),ret='h') for t in ('one','two')]
p=U.CreateWindow('PO1','popup',L(0x90c80000),10,10,100,80,a,0,inst,L(0),ret='h')
c=U.CreateWindow('PO1','child',L(0x50000000),10,10,100,80,a,0,inst,L(0),ret='h')
d=U.GetWindowWord(U.GetDesktopWindow(ret='h'),-6,ret='h')
def data(w):
    o=IO(b'\0'*8,show=lambda d:b''); K.hmemcpy(o,d,w,L(8),ret='x'); return o
def own(w): U.GetWindowText(g.word(data(w),6),Out(12),12); U.GetWindowText(U.GetWindow(w,4,ret='h'),Out(12),12)
def put(w,x): o=data(w); K.hmemcpy(d,w,In(S(*[g.word(o,i) for i in (0,2,4)],x)),L(8),ret='x')
for w in (a,b,p,c): own(w)
put(p,b); own(p); U.GetWindowText(U.GetParent(p,ret='h'),Out(12),12)
put(p,0); own(p); put(b,a); own(b); U.SetWindowWord(p,-8,b); own(p)
U.DestroyWindow(b); U.IsWindow(p,ret='b'); U.IsWindow(a,ret='b')
