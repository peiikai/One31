#!/usr/bin/env python3
# probe.py [-v] [group...] : makes the same Windows calls on Microsoft's core (build/one31) and on ours (build/one31core) and lists every
# difference. The calls are in calls/*.py, one file to a group. A crash loses only the rest of its group. -v shows equal results too.
#   K.lstrlen("abc")              integers are words, L(x) a long, text goes in as a pointer
#   h = G.CreateSolidBrush(L(255))   a result can be used in later calls: h (word), h.l (long)
#   U.GetClientRect(h, Out(8))    Out(n) and IO(bytes): memory that is compared after the call
#   U.RegisterClass(IO(S(...)))   S(...) a structure of words, L(), results, CB(), P() pointers
#   ret='w' compare the word (default), 'l' the long, 'b' only zero or not, 'h' a handle (same as b), 'x' nothing
import collections,hashlib,sys,os,struct,subprocess,shutil,re,concurrent.futures as cf
here=os.path.dirname(os.path.abspath(__file__)); root=os.path.dirname(os.path.dirname(here)); sys.path.insert(0,here); import mkexe
W=lambda x:struct.pack('<H',x&0xffff)
class L:
    def __init__(s,v): s.v=v
class CB:
    def __init__(s,n): s.n=n
class Inst: pass
inst=Inst()
class Var:
    def __init__(s,g,name,n,at): s.g=g; s.name=name; s.n=n; s.at=at; s.slot=0
    @property
    def k(s):                              # a place to keep the result, given out when it is first used
        if not s.slot:
            s.slot=s.g.var; s.g.var+=2; s.g.b[s.at]=s.slot
            if s.slot>253: raise SystemExit(s.g.name+': too many results kept, split the group')
        return s.slot
    l=property(lambda s:VarL(s))
class VarL:
    def __init__(s,v): s.v=v
class P:                                   # a pointer to memory of the tests
    def __init__(s,v): s.v=v
class Out:
    def __init__(s,n,show=None): s.n=n; s.data=None; s.show=show; s.at=None
class IO(Out):
    def __init__(s,data,show=None): s.data=data; s.n=None; s.show=show; s.at=None
class In(IO): pass                         # memory with results in it that is not compared
class S(list):
    def __init__(s,*a): super().__init__(a)
class Group:
    def __init__(g,name): g.name=name; g.b=bytearray(); g.at=2; g.var=1; g.exp=[]; g.labels=mkexe_labels
    def arena(g,n):
        g.at=(g.at+1)&~1; a=g.at; g.at+=n
        if g.at>0xffe0: raise SystemExit(g.name+': too much memory, split the group')
        return a
    def fill(g,d):
        a=g.arena(len(d)); g.b+=b'\2'+W(a)+W(len(d))+d; return a
    def words(g,x):                        # a value as (kind, word) pairs, low word first
        if isinstance(x,bool): return [(0,int(x))]
        if isinstance(x,int): return [(0,x)]
        if isinstance(x,L): return [(0,x.v),(0,x.v>>16)]
        if isinstance(x,Var): return [(1,x.k)]
        if isinstance(x,VarL): return [(1,x.v.k),(1,x.v.k+1)]
        if isinstance(x,CB): return [(0,g.labels[x.n]),(3,0)]
        if isinstance(x,Inst): return [(4,0)]
        if isinstance(x,P): return g.words(x.v)
        if isinstance(x,str): x=x.encode('latin1')+b'\0'
        if isinstance(x,(bytes,bytearray)): return [(0,g.fill(bytes(x))),(2,0)]
        if isinstance(x,S): x=In(x)
        if isinstance(x,Out):
            if x.at is None:
                if x.data is None: x.at=g.fill(b'\xee'*min(x.n,4096)) if x.n<=4096 else g.arena(x.n)
                else: x.at,x.n=g.struct(x.data)
            return [(0,x.at),(2,0)]
        raise TypeError(x)
    def struct(g,d):
        if not isinstance(d,S): return g.fill(bytes(d)),len(d)
        p=[]
        for v in d: p+=[('raw',v)] if isinstance(v,(bytes,bytearray)) else g.words(v)
        raw=b''.join(v if k=='raw' else W(v if k==0 else 0) for k,v in p); a=g.fill(raw); o=a
        for k,v in p:
            if k=='raw': o+=len(v); continue
            if k: g.b+=b'\5'+W(o)+bytes([k])+W(v)
            o+=2
        return a,len(raw)
    def call(g,mod,fn,args,ret=None,note=''):
        ret=ret or ('x' if fn in VOID else 'b' if fn in BOOL else 'h' if fn in HANDLE else 'w')
        w=[]; dumps=[]
        for a in args:
            w+=reversed(g.words(a))
            if isinstance(a,Out) and not isinstance(a,In): dumps.append(a)
        g.b+=b'\1'+mod.encode()+b'\0'+fn.encode()+b'\0'+bytes([len(w)])+b''.join(bytes([a])+W(b) for a,b in w)+b'\0'; at=len(g.b)-1
        text='%s(%s)%s'%(fn,', '.join(map(show,args)),' '+note if note else ''); n=len(g.exp); g.exp.append(('C',text,ret,n))
        for d in dumps: g.b+=b'\3'+W(d.at)+W(d.n); g.exp.append(('D',text,d.show,d.n))
        return Var(g,fn,n,at)
    def dump(g,o,text='memory'): g.b+=b'\3'+W(o.at)+W(o.n); g.exp.append(('D',text,o.show,o.n))
    def pump(g,n=200): g.b+=b'\4'+W(n)
    def log(g,text,only=None): g.b+=b'\7'; g.exp.append(('L',text,only,0))
    def word(g,o,off,name='word'):         # a word of memory as a result
        g.b+=b'\6'+W(o.at+off)+b'\0'; return Var(g,name,len(g.exp),len(g.b)-1)
