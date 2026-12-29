sc=U.GetDC(0); dc=G.CreateCompatibleDC(sc); G.CreateCompatibleDC(0)
for i in list(range(0,122,2)): G.GetDeviceCaps(sc,i,note=str(i)) if i not in(0,4,6) else 0
for i in range(0,18): G.GetStockObject(i,note=str(i)); G.GetObject(G.GetStockObject(i),50,Out(50) if i in(0,1,4,5,6,8) else L(0),note='stock %d'%i)
for f in ('GetMapMode','GetBkMode','GetROP2','GetTextAlign','GetPolyFillMode','GetStretchBltMode','GetTextCharacterExtra','GetRelAbs'): getattr(G,f)(dc)
for f in ('GetBkColor','GetTextColor','GetWindowOrg','GetWindowExt','GetViewportOrg','GetViewportExt','GetCurrentPosition','GetBrushOrg','GetDCOrg'): getattr(G,f)(dc,ret='l')
for f,v in (('SetBkMode',(1,2,0,9)),('SetROP2',(1,16,0,17,13)),('SetTextAlign',(6,24,0)),('SetPolyFillMode',(2,1,3)),('SetStretchBltMode',(3,1,7)),('SetTextCharacterExtra',(3,0)),('SetMapperFlags',(1,0))):
    for x in v: getattr(G,f)(dc,L(x) if f=='SetMapperFlags' else x,ret='w')
G.SetBkColor(dc,rgb(1,2,3),ret='l'); G.SetBkColor(dc,rgb(255,255,255),ret='l'); G.SetTextColor(dc,rgb(9,9,9),ret='l'); G.SetTextColor(dc,rgb(0,0,0),ret='l'); G.MoveTo(dc,5,6,ret='l'); G.GetCurrentPosition(dc,ret='l'); G.MoveTo(dc,0,0,ret='l')
# coordinate systems
P4=lambda: IO(R(0,0,100,100,-50,30,1000,-1000))
for mm in range(1,9):
    G.SetMapMode(dc,mm); G.GetMapMode(dc); G.GetWindowExt(dc,ret='l'); G.GetViewportExt(dc,ret='l'); G.LPtoDP(dc,P4(),4); G.DPtoLP(dc,P4(),4)
