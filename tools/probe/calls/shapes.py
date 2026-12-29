VGA=True
# many sizes of the same shapes: the rules in src/core/shapes.h must hold for all of them
sc=U.GetDC(0); dc=G.CreateCompatibleDC(sc); bm=G.CreateBitmap(48,32,1,1,L(0)); G.SelectObject(dc,bm)
def shot(t): G.GetBitmapBits(bm,L(192),Out(192),ret='x',note=t); G.PatBlt(dc,0,0,48,32,L(0xff0062))
G.PatBlt(dc,0,0,48,32,L(0xff0062)); bl=G.GetStockObject(4); nb=G.GetStockObject(5); np=G.GetStockObject(8); bp=G.GetStockObject(7)
for i,(w,h) in enumerate(((2,2),(3,3),(4,4),(5,4),(6,6),(7,9),(8,8),(9,9),(12,10),(13,13),(15,8),(17,17),(20,20),(24,7),(25,25),(29,14),(31,31),(37,22),(40,3),(47,31),(48,32),(5,30))):
    for br,p in ((nb,bp),(bl,np)): G.SelectObject(dc,br); G.SelectObject(dc,p); G.Ellipse(dc,0,0,w,h,ret='x'); shot('oval %d %d'%(w,h)); G.RoundRect(dc,0,0,w,h,3+i%9,2+i%7,ret='x'); shot('round box %d %d'%(w,h))
G.SelectObject(dc,nb)
for w in (2,3,4,5,6,7,8,11,14,19):
    p=G.CreatePen(0,w,L(0)); G.SelectObject(dc,p)
    for x,y in ((30,20),(28,2),(12,28),(20,14)): G.MoveTo(dc,20,14,ret='l'); G.LineTo(dc,x,y); shot('pen %d to %d %d'%(w,x,y))
    G.Ellipse(dc,8,8,38,25); shot('pen %d oval'%w); G.RoundRect(dc,8,8,38,25,9,7); shot('pen %d round box'%w); G.Polyline(dc,R(8,8,30,10,14,24),3); shot('pen %d polyline'%w)
    G.SelectObject(dc,bp); G.DeleteObject(p)
for st in (1,2,3,4):
    p=G.CreatePen(st,1,L(0)); G.SelectObject(dc,p); G.Rectangle(dc,2,2,45,30); shot('dashed box %d'%st); G.Polyline(dc,R(0,1,20,1,20,20,47,30),4); shot('dashed polyline %d'%st); G.SelectObject(dc,bp); G.DeleteObject(p)
d2=G.CreateCompatibleDC(sc); b2=G.CreateBitmap(16,16,1,1,bytes(range(1,33))); G.SelectObject(d2,b2)
for m in (1,2,3):
    G.SetStretchBltMode(dc,m)
    for w,h in ((15,15),(17,17),(11,5),(5,11),(37,21),(8,8),(-20,-9)): G.StretchBlt(dc,24 if w<0 else 0,24 if h<0 else 0,w,h,d2,0,0,16,16,L(0xcc0020)); shot('stretch %d %d %d'%(m,w,h))