def show(a):
    if isinstance(a,int): return str(a) if -10<a<1000 else hex(a)
    if isinstance(a,L): return hex(a.v)+'l' if abs(a.v)>999 else '%dl'%a.v
    if isinstance(a,str): return '"%s"'%a[:40]
    if isinstance(a,Var): return a.name+'#%d'%a.n
    if isinstance(a,VarL): return show(a.v)+'.l'
    if isinstance(a,CB): return a.n
    if isinstance(a,P): return show(a.v)
    if isinstance(a,Out): return 'out%d'%(a.n or 0) if a.data is None else 'io'
    if isinstance(a,(bytes,bytearray)): return '%d bytes'%len(a)
    return 'inst'
class Mod:
    def __init__(s,g,m): s.g=g; s.m=m
    def __getattr__(s,fn): return lambda *a,**k: s.g.call(s.m,fn,a,**k)
MSGS={int(b,16):a for a,b in (l.split() for l in open(here+'/messages.txt'))}
def load(name):
    g=Group(name); ns=dict(g=g,R=lambda *a:struct.pack('<%dh'%len(a),*a),pt=lambda x,y:L((x&0xffff)|(y&0xffff)<<16),rgb=lambda r,g_,b:L(r|g_<<8|b<<16),K=Mod(g,'KERNEL'),U=Mod(g,'USER'),G=Mod(g,'GDI'),L=L,CB=CB,S=S,P=P,Out=Out,IO=IO,In=In,inst=inst,W=W,struct=struct,Mod=lambda m:Mod(g,m))
    exec(compile(open(here+'/calls/%s.py'%name).read(),name+'.py','exec'),ns); g.b+=b'\0'
    g.vga=ns.get('VGA',False)
    if len(g.b)>0xfff0: raise SystemExit(name+': too many calls, split the group')
    return g
def run(g,which):
    d=root+'/build/probe/%s-%s'%(g.name,which); shutil.rmtree(d,ignore_errors=True); subprocess.check_call(['cp','-cR',base,d]); shutil.copy(exe,d+'/PROBE.EXE'); open(d+'/CALLS.BIN','wb').write(g.b); log=open(d+'.log','w')
    env=dict(os.environ,MUTE='1')
    if which=='ms':
        p=d+'/WINDOWS/SYSTEM.INI'; b=open(p,'rb').read(); open(p,'wb').write(re.sub(rb'(?mi)^shell=[^\r\n]*',rb'shell=c:\\probe.exe',b)); env.update(SCREEN='1024x768',COLORS='millions')
        if g.vga: b=open(p,'rb').read(); open(p,'wb').write(re.sub(rb'(?mi)^display.drv=[^\r\n]*',b'display.drv=vga.drv',b)); env.update(SCREEN='640x480'); del env['COLORS'] # shapes: Microsoft's own driver, W31DISP is ours
        cmd=[root+'/build/one31',d,'6000']
    else: open(d+'.txt','w').write('run C:\\PROBE.EXE\nwait %d\nquit\n'%(1500 if g.name in SLOW else 700)); env.update(SIZE='1024x768',LIMIT='25',SCRIPT=d+'.txt',SHOTS=d); cmd=[root+'/build/one31core',d]
    try: subprocess.run(cmd,env=env,stdout=log,stderr=log,timeout=60)
    except subprocess.TimeoutExpired: pass
    try: b=open(d+'/RESULT.BIN','rb').read()
    except OSError: b=b''
    shutil.rmtree(d,ignore_errors=True); return b
