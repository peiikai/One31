R=lambda *a:struct.pack('<%dh'%len(a),*a)
U.SetRect(Out(8),1,2,3,4); U.SetRectEmpty(Out(8)); U.CopyRect(Out(8),R(5,6,7,8)); U.OffsetRect(IO(R(1,2,3,4)),-5,10); U.InflateRect(IO(R(10,10,20,20)),-6,2)
for r in ((0,0,0,0),(0,0,1,1),(5,5,2,2),(0,0,5,0)): U.IsRectEmpty(R(*r))
for a in ((0,0,10,10),(5,5,15,15),(10,10,20,20),(0,0,0,5),(3,3,4,4),(8,8,2,2)):
    for b in ((0,0,10,10),(5,0,6,20),(20,20,30,30),(0,0,0,0)):
        U.IntersectRect(Out(8),R(*a),R(*b)); U.UnionRect(Out(8),R(*a),R(*b)); U.SubtractRect(Out(8),R(*a),R(*b)); U.EqualRect(R(*a),R(*b))
pt=lambda x,y:L((x&0xffff)|(y&0xffff)<<16)
for p in ((0,0),(9,9),(10,10),(-1,5)): U.PtInRect(R(0,0,10,10),pt(*p))
for f in (0,0x80,0x20000,0x10000,0xcf0000,0x80c00000,0x40800000,0x50300000):
    for m in (0,1): U.AdjustWindowRect(IO(R(10,10,200,200)),L(f),m)
    for x in (1,8,0x100): U.AdjustWindowRectEx(IO(R(10,10,200,200)),L(f),0,L(x))
for i in range(0,42): U.GetSystemMetrics(i,note=str(i))
for i in range(0,21): U.GetSysColor(i,ret='l')
U.GetDialogBaseUnits(ret='l'); U.GetDoubleClickTime(); U.GetCaretBlinkTime(); U.GetKeyboardState(Out(256),ret='x'); U.GetInputState(); U.GetQueueStatus(0xff,ret='x')
U.IsWindow(0); U.IsWindow(0x1234); U.GetDesktopWindow(ret='h'); U.GetWindowTextLength(0); U.GetParent(0); U.SetFocus(0); U.GetFocus(ret='b'); U.GetActiveWindow(ret='b'); U.GetCapture(); U.ReleaseCapture(); U.SetCapture(0)
