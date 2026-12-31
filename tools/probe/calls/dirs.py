# list boxes filled with files and drives
U.RegisterClass(IO(S(0,CB('wnd'),0,0,inst,0,0,6,L(0),'PD1'),show=lambda d:b''),ret='b')
w=U.CreateWindow('PD1','top',L(0x10cf0000),10,10,300,200,0,0,inst,L(0),ret='h')
c=U.CreateWindow('LISTBOX','',L(0x50000000),0,0,100,100,w,64,inst,L(0),ret='h')
def show(n=4):
    U.SendMessage(c,0x40c,0,L(0),ret='l')
    for i in range(n): U.SendMessage(c,0x40a,i,Out(20),ret='l')
for at in (0x4000,0xc000,0x4010,0xc010,0x8010,0x10,0,0x4001,0x4020,0x8000,0xc001):
    U.SendMessage(c,0x405,0,L(0),ret='l'); U.SendMessage(c,0x40e,at,'C:\\MPS\\*.*',ret='l'); show(3)
    U.SendMessage(c,0x405,0,L(0),ret='l'); U.SendMessage(c,0x40e,at,'C:\\PROBE.E*',ret='l'); show(3)
for at in (0x4000,0xc000): U.DlgDirList(w,IO(b'C:\\PROBE.E*\0'+bytes(60)),64,0,at); show(2)
d=U.CreateWindow('COMBOBOX','',L(0x50000003),0,0,100,100,w,65,inst,L(0),ret='h')
for at in (0x4000,0xc000): U.SendMessage(d,0x40b,0,L(0),ret='l'); U.SendMessage(d,0x405,at,'C:\\PROBE.E*',ret='l'); U.SendMessage(d,0x406,0,L(0),ret='l')