SLOW=()
BOOL=set('IsCharAlpha IsCharAlphaNumeric IsCharUpper IsCharLower RectInRegion RectVisible ShowWindow EnableWindow PostMessage FlashWindow GetClassInfo EnableScrollBar'.split())
VOID=set('''SetRect SetRectEmpty CopyRect OffsetRect InflateRect IntersectRect AdjustWindowRect AdjustWindowRectEx ReleaseCapture MoveWindow UpdateWindow InvalidateRect ValidateRect InvalidateRgn ValidateRgn
 ClientToScreen ScreenToClient SetScrollPos_ SetScrollRange ShowScrollBar SetWindowText EndPaint BeginPaint_ SetCaretPos ShowCaret HideCaret DestroyCaret CreateCaret GetClientRect GetWindowRect DrawMenuBar ScrollWindow
 SetDlgItemText SetDlgItemInt CheckDlgButton CheckRadioButton GetScrollRange SetSysColors DrawFocusRect InvertRect FillRect FrameRect ShowOwnedPopups PostQuitMessage GetCursorPos GetCaretPos MapWindowPoints SetSysModalWindow'''.split())
HANDLE=set('''CreateWindow CreateWindowEx GetDC GetWindowDC CreateMenu CreatePopupMenu GetMenu GetSubMenu GetSystemMenu CreateSolidBrush CreatePen CreateHatchBrush CreatePatternBrush CreateBrushIndirect CreatePenIndirect CreateFont CreateFontIndirect
 CreateBitmap CreateBitmapIndirect CreateCompatibleBitmap CreateDIBitmap CreateCompatibleDC CreateDC CreateIC CreateRectRgn CreateRectRgnIndirect CreateEllipticRgn CreateRoundRectRgn CreatePolygonRgn CreatePalette GetStockObject SelectObject SelectPalette
 GetParent GetWindow GetDlgItem GetFocus SetFocus GetActiveWindow SetActiveWindow SetCapture GetCapture GetTopWindow GetNextWindow WindowFromPoint ChildWindowFromPoint LoadCursor LoadIcon SetCursor GetCursor FindWindow GetDesktopWindow SetParent
 GlobalAlloc GetNextDlgTabItem GetNextDlgGroupItem GetLastActivePopup CreateMetaFile CloseMetaFile CopyMetaFile CreateDiscardableBitmap CreateDIBPatternBrush SetClipboardData GetClipboardData GetClipboardOwner GetClipboardViewer BeginDeferWindowPos DeferWindowPos'''.split())
def parse(g,b):                            # the records of one run, with this run's handles by name
    out=[]; q=0; names={}
    for kind,text,a,n in g.exp:
        if q+8>len(b): out.append(None); break
        t,ax,dx,sp=struct.unpack_from('<4H',b,q); q+=8
        if kind=='C':
            if chr(t) not in 'CM': out.append(None); break
            if chr(t)=='M': out.append('NO SUCH FUNCTION'); continue
            v={'w':'%d'%ax if ax<10 else '%d (%04x)'%(ax,ax),'l':'%04x:%04x'%(dx,ax),'b':'yes' if ax else '0','h':'yes' if ax else '0','x':'-'}[a]
            if a=='h' and ax: names[ax]=text.split('(')[0]+'#%d'%n
            out.append(v+(' stack %d'%struct.unpack('<h',W(sp))[0] if sp else ''))
        elif kind=='D':
            d=b[q:q+ax]; q+=ax; out.append(a(d) if a else d)
        else:
            d=b[q:q+ax]; q+=ax; l=[]; i=0; nm=lambda w:names.get(w,'%x'%w) if w>255 else '%x'%w
            while i+2<=len(d):
                c,k=d[i],d[i+1]; w=struct.unpack_from('<%dH'%k,d,i+2)[::-1]; i+=2+2*k
                if c in(1,2):
                    m=MSGS.get(w[1],'%x'%w[1])
                    if a and m not in a or m=='GETTEXT': continue
                    ptr=m in PTR; l.append('%s %s %s,%s'%(nm(w[0]),m,'-' if m in HW else nm(w[2]),'-' if ptr else nm(w[3])+':'+nm(w[4])))
                else: l.append('cb%d '%c+' '.join(nm(x) for x in w))
            out.append(l)
    return out,q<len(b) and b[q]==0x45
