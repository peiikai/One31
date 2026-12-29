# dis.py file fileoff len org [start] : 16-bit disassembly via clang/objdump
import sys,subprocess,os,re
f,o,l,org=sys.argv[1],int(sys.argv[2],16),int(sys.argv[3],16),int(sys.argv[4],16)
d=open(f,'rb').read()[o:o+l]; t=os.path.join(os.path.dirname(os.path.abspath(__file__)),'w')
open(t+'/d.bin','wb').write(d); open(t+'/d.s','w').write('.code16\n.globl s\ns:\n.incbin "%s/d.bin"\n'%t)
subprocess.check_call(['clang','-target','i386-unknown-linux-gnu','-c',t+'/d.s','-o',t+'/d.o'])
r=subprocess.run(['xcrun','objdump','-d','--triple=i386-unknown-linux-code16','--x86-asm-syntax=intel','--adjust-vma=0x%x'%org,t+'/d.o'],capture_output=True,text=True)
sys.stdout.write(r.stdout or r.stderr)
