import sys,zlib,struct
b=open(sys.argv[1],'rb').read(); h=b.split(b'\n',1)[0].split(); w,g=int(h[1]),int(h[2]); d=b[b.index(b'\n')+1:]
k=lambda t,x:struct.pack('>I',len(x))+t+x+struct.pack('>I',zlib.crc32(t+x))
open(sys.argv[2],'wb').write(b'\x89PNG\r\n\x1a\n'+k(b'IHDR',struct.pack('>2I5B',w,g,8,2,0,0,0))+k(b'IDAT',zlib.compress(b''.join(b'\0'+d[y*w*3:(y+1)*w*3] for y in range(g))))+k(b'IEND',b''))
