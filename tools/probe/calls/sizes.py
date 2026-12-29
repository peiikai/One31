# how far a window can be made larger or smaller, on its own and inside another
U.RegisterClass(IO(S(0,CB('wnd'),0,0,inst,0,0,6,L(0),'PS1'),show=lambda d:b''),ret='b')
w=U.CreateWindow('PS1','Outer',L(0x10cf0000),10,10,300,200,0,0,inst,L(0)); g.pump()
for st in (0x50cf0000,0x50c00000,0x50800000,0x50000000):
    c=U.CreateWindow('PS1','Inner',L(st),5,5,2000,1500,w,1,inst,L(0)); U.GetWindowRect(c,Out(8))
    for W0,H0 in ((900,700),(3000,2000),(200,100),(20,10),(0,0)): U.MoveWindow(c,5,5,W0,H0,1); U.GetWindowRect(c,Out(8)); U.GetClientRect(c,Out(8))
    U.DestroyWindow(c)
for W0,H0 in ((900,700),(3000,2000),(20,10),(300,200)): U.MoveWindow(w,10,10,W0,H0,1); U.GetWindowRect(w,Out(8)); U.GetClientRect(w,Out(8))
for st in (0x80000000,0x80800000,0x80c00000,0x80040000):
    c=U.CreateWindow('PS1','Popup',L(st),5,5,2000,1500,0,0,inst,L(0)); U.GetWindowRect(c,Out(8)); U.MoveWindow(c,5,5,20,10,1); U.GetWindowRect(c,Out(8)); U.DestroyWindow(c)
U.DestroyWindow(w); U.UnregisterClass('PS1',inst)
