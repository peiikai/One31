VGA=True
# shapes in a black and white picture: every dot must agree
sc=U.GetDC(0); dc=G.CreateCompatibleDC(sc); bm=G.CreateBitmap(48,32,1,1,L(0)); G.SelectObject(dc,bm); n=48//8*32
def shot(t,then=None): G.GetBitmapBits(bm,L(n),Out(n),ret='x',note=t); G.PatBlt(dc,0,0,48,32,L(0xff0062))
G.PatBlt(dc,0,0,48,32,L(0xff0062)); bl=G.GetStockObject(4); nb=G.GetStockObject(5); wh=G.GetStockObject(0); np=G.GetStockObject(8); bp=G.GetStockObject(7)
for a in ((2,2,40,20),(2,2,20,28),(40,20,2,2),(5,5,6,6),(3,3,3,9),(0,0,47,31),(47,31,0,0),(5,25,45,20)): G.MoveTo(dc,a[0],a[1],ret='l'); G.LineTo(dc,a[2],a[3]); shot('line %d,%d %d,%d'%a)
for br in (nb,bl):
    G.SelectObject(dc,br)
    for p in (bp,np):
        G.SelectObject(dc,p)
        for r in ((3,3,40,25),(0,0,48,32),(10,10,11,11),(10,10,12,12),(40,25,3,3),(5,5,30,6)):
            for f in ('Rectangle','Ellipse'): getattr(G,f)(dc,*r); shot('%s %s'%(f,r))
        G.RoundRect(dc,3,3,40,25,10,8); shot('RoundRect'); G.RoundRect(dc,3,3,40,25,60,60); shot('RoundRect big'); G.Arc(dc,3,3,40,25,40,10,3,10); shot('Arc'); G.Pie(dc,3,3,40,25,40,14,20,3); shot('Pie'); G.Chord(dc,3,3,40,25,40,14,5,25); shot('Chord')
        G.Polygon(dc,R(5,5,40,8,20,28),3); shot('Polygon'); G.Polygon(dc,R(24,2,34,28,6,10,42,10,14,28),5); shot('star alternate'); G.SetPolyFillMode(dc,2); G.Polygon(dc,R(24,2,34,28,6,10,42,10,14,28),5); shot('star winding'); G.SetPolyFillMode(dc,1); G.PolyPolygon(dc,R(2,2,20,2,20,20,2,20,10,10,40,10,40,30,10,30),struct.pack('<2h',4,4),2); shot('PolyPolygon')
G.SelectObject(dc,bp); G.Polyline(dc,R(1,1,40,5,8,29,47,31),4); shot('Polyline')
for w in (2,3,5,8):
    p=G.CreatePen(0,w,L(0)); G.SelectObject(dc,p); G.SelectObject(dc,nb); G.MoveTo(dc,10,16,ret='l'); G.LineTo(dc,38,16); shot('wide line %d'%w); G.MoveTo(dc,8,6,ret='l'); G.LineTo(dc,40,26); shot('wide slope %d'%w); G.Rectangle(dc,8,8,40,26); shot('wide box %d'%w); G.SelectObject(dc,bp); G.DeleteObject(p)
p=G.CreatePen(6,5,L(0)); G.SelectObject(dc,p); G.Rectangle(dc,5,5,40,26); shot('inside frame'); G.SelectObject(dc,bp); G.DeleteObject(p)
for st in (1,2,3,4):
    p=G.CreatePen(st,1,L(0)); G.SelectObject(dc,p); G.MoveTo(dc,0,5,ret='l'); G.LineTo(dc,48,5); G.MoveTo(dc,0,8,ret='l'); G.LineTo(dc,48,30); shot('style %d'%st); G.SelectObject(dc,bp); G.DeleteObject(p)
for h in range(6):
    b=G.CreateHatchBrush(h,L(0)); G.SelectObject(dc,b); G.PatBlt(dc,3,3,40,25,L(0xf00021)); shot('hatch %d'%h); G.SelectObject(dc,wh); G.DeleteObject(b)
pb=G.CreateBitmap(8,8,1,1,bytes(sum(([x,0] for x in (0x81,0x42,0x24,0x18,0xf0,0x0f,0xaa,0x01)),[]))); b=G.CreatePatternBrush(pb); G.SelectObject(dc,b); G.PatBlt(dc,3,3,40,25,L(0xf00021)); shot('pattern'); G.SetBrushOrg(dc,3,2,ret='l'); G.UnrealizeObject(b); G.SelectObject(dc,b); G.PatBlt(dc,3,3,40,25,L(0xf00021)); shot('pattern moved')
d2=G.CreateCompatibleDC(sc); b2=G.CreateBitmap(16,16,1,1,bytes(range(1,33))); G.SelectObject(d2,b2)
for rop in (0xcc0020,0xee0086,0x8800c6,0x660046,0x440328,0x330008,0x1100a6,0xbb0226,0xc000ca,0xf00021,0xfb0a09,0x5a0049,0x550009,0x42,0xff0062,0xb8074a,0xe20746): G.PatBlt(dc,0,0,24,32,L(0x42)); G.BitBlt(dc,16,8,16,16,d2,0,0,L(rop)); shot('rop %06x'%rop)
for m in (1,2,3): G.SetStretchBltMode(dc,m); G.StretchBlt(dc,0,0,48,32,d2,0,0,16,16,L(0xcc0020)); shot('stretch up %d'%m); G.StretchBlt(dc,2,2,9,7,d2,0,0,16,16,L(0xcc0020)); shot('stretch down %d'%m); G.StretchBlt(dc,40,0,-32,20,d2,0,0,16,16,L(0xcc0020)); shot('mirror %d'%m)
for r in range(1,17): G.PatBlt(dc,0,0,24,32,L(0x42)); G.SetROP2(dc,r); G.MoveTo(dc,0,10,ret='l'); G.LineTo(dc,48,10); shot('rop2 %d'%r)
G.SetROP2(dc,13); G.Rectangle(dc,5,5,30,20); G.SelectObject(dc,bl); G.FloodFill(dc,10,10,L(0)); shot('FloodFill'); G.ExtFloodFill(dc,1,1,rgb(255,255,255),1); shot('ExtFloodFill'); U.FillRect(dc,R(4,4,20,20),bl); shot('FillRect'); U.FrameRect(dc,R(4,4,20,20),bl); shot('FrameRect'); U.InvertRect(dc,R(4,4,20,20)); shot('InvertRect'); U.DrawFocusRect(dc,R(4,4,20,20)); shot('DrawFocusRect'); G.SetPixel(dc,3,3,L(0),ret='l'); G.GetPixel(dc,3,3,ret='l'); G.GetPixel(dc,4,3,ret='l'); G.GetPixel(dc,-1,3,ret='l'); shot('SetPixel')
rg=G.CreateEllipticRgn(5,3,40,28); G.PaintRgn(dc,rg); shot('ellipse region'); G.FrameRgn(dc,rg,bl,2,1); shot('FrameRgn'); G.InvertRgn(dc,rg); shot('InvertRgn'); G.SelectClipRgn(dc,rg); G.PatBlt(dc,0,0,48,32,L(0x42)); G.SelectClipRgn(dc,0); shot('clipped')
G.LineDDA(2,2,30,12,CB('cb4'),L(7)); g.log('LineDDA'); G.LineDDA(10,30,5,2,CB('cb4'),L(7)); g.log('LineDDA steep')
