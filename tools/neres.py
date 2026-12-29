# lists the resources of an NE file; neres.py file [type name out] extracts one
import sys,struct
def res(p):
    b=open(p,'rb').read(); n=struct.unpack_from('<I',b,60)[0]; r=n+struct.unpack_from('<H',b,n+36)[0]; sh=struct.unpack_from('<H',b,r)[0]; q=r+2
    s=lambda x: x&0x7fff if x&0x8000 else b[r+x+1:r+x+1+b[r+x]].decode('latin1')
    while True:
        t,c=struct.unpack_from('<HH',b,q)
        if not t: return
        q+=8
        for i in range(c):
            o,l,f,i2=struct.unpack_from('<4H',b,q); yield s(t),s(i2),b[o<<sh:(o<<sh)+(l<<sh)]; q+=12
if __name__=='__main__':
    for t,i,d in res(sys.argv[1]):
        if len(sys.argv)<3: print(t,i,len(d))
        elif str(t)==sys.argv[2] and str(i)==sys.argv[3]: open(sys.argv[4],'wb').write(d)
