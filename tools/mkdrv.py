# mkdrv.py source.s out.drv MODULE "description" NAME=ordinal... [RES:file.drv] : a 16-bit Windows driver with one code segment.
# Labels imp_MODULE_ordinal_x mark calls of Windows functions, OWN:file.py brings our own resources. A second RES: file gives the default sizes and colours. RES: takes the resources (cursors, icons, button pictures) of a driver on the user's own disks, so the result must not be passed on.
import sys,struct,subprocess,os,tempfile
src,out,mod,desc=sys.argv[1:5]; exp={k:int(v) for k,v in(a.split('=') for a in sys.argv[5:] if '=' in a)}; rsrc=[a[4:] for a in sys.argv[5:] if a[:4]=='RES:']
o=tempfile.mktemp('.o'); subprocess.check_call(['clang','-target','i386-unknown-linux-gnu','-c',src,'-o',o]); e=open(o,'rb').read(); os.remove(o)
shoff,=struct.unpack_from('<I',e,32); num,strx=struct.unpack_from('<HH',e,48); S=[struct.unpack_from('<10I',e,shoff+i*40) for i in range(num)]
nm=lambda s,x:e[S[s][4]+x:e.index(b'\0',S[s][4]+x)].decode(); sec={nm(strx,s[0]):i for i,s in enumerate(S)}
t=S[sec['.text']]; code=e[t[4]:t[4]+t[5]]; y=S[sec['.symtab']]; sym={}
for i in range(y[5]//16): n,v,_,_,_,_=struct.unpack_from('<IIIBBH',e,y[4]+i*16); sym[nm(y[6],n)]=v
if '.rel.text' in sec: # offsets of labels in our one segment
    code=bytearray(code); r=S[sec['.rel.text']]
    for i in range(r[5]//8):
        at,inf=struct.unpack_from('<II',e,r[4]+i*8); assert inf&255==20,'only 16 bit offsets'; n,v,_,_,_,sx=struct.unpack_from('<IIIBBH',e,y[4]+(inf>>8)*16); assert sx,'unknown label '+nm(y[6],n)
        struct.pack_into('<H',code,at,struct.unpack_from('<H',code,at)[0]+v&0xffff)
imps=sorted((v,*k.split('_')[1:3]) for k,v in sym.items() if k.startswith('imp_')); mods=sorted({m for _,m,_ in imps}) # labels imp_MODULE_ordinal_number
name=lambda s,k:bytes([len(s)])+s.encode()+struct.pack('<H',k)
res=name(mod,0)+(name('WEP',exp['WEP']) if 'WEP' in exp else b'')+b'\0'; non=name(desc,0)+b''.join(name(k,v) for k,v in exp.items() if k!='WEP')+b'\0'
by={v:k for k,v in exp.items()}; ent=b''; i=1
while i<=max(by):
    if i in by: ent+=struct.pack('<BBBH',1,1,1,sym[by[i]])
    else: ent+=b'\1\0'
    i+=1
ent+=b'\0'; ne=0x80; seg=0x40; rtab=b''; blobs=[]
own=[a[4:] for a in sys.argv[5:] if a[:4]=='OWN:'] # a Python file with our own resources
if own:
    import runpy; rl=runpy.run_path(own[0])['resources']; rtab=bytearray(struct.pack('<H',4))
    for t in sorted({t for t,_,_ in rl}):
        l=[x for x in rl if x[0]==t]; rtab+=struct.pack('<HHI',t|0x8000,len(l),0)
        for _,i,d in l: d=d.ljust((len(d)+15)&~15,b'\0'); blobs.append((len(rtab),d)); rtab+=struct.pack('<6H',0,len(d)>>4,0x1c30,i|0x8000,0,0)
    rtab+=b'\0\0'
if rsrc:
    v=open(rsrc[0],'rb').read(); vn=struct.unpack_from('<I',v,60)[0]; r0=vn+struct.unpack_from('<H',v,vn+36)[0]; r1=vn+struct.unpack_from('<H',v,vn+38)[0]; rtab=bytearray(v[r0:r1]); sh=rtab[0]; assert sh==4; q=2
    ents={}; k=q
    while struct.unpack_from('<H',rtab,k)[0]:
        t,n=struct.unpack_from('<HH',rtab,k); k+=8
        for _ in range(n): ents[t,struct.unpack_from('<H',rtab,k+6)[0]]=k; k+=12
    # this driver has two sets of pictures; the one for small fonts is numbered 2000 higher. Put it first
    for (t,i),k in ents.items():
        w=ents.get((t,(i+2000&0x7fff)|0x8000))
        if w and (t==0x8002 or not t&0x8000): rtab[k:k+4],rtab[w:w+4]=rtab[w:w+4],rtab[k:k+4]
    while struct.unpack_from('<H',rtab,q)[0]:
        n=struct.unpack_from('<H',rtab,q+2)[0]; q+=8
        for _ in range(n): o,l=struct.unpack_from('<HH',rtab,q); blobs.append((q,v[o<<sh:(o+l)<<sh])); q+=12
if len(rsrc)>1: # default sizes and colours from a second driver
    v=open(rsrc[1],'rb').read(); vn=struct.unpack_from('<I',v,60)[0]; r2=vn+struct.unpack_from('<H',v,vn+36)[0]; k=r2+2; sh=v[r2]; cfg=None
    while struct.unpack_from('<H',v,k)[0]:
        t,n=struct.unpack_from('<HH',v,k); k+=8
        for _ in range(n):
            o,l,_f,i=struct.unpack_from('<4H',v,k); k+=12
            if not t&0x8000 and i==0x8001 and l<<sh==112: cfg=v[o<<sh:(o+l)<<sh]
    q0=[k for (t,i),k in ents.items() if not t&0x8000 and i==0x8001][0]; blobs=[(q,cfg if q==q0 else x) for q,x in blobs]; assert cfg
rs=seg+8+len(rtab); mr=rs+len(res); im=mr+2*len(mods); imt=b'\0'; mrt=b''
for m in mods: mrt+=struct.pack('<H',len(imt)); imt+=bytes([len(m)])+m.encode()
en=im+len(imt); nr=ne+en+len(ent); data=(nr+len(non)+15)&~15
h=struct.pack('<2sBBHHIHHHHHHHHHHHHHHHHIHHHBBHHHH',b'NE',5,10,en,len(ent),0,0x8300,0,0,0,0,0,0,0,1,len(mods),len(non),seg,seg+8,rs,mr,im,nr,0,4,len(blobs),2,0,0,0,0,0x30a); assert len(h)==64,len(h)
mz=struct.pack('<14H',0x5a4d,0x80,1,0,4,0,0xffff,0,0xb8,0,0,0,0x40,0).ljust(60,b'\0')+struct.pack('<I',ne)
rel=struct.pack('<H',len(imps))+b''.join(struct.pack('<BBHHH',3,1,v,mods.index(m)+1,int(o)) for v,m,o in imps) if imps else b''; size=len(code); code=bytes(code)+rel
at=data+((len(code)+15)&~15)
for q,x in blobs: struct.pack_into('<H',rtab,q,at>>4); at+=len(x)
b=(mz.ljust(ne,b'\0')+h+struct.pack('<4H',data>>4,size,0x140 if rel else 0x40,size)+bytes(rtab)+res+mrt+imt+ent+non).ljust(data,b'\0')+code
if blobs: b=b.ljust((len(b)+15)&~15,b'\0')+b''.join(x for _,x in blobs)
open(out,'wb').write(b); print(out,len(b),'bytes')