G.SetMapMode(dc,0); G.SetMapMode(dc,9); G.SetMapMode(dc,8)
for we,ve in (((1000,1000),(200,100)),((-100,100),(50,-50)),((3,3),(100,100)),((0,5),(5,5))): G.SetWindowExt(dc,*we,ret='l'); G.SetViewportExt(dc,*ve,ret='l'); G.LPtoDP(dc,P4(),4); G.DPtoLP(dc,P4(),4)
G.SetMapMode(dc,7); G.SetWindowExt(dc,100,100,ret='l'); G.SetViewportExt(dc,300,50,ret='l'); G.GetViewportExt(dc,ret='l'); G.SetWindowOrg(dc,10,20,ret='l'); G.SetViewportOrg(dc,5,5,ret='l'); G.OffsetWindowOrg(dc,1,1,ret='l'); G.OffsetViewportOrg(dc,2,2,ret='l'); G.LPtoDP(dc,P4(),4); G.ScaleWindowExt(dc,2,1,1,2,ret='l'); G.ScaleViewportExt(dc,1,2,3,1,ret='l'); G.GetWindowExt(dc,ret='l'); G.GetViewportExt(dc,ret='l')
s=G.SaveDC(dc); G.SaveDC(dc); G.SetMapMode(dc,1); G.RestoreDC(dc,-1); G.GetMapMode(dc); G.RestoreDC(dc,s); G.RestoreDC(dc,s); G.RestoreDC(dc,-1); G.SetMapMode(dc,1); G.SetWindowOrg(dc,0,0,ret='l'); G.SetViewportOrg(dc,0,0,ret='l')
# objects
for st in (0,1,2,5,6,9): p=G.CreatePen(st,3,rgb(255,0,0)); G.GetObject(p,10,Out(10)); G.GetObject(p,0,L(0)); G.GetObject(p,4,Out(10)); G.DeleteObject(p); G.DeleteObject(p)
b=G.CreateSolidBrush(rgb(10,200,30)); G.GetObject(b,8,Out(8)); G.SelectObject(dc,b); G.DeleteObject(b); G.SelectObject(dc,G.GetStockObject(0)); G.DeleteObject(b); b=G.CreateHatchBrush(4,rgb(0,0,255)); G.GetObject(b,8,Out(8)); G.DeleteObject(b); G.SelectObject(dc,0); G.SelectObject(dc,0x7777); G.CreateHatchBrush(9,L(0)); G.IsGDIObject(dc,ret='b'); G.IsGDIObject(0x7777)
b=G.CreateBitmap(20,10,1,1,L(0)); G.GetObject(b,14,Out(14,show=lambda d:d[:10])); G.SetBitmapDimension(b,3,4,ret='l'); G.GetBitmapDimension(b,ret='l'); G.GetBitmapBits(b,L(100),Out(100),ret='l'); G.SetBitmapBits(b,L(4),b'\x12\x34\x56\x78',ret='l'); G.GetBitmapBits(b,L(4),Out(4),ret='l'); G.CreateBitmap(0,0,1,1,L(0)); G.CreateBitmap(5,5,1,4,L(0)); G.DeleteObject(b)
# colours
for c in ((0,0,0),(255,0,0),(12,34,56),(128,128,128)): G.GetNearestColor(sc,rgb(*c),ret='l')
pal=G.CreatePalette(S(0x300,4,b'\0\0\0\0\xff\0\0\0\0\xff\0\0\x01\x02\x03\4')); G.GetPaletteEntries(pal,0,4,Out(16)); G.GetPaletteEntries(pal,2,9,Out(16));  G.GetNearestPaletteIndex(pal,rgb(250,5,5)); G.GetNearestPaletteIndex(pal,rgb(2,2,2)); G.SetPaletteEntries(pal,1,1,b'\1\1\1\1'); G.ResizePalette(pal,6); G.GetPaletteEntries(pal,0,6,Out(24)); G.GetObject(pal,2,Out(2)); G.AnimatePalette(pal,0,1,b'\5\5\5\1',ret='x'); G.SelectPalette(dc,pal,0); G.RealizePalette(dc,ret='x'); G.SelectPalette(dc,G.GetStockObject(15),0); G.DeleteObject(pal)
# regions
rg=G.CreateRectRgn(10,10,50,40); r2=G.CreateRectRgn(30,20,80,60); r3=G.CreateRectRgn(0,0,0,0); G.GetRgnBox(rg,Out(8)); G.GetRgnBox(r3,Out(8))
for m in range(0,7): G.CombineRgn(r3,rg,r2,m); G.GetRgnBox(r3,Out(8)); [G.PtInRegion(r3,x,y) for x,y in ((10,10),(50,40),(35,25),(79,59),(49,39))]; G.RectInRegion(r3,R(0,0,11,11))
G.EqualRgn(rg,r2); G.EqualRgn(rg,rg); G.OffsetRgn(rg,5,-5); G.GetRgnBox(rg,Out(8)); G.SetRectRgn(rg,9,9,3,3,ret='x'); G.GetRgnBox(rg,Out(8)); el=G.CreateEllipticRgn(0,0,40,20); G.GetRgnBox(el,Out(8))
for x in range(0,41,4):
    for y in (0,3,9,10,19): G.PtInRegion(el,x,y)
rr=G.CreateRoundRectRgn(0,0,40,30,10,10); G.GetRgnBox(rr,Out(8)); [G.PtInRegion(rr,x,y) for x,y in ((0,0),(1,1),(2,2),(3,1),(39,29),(38,28),(37,27),(5,0))]
po=G.CreatePolygonRgn(R(0,0,20,0,20,20,0,20),4,1); G.GetRgnBox(po,Out(8)); [G.PtInRegion(po,x,y) for x,y in ((0,0),(19,19),(20,20),(20,5))]
bm=G.CreateBitmap(64,48,1,1,L(0)); old=G.SelectObject(dc,bm); G.GetClipBox(dc,Out(8)); G.SelectClipRgn(dc,r2); G.GetClipBox(dc,Out(8)); G.IntersectClipRect(dc,0,0,40,40); G.GetClipBox(dc,Out(8)); G.ExcludeClipRect(dc,0,0,35,100); G.GetClipBox(dc,Out(8)); G.OffsetClipRgn(dc,-3,1); G.GetClipBox(dc,Out(8)); G.PtVisible(dc,34,30); G.PtVisible(dc,0,0); G.RectVisible(dc,R(0,0,100,100)); G.RectVisible(dc,R(0,0,5,5)); G.SelectClipRgn(dc,0); G.GetClipBox(dc,Out(8)); G.SelectObject(dc,old); G.DeleteObject(bm); G.DeleteDC(dc); G.DeleteDC(dc); U.ReleaseDC(0,sc)
