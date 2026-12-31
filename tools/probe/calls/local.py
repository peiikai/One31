# the size of blocks in the local heap: fixed and movable ones, of every length from 1 to 40
for f in (0,2):
    for n in list(range(1,31))+[100,101,1002,1003]:
        h=K.LocalAlloc(f,n,ret='h'); K.LocalSize(h)
        if n%5==0: K.LocalReAlloc(h,n+7,2,ret='h'); K.LocalSize(h); K.LocalReAlloc(h,n+2,2,ret='h'); K.LocalSize(h)
        K.LocalFree(h)
h=K.LocalAlloc(2,12,ret='h'); g_=K.LocalAlloc(2,12,ret='h'); p=K.LocalLock(h,ret='x'); K.LocalUnlock(h); K.LocalReAlloc(h,0,2,ret='h'); K.LocalFlags(h); K.LocalSize(h); K.LocalReAlloc(h,14,2,ret='h'); K.LocalSize(h); K.LocalFree(h); K.LocalFree(g_)
