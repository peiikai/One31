import struct,sys
b=open('build/mem.bin','rb').read(); base=int(sys.argv[1],16) if len(sys.argv)>1 else 0x200000
for a in range(base,base+0x28000,32):
    p,n,ad,sz=struct.unpack_from('<4I',b,a); h,o,l,f,hx=struct.unpack_from('<HHBBH',b,a+16)
    if ad and sz and (h or o or l): print('%x prev %x next %x addr %x size %x h %x own %x lock %x fl %x'%(a,p,n,ad,sz,h,o,l,f))
