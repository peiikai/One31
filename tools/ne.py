import sys,struct,os
def ne(p):
    b=open(p,'rb').read(); n=struct.unpack_from('<I',b,60)[0]
    if b[:2]!=b'MZ' or b[n:n+2]!=b'NE': print(os.path.basename(p),'not NE',b[n:n+2]); return
    H=lambda o:struct.unpack_from('<H',b,n+o)[0]
    segs=H(28);mods=H(30);st=n+H(34);mt=n+H(40);it=n+H(42);sh=H(50);nr=struct.unpack_from('<I',b,n+44)[0]
    print('==',os.path.basename(p),len(b),'flags %04x'%H(12),'auto',H(14),'heap',H(16),'stack',H(18),'CS:IP %04x:%04x SS:SP %04x:%04x'%(H(22),H(20),H(26),H(24)),'segs',segs,'os',b[n+54],'exp %04x'%H(62))
    print('  imports',[b[it+H2+1:it+H2+1+b[it+H2]].decode('latin1') for H2 in struct.unpack_from('<%dH'%mods,b,mt)])
    print('  desc',b[nr+1:nr+1+b[nr]].decode('latin1'))
    if '-s' in sys.argv:
        for i in range(segs):
            o,l,f,m=struct.unpack_from('<4H',b,st+i*8); print('  seg%d off %x len %x flags %04x min %x'%(i+1,o<<sh,l,f,m))
for p in sys.argv[1:]:
    if p!='-s': ne(p)
