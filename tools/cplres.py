# The icon and the two dialogs of W31DISP.CPL as (type, number, data).
import struct
pal=[(0,0,0),(128,0,0),(0,128,0),(128,128,0),(0,0,128),(128,0,128),(0,128,128),(128,128,128),(192,192,192),(255,0,0),(0,255,0),(255,255,0),(0,0,255),(255,0,255),(0,255,255),(255,255,255)]
g=[[None]*32 for _ in range(32)]
def box(x0,y0,x1,y1,c):
    for y in range(y0,y1+1):
        for x in range(x0,x1+1): g[y][x]=c
box(1,3,30,23,0); box(2,4,29,22,8); box(2,4,29,4,15); box(2,4,2,22,15); box(3,22,29,22,7); box(29,5,29,22,7) # case
box(4,6,27,20,0)
for i,c in enumerate((15,11,14,10,13,9,12)): box(5+i*3+(i>3),7,7+i*3+(i>2),15,c)
for x in range(5,27): box(x,16,x,19,[0,7,8,15][(x-5)*4//22])
box(12,24,19,25,0); box(13,24,18,25,7); box(7,26,24,29,0); box(8,27,23,28,8); box(8,27,23,27,15) # foot
xor=b''.join(bytes((g[y][x] or 0)<<4|(g[y][x+1] or 0) for x in range(0,32,2)) for y in range(31,-1,-1))
mask=b''.join(int(''.join('1' if g[y][x] is None else '0' for x in range(32)),2).to_bytes(4,'big') for y in range(31,-1,-1))
dib=struct.pack('<IiiHHIIiiII',40,32,64,1,4,0,len(xor)+len(mask),0,0,0,0)+b''.join(bytes((b,gg,r,0)) for r,gg,b in pal)+xor+mask
group=struct.pack('<3H4B2HIH',0,1,1,32,32,16,0,1,4,len(dib),1)
B,S,C=0x80,0x82,0x85; V=0x50000000; TAB=0x10000; GRP=0x20000
def dlg(w,h,title,items):
    d=struct.pack('<IB4H',0x90c800c0,len(items),30,30,w,h)+b'\0\0'+title.encode()+b'\0'+struct.pack('<H',8)+b'MS Sans Serif\0'  # popup, visible, caption, menu, modal frame, own font
    for c,x,y,cx,cy,i,st,t in items: d+=struct.pack('<5HIB',x,y,cx,cy,i,V|st,c)+t.encode()+b'\0\0'
    return d
main=dlg(196,112,'Display',[
    (S,8,10,44,8,0xffff,0,'&Screen size:'),(C,54,8,134,100,100,0x200003|TAB,''),
    (B,8,28,124,40,0xffff,7,'Colors'),(B,16,40,100,10,101,9|TAB|GRP,'&256 colors'),(B,16,52,108,10,102,9,'&Millions of colors (24 bit)'),
    (B,140,32,48,14,1,1|TAB|GRP,'OK'),(B,140,50,48,14,2,TAB,'Cancel'),
    (S,8,76,180,28,0xffff,GRP,'The new settings are used the next time Windows starts. A screen as large as the Mac\'s fills it completely.')])
ask=dlg(190,62,'Display',[
    (S,8,8,174,28,0xffff,0,'Restart Windows now to use the new settings? Save your work in other programs first.'),
    (B,34,42,58,14,1,1|TAB|GRP,'&Restart Now'),(B,98,42,58,14,2,TAB,'&Later')])
resources=[(3,1,dib),(5,1,main),(5,2,ask),(14,1,group)]
