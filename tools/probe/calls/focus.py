# who gets the focus from a dialog that is created hidden and shown without being activated, as Microsoft's setup programs do
U.RegisterClass(IO(S(0,CB('wnd'),0,0,inst,0,0,6,L(0),'PF1'),show=lambda d:b''),ret='b')
w=U.CreateWindow('PF1','top',L(0x10cf0000),10,10,300,200,0,0,inst,L(0),ret='h'); U.SetFocus(w,ret='b')
def tmpl(style):
    t=struct.pack('<LBhhhh',style,2,5,5,100,60)+b'\0\0dlg\0'
    for x,i in ((5,1),(50,2)): t+=struct.pack('<hhhhHL',x,20,40,14,i,0x50010000|(i==1))+b'\x80'+b'b\0\0'
    return t
def who(): U.GetDlgCtrlID(U.GetFocus(ret='h')); U.GetWindowText(U.GetActiveWindow(ret='h'),Out(8),8)
for proc in ('cb5','dlg0'):
    for style in (0x80c80000,0x90c80000,0x80880000):
        for flags in (0x53,0x43):
            U.SetFocus(w,ret='x'); d=U.CreateDialogIndirect(inst,tmpl(style),w,CB(proc),ret='h'); who()
            U.SetWindowPos(d,0,0,0,0,0,flags); who(); U.IsWindowVisible(d,ret='b'); U.DestroyWindow(d)
