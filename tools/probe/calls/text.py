sc=U.GetDC(0); dc=G.CreateCompatibleDC(sc)
import itertools
T='The quick brown fox'
def look(t):
    G.GetTextMetrics(dc,Out(31),note=t); G.GetTextFace(dc,40,Out(40),note=t); G.GetTextExtent(dc,T,len(T),ret='l',note=t); G.GetCharWidth(dc,32,126,Out(190),note=t); G.GetTextExtentPoint(dc,'WAVE iii',8,Out(4),note=t)
for i in (10,11,12,13,14,16): G.SelectObject(dc,G.GetStockObject(i)); look('stock %d'%i)
F=lambda h,w=0,wt=400,it=0,face='',pf=0,cs=0,un=0,esc=0: G.CreateFont(h,w,esc,0,wt,it,un,0,cs,0,0,0,pf,face)
for face in ('Arial','Times New Roman','Courier New','MS Sans Serif','MS Serif','Courier','System','Terminal','Fixedsys','Symbol','Wingdings','Helv','Tms Rmn','No Such Font'):
    for h in (-13,24): f=F(h,face=face); G.SelectObject(dc,f); look('%s %d'%(face,h)); G.SelectObject(dc,G.GetStockObject(13)); G.DeleteObject(f)
for k in (dict(h=0),dict(h=20,wt=700,face='Arial'),dict(h=20,it=1,face='Times New Roman'),dict(h=20,w=20,face='Arial'),dict(h=16,pf=0x12),dict(h=16,pf=0x22),dict(h=16,pf=0x31),dict(h=16,cs=2,face='Symbol'),dict(h=16,cs=255),dict(h=1,face='Arial'),dict(h=-100,face='MS Sans Serif'),dict(h=16,un=1,face='MS Sans Serif')): f=F(**k); G.SelectObject(dc,f); look(str(k)); G.SelectObject(dc,G.GetStockObject(13)); G.DeleteObject(f)
f=F(-16,face='Arial',wt=700); G.GetObject(f,50,Out(50,show=lambda d:d[:24])); G.SelectObject(dc,f); G.GetCharABCWidths(dc,65,70,Out(36)); G.GetOutlineTextMetrics(dc,200,Out(200)); G.GetKerningPairs(dc,0,L(0)); G.GetKerningPairs(dc,101,Out(606)); G.SetTextJustification(dc,10,3); G.GetTextExtent(dc,T,len(T),ret='l'); G.SetTextJustification(dc,0,0); G.SetTextCharacterExtra(dc,2); G.GetTextExtent(dc,T,len(T),ret='l'); G.SetTextCharacterExtra(dc,0)
G.SelectObject(dc,G.GetStockObject(13))
for fl in (0x400,0x410,0x420,0x450,0xc00,0x440): U.DrawText(dc,'One two three four five\r\nsix &seven\teight',-1,IO(R(0,0,90,0)),fl,note='flags %x'%fl)
U.GetTabbedTextExtent(dc,'a\tbb\tccc',8,0,L(0),ret='l'); U.GetTabbedTextExtent(dc,'a\tbb\tccc',8,1,struct.pack('<h',30),ret='l'); U.GetTabbedTextExtent(dc,'a\tbb\tccc',8,3,struct.pack('<3h',10,50,90),ret='l')
bm=G.CreateBitmap(96,20,1,1,L(0)); G.SelectObject(dc,bm)
def shot(t): G.GetBitmapBits(bm,L(240),Out(240),ret='x',note=t); G.PatBlt(dc,0,0,96,20,L(0xff0062))
G.PatBlt(dc,0,0,96,20,L(0xff0062)); G.TextOut(dc,2,2,'System aA',9); shot('TextOut'); G.ExtTextOut(dc,2,2,6,R(10,1,60,14),'Clipped text',12,L(0)); shot('ExtTextOut'); G.ExtTextOut(dc,2,2,0,L(0),'abc',3,struct.pack('<3h',20,15,10)); shot('spaced'); G.SetTextAlign(dc,6); G.TextOut(dc,48,2,'centre',6); shot('centre'); G.SetTextAlign(dc,1); G.MoveTo(dc,5,3,ret='l'); G.TextOut(dc,0,0,'cp',2); G.GetCurrentPosition(dc,ret='l'); shot('current position'); G.SetTextAlign(dc,24); G.TextOut(dc,2,15,'base',4); shot('baseline'); G.SetTextAlign(dc,0); G.SetBkMode(dc,1); G.TextOut(dc,2,2,'clear',5); shot('transparent'); U.DrawText(dc,'a&bc de',-1,R(0,0,96,20),0x25); shot('DrawText'); U.TabbedTextOut(dc,0,0,'a\tb',3,1,struct.pack('<h',40),0,ret='l'); shot('tabs')
f=F(-11,face='MS Sans Serif',un=1); G.SelectObject(dc,f); G.TextOut(dc,2,2,'Underline',9); shot('underline')
f=F(-11,face='MS Sans Serif',wt=700,it=1); G.SelectObject(dc,f); G.TextOut(dc,2,2,'Bold ital',9); shot('bold italic')
