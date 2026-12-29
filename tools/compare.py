# compare.py folder : differences between X-old/N.ppm and X-new/N.ppm, as numbers and as one sheet
import collections,glob,os,subprocess,sys
def rd(p):
    b=open(p,'rb').read(); h,s,m,d=b.split(b'\n',1)[0],0,0,0; f=b.split(None,4); w,hh=int(f[1]),int(f[2]); return w,hh,b[-w*hh*3:]
D=sys.argv[1]; out=[]; rows=[]; T={}; P=[]
for o in sorted(glob.glob(D+'/*-old/s')):
    n=os.path.basename(os.path.dirname(o))[:-4]; shots=[l.split('/')[-1].strip() for l in open(o) if l.startswith('shot')]
    for s in shots:
        a,b=D+'/%s-old/%s'%(n,s),D+'/%s-new/%s'%(n,s)
        if not(os.path.exists(a) and os.path.exists(b)): out.append('%s %s MISSING'%(n,s)); continue
        w,h,x=rd(a); w2,h2,y=rd(b); px=[x[i*3:i*3+3] for i in range(w*h)]; py=[y[i*3:i*3+3] for i in range(w*h)]
        for u,v in zip(px,py): T.setdefault(u,collections.Counter())[v]+=1
        P.append((n,s,w,h,px,py)); rows.append((a,b))
# the two drivers have different shades of the same 16 colours: pair each with the one that is most often in its place
M={u:k.most_common(1)[0][0] for u,k in T.items()}
for u,v in M.items(): out.append('shade %s is %s'%(tuple(u),tuple(v)))
for n,s,w,h,px,py in P:
        near=[i for i in range(w*h) if M[px[i]]!=py[i]]
        box=(min(i%w for i in near),min(i//w for i in near),max(i%w for i in near),max(i//w for i in near)) if near else ''
        out.append('%-6s %s different %6d of %d %s'%(n,s,len(near),w*h,box))
        m=bytearray(w*h*3)
        for i in near: m[i*3]=255
        open(D+'/%s-new/%s.diff.ppm'%(n,s),'wb').write(b'P6 %d %d 255\n'%(w,h)+m)
open('build/compare.txt','w').write('\n'.join(out)+'\n'); print('\n'.join(out))
c=[]; f=''
for i,(a,b) in enumerate(rows): c+=['-i',a,'-i',b]; f+='[%d][%d]hstack[r%d];'%(2*i,2*i+1,i)
if rows: subprocess.run(['ffmpeg','-v','error','-y',*c,'-filter_complex',f+''.join('[r%d]'%i for i in range(len(rows)))+('vstack=inputs=%d'%len(rows) if len(rows)>1 else 'null')+',scale=1280:-1','-frames:v','1','build/compare.png'])
