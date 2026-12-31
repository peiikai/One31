# what installers and games of 1996 ask for
nm=lambda d:d.split(b'\0')[0][:-8]+d.split(b'\0')[0][-4:]   # without the number, which is the clock
K.OpenFile('X.TMP',Out(136,show=lambda d:d[8:30]),0x100)
for drive in (0,ord('C'),ord('C')|0x80,0xff00|ord('C')|0x80,ord('D'),ord('D')|0x80):
    for pre in ('WINGDE.DLL','ab',''): K.GetTempFileName(drive,pre,0x1234,Out(144,show=lambda d:d.split(b'\0')[0]))
for drive in (0,0xffc3):
    o=Out(144,show=nm); K.GetTempFileName(drive,'PRB',0,o,ret='b'); K.OpenFile(o,Out(136,show=lambda d:nm(d[8:])),0x4000,ret='b'); K.OpenFile(o,Out(136,show=lambda d:nm(d[8:])),0x200,ret='b')
b=G.CreateBitmap(20,10,1,1,L(0),ret='h'); G.GetBitmapDimensionEx(b,Out(4)); G.SetBitmapDimensionEx(b,200,-100,Out(4)); G.SetBitmapDimensionEx(b,3,4,L(0)); G.GetBitmapDimensionEx(b,Out(4)); G.GetBitmapDimension(b,ret='l')
G.GetBitmapDimensionEx(0,Out(4)); G.SetBitmapDimensionEx(0,1,1,Out(4)); G.DeleteObject(b)
d=U.GetDC(0,ret='h'); G.GetAspectRatioFilterEx(d,Out(4)); U.ReleaseDC(0,d)
U.ExitWindowsExec('C:\\NOFILE.EXE','')
