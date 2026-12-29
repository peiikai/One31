# colour pictures through GetDIBits, 24 bits a dot
sc=U.GetDC(0); dc=G.CreateCompatibleDC(sc); W_,H_=24,12; bm=G.CreateCompatibleBitmap(sc,W_,H_); G.SelectObject(dc,bm); n=W_*3*H_
bi=lambda w,h,bpp,comp=0,used=0,size=0: struct.pack('<IiiHHIIiiII',40,w,h,1,bpp,comp,size,0,0,used,0)
def shot(t): G.GetDIBits(dc,bm,0,H_,Out(n),bi(W_,H_,24),0,note=t); G.PatBlt(dc,0,0,W_,H_,L(0xff0062))
G.PatBlt(dc,0,0,W_,H_,L(0xff0062)); G.GetObject(bm,14,Out(14,show=lambda d:d[:6]+d[8:9]))
b=G.CreateSolidBrush(rgb(200,100,50)); G.SelectObject(dc,b); G.PatBlt(dc,2,2,10,8,L(0xf00021)); shot('brush'); G.PatBlt(dc,2,2,10,8,L(0x5a0049)); shot('invert'); p=G.CreatePen(0,1,rgb(0,0,255)); G.SelectObject(dc,p); G.Rectangle(dc,1,1,20,10); shot('box'); G.SetROP2(dc,7); G.Rectangle(dc,1,1,20,10); shot('xor box'); G.SetROP2(dc,13)
m=G.CreateBitmap(16,8,1,1,bytes([0xf0,0x0f,0xaa,0x55]*4)); d2=G.CreateCompatibleDC(sc); G.SelectObject(d2,m); G.SetTextColor(dc,rgb(255,0,0),ret='l'); G.SetBkColor(dc,rgb(0,255,0),ret='l'); G.BitBlt(dc,2,2,16,8,d2,0,0,L(0xcc0020)); G.BitBlt(d2,0,0,16,8,dc,2,2,L(0xcc0020)); G.GetBitmapBits(m,L(16),Out(16),ret='x'); shot('mono to colour'); G.SetTextColor(dc,L(0),ret='l'); G.SetBkColor(dc,rgb(255,255,255),ret='l')
pal2=bytes([0,0,0,0,255,255,0,0]); d1=bytes([0xaa,0xf0,0,0]*8); G.SetDIBitsToDevice(dc,2,1,16,8,0,0,0,8,d1,bi(16,8,1)+pal2,0); shot('1 bit DIB')
pal16=b''.join(bytes([i*16,255-i*16,i*8,0]) for i in range(16)); d4=bytes((i*7+j*19)&255 for j in range(8) for i in range(8)); G.SetDIBitsToDevice(dc,0,0,16,8,0,0,0,8,d4,bi(16,8,4)+pal16,0); shot('4 bit DIB'); G.SetDIBitsToDevice(dc,3,2,10,5,2,1,0,8,d4,bi(16,8,4)+pal16,0); shot('4 bit DIB part'); G.SetDIBitsToDevice(dc,3,2,16,8,0,0,2,3,d4,bi(16,8,4)+pal16,0); shot('4 bit DIB band')
rle=bytes([5,1,3,2,0,3,1,2,3,0,0,0,4,3,0,2,2,1,6,2,0,0,0,1]); pal8=b''.join(bytes([i*60&255,i*30&255,i*90&255,0]) for i in range(16)); G.SetDIBitsToDevice(dc,0,0,16,8,0,0,0,8,rle,bi(16,8,8,1,16,len(rle))+pal8,0); shot('RLE8')
rle4=bytes([5,0x12,3,0x20,0,5,0x12,0x34,0x50,0,0,0,4,0x31,0,1]); G.SetDIBitsToDevice(dc,0,0,16,8,0,0,0,8,rle4,bi(16,8,4,2,16,len(rle4))+pal16,0); shot('RLE4')
d24=bytes((i*5)&255 for i in range(48*8)); G.StretchDIBits(dc,0,0,24,12,0,0,16,8,d24,bi(16,8,24),0,L(0xcc0020)); shot('stretch 24'); G.StretchDIBits(dc,0,0,7,5,0,0,16,8,d24,bi(16,8,24),0,L(0xcc0020)); shot('shrink 24'); G.StretchDIBits(dc,0,0,16,8,0,0,16,8,d24,bi(16,8,24),0,L(0x660046)); shot('xor 24'); G.SetDIBits(dc,bm,2,5,d24,bi(24,8,24),0); shot('SetDIBits')
core=struct.pack('<IHHHH',12,16,8,1,4)+b''.join(bytes([i*16,i*8,255-i*16]) for i in range(16)); G.SetDIBitsToDevice(dc,0,0,16,8,0,0,0,8,d4,core,0); shot('OS/2 DIB')
nb=G.CreateDIBitmap(sc,bi(16,8,4),L(4),d4,bi(16,8,4)+pal16,0); G.SelectObject(d2,nb); G.BitBlt(dc,1,1,16,8,d2,0,0,L(0xcc0020)); shot('CreateDIBitmap')
G.PatBlt(dc,0,0,8,8,L(0x42)); h=IO(bi(0,0,0)); G.GetDIBits(dc,bm,0,0,L(0),IO(struct.pack('<IiiHHIIiiII',40,0,0,0,0,0,0,0,0,0,0)),0); G.GetDIBits(dc,bm,0,12,L(0),IO(bi(24,12,8)+bytes(1024),show=lambda d:d[:40]),0); G.GetDIBits(dc,bm,0,12,Out(48*3),IO(bi(24,12,1)+bytes(8)),0); G.GetDIBits(dc,bm,0,12,Out(12*12),IO(bi(24,12,4)+bytes(64)),0); G.GetDIBits(dc,bm,3,4,Out(12*12),IO(bi(24,12,4)+bytes(64)),0)
pb=G.CreateDIBPatternBrush; 
for h in (0,3): hb=G.CreateHatchBrush(h,rgb(255,0,0)); G.SelectObject(dc,hb); G.SetBkColor(dc,rgb(0,0,255),ret='l'); G.PatBlt(dc,0,0,24,12,L(0xf00021)); shot('hatch opaque'); G.SetBkMode(dc,1); G.PatBlt(dc,0,0,24,12,L(0xf00021)); shot('hatch transparent'); G.Rectangle(dc,0,0,20,10); shot('hatch box transparent'); G.SetBkMode(dc,2)
for x,y,c in ((0,0,(255,255,0)),(23,11,(1,2,3)),(24,0,(1,1,1))): G.SetPixel(dc,x,y,rgb(*c),ret='l'); G.GetPixel(dc,x,y,ret='l')
shot('dots')
