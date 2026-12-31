# when a block that is made smaller really becomes smaller
for f in (0,2):
    for cut in (4,8,12,16,20,24,28,60):
        h=K.LocalAlloc(f,100,ret='h'); g_=K.LocalAlloc(f,12,ret='h'); K.LocalReAlloc(h,100-cut,2,ret='h'); K.LocalSize(h); K.LocalFree(h); K.LocalFree(g_)
