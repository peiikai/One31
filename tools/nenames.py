import sys,struct
b=open(sys.argv[1],'rb').read(); n=struct.unpack_from('<I',b,60)[0]; H=lambda o:struct.unpack_from('<H',b,n+o)[0]
def names(p):
    while b[p]: l=b[p]; yield b[p+1:p+1+l].decode('latin1'),struct.unpack_from('<H',b,p+1+l)[0]; p+=l+3
print('resident',list(names(n+H(38)))); print('nonresident',list(names(struct.unpack_from('<I',b,n+44)[0])))
# entry table
p=n+H(4); o=1
while b[p]:
    c,k=b[p],b[p+1]; p+=2
    if not k: o+=c; continue
    for _ in range(c):
        if k==255: print(o,'flags',b[p],'seg',b[p+3],'off %x'%struct.unpack_from('<H',b,p+4)); p+=6
        else: print(o,'flags',b[p],'seg',k,'off %x'%struct.unpack_from('<H',b,p+1)); p+=3
        o+=1
print('restable',H(36),H(38))