PTR={'NCCREATE','CREATE','GETMINMAXINFO','NCCALCSIZE','WINDOWPOSCHANGING','WINDOWPOSCHANGED','SETTEXT','GETTEXT','MEASUREITEM','DRAWITEM','COMPAREITEM','DELETEITEM'}
HW={'ERASEBKGND','ICONERASEBKGND','NCPAINT','CTLCOLOR','ACTIVATEAPP'}
def vis(x): return x if isinstance(x,str) else 'nothing (stopped)' if x is None else x
def diff(g,a,b,v):
    A,ea=parse(g,a); B,eb=parse(g,b); n=bad=0; lines=[]; seen=collections.Counter()
    for i,(k,text,_,_) in enumerate(g.exp):
        x=A[i] if i<len(A) else None; y=B[i] if i<len(B) else None
        if x is None and y is None: lines.append('  both stop at '+text); bad+=1; break
        n+=1; same=x==y
        if not same:
            sig='%s: %s'%(g.name,' '.join(text.split())); seen[sig]+=1; key=hashlib.sha1(repr((sig,seen[sig],x if v!='strict' else 0,y)).encode()).hexdigest()[:10]
            if ACCEPT is not None: ACCEPT[key]=sig
            elif key in KNOWN: same=True; g.known=getattr(g,'known',0)+1
            if not same: bad+=1
        if not same or v:
            t='  '+('  ' if same else '! ')+text
            if isinstance(x,list) or isinstance(y,list):
                import difflib; x=x or []; y=y or []; lines.append(t); lines+=['        '+l for l in (difflib.unified_diff(x,y,'Microsoft','ours',lineterm='',n=1) if not same else x)]
            elif isinstance(x,bytes) and isinstance(y,bytes):
                o=next((j for j in range(min(len(x),len(y))) if x[j]!=y[j]),0); s=max(0,(o&~1)-8); s,z=(0,len(x)) if os.environ.get('FULL') else (s,s+32); lines.append('%s\n        +%d Microsoft %s\n        +%d ours      %s'%(t,s,x[s:z].hex(' ',2),s,y[s:z].hex(' ',2)))
            else: lines.append('%s\n        Microsoft %s, ours %s'%(t,vis(x),vis(y)) if not same else t+' = '+str(vis(x)))
        if (x is None) != (y is None): lines.append('  %s stopped here'%('Microsoft' if x is None else 'ours')); break
    return n,bad,lines
# known.txt: differences looked at and left as they are (python3 probe.py --accept adds the present ones)
KNOWN=dict(l.rstrip('\n').split(' ',1) for l in open(here+'/known.txt')) if os.path.exists(here+'/known.txt') else {}; ACCEPT=None
if __name__=='__main__':
    os.makedirs(root+'/build/probe',exist_ok=True); exe=root+'/build/probe/PROBE.EXE'; mkexe_labels=mkexe.build(here+'/probe.S',exe); base=os.environ.get('DRIVE',root+'/drive_c')
    a=sys.argv[1:]; v='-v' in a; ACCEPT={} if '--accept' in a else None; KNOWN={} if '--all' in a else KNOWN; names=[x for x in a if x[0]!='-'] or sorted(f[:-3] for f in os.listdir(here+'/calls') if f.endswith('.py'))
    gs=[load(n) for n in names]; tot=tb=0
    with cf.ThreadPoolExecutor(6) as ex:
        R=[(g,ex.submit(run,g,'ms'),ex.submit(run,g,'our')) for g in gs]
        for g,m,o in R:
            n,bad,lines=diff(g,m.result(),o.result(),v); tot+=n; tb+=bad; print('%s: %d compared, %d different%s'%(g.name,n,bad,', %d known'%g.known if hasattr(g,'known') else '')); print('\n'.join(lines)) if lines else 0
    print('TOTAL %d compared, %d different'%(tot,tb))
    if ACCEPT is not None:
        KNOWN.update(ACCEPT); open(here+'/known.txt','w').write(''.join('%s %s\n'%(k,t) for k,t in sorted(KNOWN.items(),key=lambda q:(q[1],q[0]))))
