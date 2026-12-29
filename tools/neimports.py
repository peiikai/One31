# which functions of KERNEL, USER, GDI ... programs import: neimports.py SYSTEMDIR file...
import sys,struct,os,collections
def exports(p):
    b=open(p,'rb').read(); n=struct.unpack_from('<I',b,60)[0]; H=lambda o:struct.unpack_from('<H',b,n+o)[0]; r={}
    for q in (n+H(38),struct.unpack_from('<I',b,n+44)[0]):
        while b[q]: l=b[q]; r.setdefault(struct.unpack_from('<H',b,q+1+l)[0],b[q+1:q+1+l].decode('latin1')); q+=l+3
    return r
def imports(p):
    b=open(p,'rb').read(); n=struct.unpack_from('<I',b,60)[0]; H=lambda o:struct.unpack_from('<H',b,n+o)[0]; out=set()
    if b[n:n+2]!=b'NE': return out
    it=n+H(42); nm=lambda o:b[it+o+1:it+o+1+b[it+o]].decode('latin1'); mods=[nm(x) for x in struct.unpack_from('<%dH'%H(30),b,n+H(40))]
    for i in range(H(28)):
        o,l,f,m=struct.unpack_from('<4H',b,n+H(34)+i*8); l=l or 65536
        if f&0x100 and o:
            q=(o<<H(50))+l; c=struct.unpack_from('<H',b,q)[0]
            for k in range(c):
                t,fl,s,a,d=struct.unpack_from('<BBHHH',b,q+2+k*8)
                if fl&3==1: out.add((mods[a-1],d))
                elif fl&3==2: out.add((mods[a-1],nm(d)))
    return out
if __name__=='__main__':
    d=sys.argv[1]; mf={'KERNEL':'KRNL386.EXE','USER':'USER.EXE','GDI':'GDI.EXE'}; ex={}; use=collections.defaultdict(lambda:collections.defaultdict(set))
    for p in sys.argv[2:]:
        for m,o in imports(p):
            if m not in ex:
                f=None
                for e in ([mf[m]] if m in mf else [m+x for x in('.DLL','.DRV','.EXE')]):
                    if os.path.exists(d+'/'+e): f=d+'/'+e; break
                ex[m]=exports(f) if f else {}
            use[m][ex[m].get(o,o) if isinstance(o,int) else o].add(os.path.basename(p).split('.')[0])
    for m in use:
        print('==',m,len(use[m])); print(', '.join('%s:%d'%(k,len(v)) for k,v in sorted(use[m].items(),key=lambda x:(-len(x[1]),str(x[0])))))
