# mkexe.py source.S out.exe [MODULE description] : a Windows 3.1 program with one code and one (empty) data segment; prints the offsets of its global labels
import sys,struct,subprocess,os,tempfile
def build(src,out,mod="PROBE",desc="Asks Windows questions"):
    o=tempfile.mktemp('.o'); subprocess.check_call(['clang','-target','i386-unknown-linux-gnu','-c',src,'-o',o]); e=open(o,'rb').read(); os.remove(o)
    U=struct.unpack_from; shoff,=U('<I',e,32); num,strx=U('<HH',e,48); S=[U('<10I',e,shoff+i*40) for i in range(num)]
    nm=lambda s,x:e[S[s][4]+x:e.index(b'\0',S[s][4]+x)].decode(); sec={nm(strx,s[0]):i for i,s in enumerate(S)}
    t=S[sec['.text']]; code=bytearray(e[t[4]:t[4]+t[5]]); y=S[sec['.symtab']]; sym={}; glob={}
    Y=[U('<IIIBBH',e,y[4]+i*16) for i in range(y[5]//16)]
    for n,v,_,info,_,sx in Y:
        sym[nm(y[6],n)]=v
        if info>>4==1 and sx: glob[nm(y[6],n)]=v
    if '.rel.text' in sec:
        r=S[sec['.rel.text']]
        for i in range(r[5]//8):
            at,inf=U('<II',e,r[4]+i*8); n,v,_,_,_,sx=Y[inf>>8]; assert sx,'unknown label '+nm(y[6],n); k=inf&255
            if k==20: struct.pack_into('<H',code,at,U('<H',code,at)[0]+v&0xffff)
            elif k==21: struct.pack_into('<H',code,at,U('<H',code,at)[0]+v-at&0xffff)
            else: raise SystemExit('relocation %d'%k)
    imps=sorted((v,*k.split('_')[1:3]) for k,v in sym.items() if k.startswith('imp_')); mods=sorted({m for _,m,_ in imps})
    name=lambda s,k:bytes([len(s)])+s.encode()+struct.pack('<H',k)
    res=name(mod,0)+b'\0'; non=name(desc,0)+b'\0'; ne=0x80; seg=0x40; rs=seg+16; mr=rs+len(res); im=mr+2*len(mods); imt=b'\0'; mrt=b''
    for m in mods: mrt+=struct.pack('<H',len(imt)); imt+=bytes([len(m)])+m.encode()
    en=im+len(imt); ent=b'\0'; nr=ne+en+len(ent); data=(nr+len(non)+15)&~15
    rel=struct.pack('<H',len(imps))+b''.join(struct.pack('<BBHHH',3,1,v,mods.index(m)+1,int(o)) for v,m,o in imps); size=len(code); body=bytes(code)+rel; d2=data+((len(body)+15)&~15)
    h=struct.pack('<2sBBHHIHHHHHHHHHHHHHHHHIHHHBBHHHH',b'NE',5,10,en,len(ent),0,0x0302,2,4096,8192,glob['start'],1,0,2,2,len(mods),len(non),seg,rs,rs,mr,im,nr,0,4,0,2,0,0,0,0,0x30a); assert len(h)==64
    mz=struct.pack('<14H',0x5a4d,0x80,1,0,4,0,0xffff,0,0xb8,0,0,0,0x40,0).ljust(60,b'\0')+struct.pack('<I',ne)
    b=(mz.ljust(ne,b'\0')+h+struct.pack('<8H',data>>4,size,0x150,size,d2>>4,16,0x51,0x2400)+res+mrt+imt+ent+non).ljust(data,b'\0')+body
    open(out,'wb').write(b.ljust(d2,b'\0')+bytes(16)); return glob
if __name__=="__main__": print(build(*sys.argv[1:]))
