// metafile.h: metafiles, drawings kept as a list of GDI calls. Part of gdi.cpp, which includes it near its
// end and whose static functions it uses. It is not a header for anyone else.
//
// Recording: CreateMetaFile returns a DC that has no picture. metaCall() sees every call to a GDI or USER
// function before it runs (invoke() in kernel.cpp) and writes the ones for such a DC into a list.
// CloseMetaFile turns the list into a memory block, whose handle is the metafile.
// Playing: eachRec() goes through the records, playRec() carries one out by calling our own GDI functions.
//
// The format, in 16-bit words. It is the one of .WMF files, so clip art and other programs depend on it.
//   header    9 words: 1 memory or 2 file, 9, 0300h, size (2 words), number of objects, longest record
//             (2 words), 0
//   records   length in words with these three (2 words), function, then the parameters from last to first
//   the end   a record of function 0
// Example: LineTo(dc, 5, 7) is 0005 0000 0213 0007 0005.
//
// Objects have no handles in a metafile. A record that creates one puts it into the first free place of a
// table, and later records name it by its place.

// A metafile while it is being recorded.
struct Meta {
    // all records so far
    vector<u16> w;
    // object -> its place in the table
    std::map<u16, int> slot;
    // the size of the table and the length of the longest record, for the header
    int n = 0;
    u32 maxRec = 0;
    // empty if it stays in memory
    string file;
};

// One function that can be recorded. id: its number in the file. `how` says what metaCall does:
//   s   the parameters are written as they are, and the call also runs on the DC: these are settings, which
//       the program may read back
//   d   the parameters are written as they are, and nothing else happens
//   x   has code of its own in metaCall
struct MetaFn {
    u16 id;
    const char *name;
    char how;
};

static const MetaFn metaFns[] = {{0x0201, "SetBkColor", 's'}, {0x0102, "SetBkMode", 's'},
    {0x0103, "SetMapMode", 's'}, {0x0104, "SetROP2", 's'}, {0x0106, "SetPolyFillMode", 's'},
    {0x0107, "SetStretchBltMode", 's'}, {0x0108, "SetTextCharacterExtra", 's'}, {0x0209, "SetTextColor", 's'},
    {0x020a, "SetTextJustification", 's'}, {0x020b, "SetWindowOrg", 's'}, {0x020c, "SetWindowExt", 's'},
    {0x020d, "SetViewportOrg", 's'}, {0x020e, "SetViewportExt", 's'}, {0x020f, "OffsetWindowOrg", 's'},
    {0x0410, "ScaleWindowExt", 's'}, {0x0211, "OffsetViewportOrg", 's'}, {0x0412, "ScaleViewportExt", 's'},
    {0x0213, "LineTo", 'd'}, {0x0214, "MoveTo", 's'}, {0x0415, "ExcludeClipRect", 'd'},
    {0x0416, "IntersectClipRect", 'd'}, {0x0817, "Arc", 'd'}, {0x0418, "Ellipse", 'd'},
    {0x0419, "FloodFill", 'd'}, {0x081a, "Pie", 'd'}, {0x041b, "Rectangle", 'd'}, {0x061c, "RoundRect", 'd'},
    {0x061d, "PatBlt", 'd'}, {0x001e, "SaveDC", 's'}, {0x041f, "SetPixel", 'd'},
    {0x0220, "OffsetClipRgn", 'd'}, {0x0127, "RestoreDC", 's'}, {0x012e, "SetTextAlign", 's'},
    {0x0830, "Chord", 'd'}, {0x0231, "SetMapperFlags", 's'}, {0x0548, "ExtFloodFill", 'd'},
    {0x0035, "RealizePalette", 'd'}, {0x0139, "ResizePalette", 'x'}, {0x0521, "TextOut", 'x'},
    {0x0a32, "ExtTextOut", 'x'}, {0x0324, "Polygon", 'x'}, {0x0325, "Polyline", 'x'},
    {0x0538, "PolyPolygon", 'x'}, {0x0940, "BitBlt", 'x'}, {0x0b41, "StretchBlt", 'x'},
    {0x0f43, "StretchDIBits", 'x'}, {0x0d33, "SetDIBitsToDevice", 'x'}, {0x012d, "SelectObject", 'x'},
    {0x0234, "SelectPalette", 'x'}, {0x0626, "Escape", 'x'}, {0x0228, "FillRgn", 'x'},
    {0x0429, "FrameRgn", 'x'}, {0x012a, "InvertRgn", 'x'}, {0x012b, "PaintRgn", 'x'},
    // Not in the format under their own names (id 0): metaCall finds them by name.
    {0x012c, "SelectClipRgn", 'x'}, {0, "GetDeviceCaps", 'x'}, {0, "FillRect", 'x'}, {0, "FrameRect", 'x'},
    {0, "InvertRect", 'x'}, {0, "DeleteDC", 'x'}};

// the DCs that are recording
static std::set<u16> metaDCs;

// Appends a record. The 3 words of length and function are added here.
static void metaRec(Meta &m, u16 id, const vector<u16> &p) {
    u32 n = p.size() + 3;
    m.w.insert(m.w.end(), {LO(n), HI(n), id});
    m.w.insert(m.w.end(), p.begin(), p.end());
    m.maxRec = std::max(m.maxRec, n);
}

// Appends n bytes, filled up to whole words.
static void putBytes(vector<u16> &v, const void *p, size_t n) {
    size_t k = v.size();
    v.resize(k + (n + 1) / 2);
    memcpy(&v[k], p, n);
}

static void put4(vector<u16> &v, u32 x) {
    v.push_back(LO(x));
    v.push_back(HI(x));
}

// Appends the part r of a picture as a DIB of 1 or 24 bits per dot, from the bottom line up. `one` and `zero`
// are the colors of a monochrome picture. Dots outside of the picture are 0.
static void putDib(vector<u16> &v, Surf &s, Rc r, u32 one = 0xffffff, u32 zero = 0) {
    int b = s.mono ? 1 : 24, pitch = (r.w() * b + 31) / 32 * 4;
    // BITMAPINFOHEADER; the fourth value is planes (1) and bits per dot
    u32 h[10] = {40, (u32)r.w(), (u32)r.h(), 1u | b << 16, 0, (u32)pitch * r.h(), 0, 0, 0, 0};
    putBytes(v, h, 40);
    if (b == 1) {
        put4(v, zero);
        put4(v, one);
    }
    // a line is filled up to 4 bytes, colors are in the order blue, green, red
    vector<u8> line(pitch);
    for (int y = r.b - 1; y >= r.t; y--) {
        std::fill(line.begin(), line.end(), 0);
        for (int x = r.l; x < r.r; x++) {
            u32 p = x >= 0 && y >= 0 && x < s.w && y < s.h ? s.row(y)[x] : 0;
            int i = x - r.l;
            if (b == 1) {
                if (p) line[i >> 3] |= 0x80 >> (i & 7);
            } else {
                line[i * 3] = p;
                line[i * 3 + 1] = p >> 8;
                line[i * 3 + 2] = p >> 16;
            }
        }
        putBytes(v, line.data(), pitch);
    }
}

// The place of an object in the table. The first use writes the record that makes it. -1 if that is not
// possible.
static int metaObj(Meta &m, u16 h) {
    auto it = m.slot.find(h);
    if (it != m.slot.end()) return it->second;
    OP o = obj(h);
    if (!o) return -1;
    vector<u16> p;
    u16 id = 0;
    switch (o->type) {
    // pen: LOGPEN, whose width is a POINT; y is not used
    case OPen:
        id = 0x2fa;
        p = {(u16)o->style, (u16)o->width, 0};
        put4(p, o->color);
        break;
    // brush: from a picture (style, usage, DIB) or a LOGBRUSH
    case OBrush:
        if (o->bmp) {
            id = 0x142;
            p = {(u16)(o->bmp->mono ? 3 : 5), 0};
            putDib(p, *o->bmp, {0, 0, o->bmp->w, o->bmp->h});
        } else {
            id = 0x2fc;
            p = {(u16)o->style};
            put4(p, o->color);
            p.push_back(o->hatch);
        }
        break;
    // font: LOGFONT, 50 bytes. The second angle is the first one again.
    case OFont: {
        id = 0x2fb;
        auto &f = o->lf;
        p = {(u16)f.h, (u16)f.w, (u16)f.esc, (u16)f.esc, (u16)f.weight};
        u8 b[40] = {f.italic, f.under, f.strike, f.charset, f.out, f.clip, f.quality, f.pitch};
        memcpy(b + 8, f.face.c_str(), std::min<size_t>(f.face.size(), 31));
        putBytes(p, b, 40);
        break;
    }
    // palette: LOGPALETTE, version 300h
    case OPal:
        id = 0xf7;
        p = {0x300, (u16)o->pal.size()};
        for (u32 c : o->pal) put4(p, swapRB(c));
        break;
    // Region: 11 words of head with the size in bytes, the number of bands and the box around it.
    // Each rectangle is written as a band of its own: count 2, top, bottom, left, right, count 2.
    case ORgn: {
        id = 0x6ff;
        Rc b = o->rgn.box();
        u16 sum = 0;
        vector<u16> q;
        for (auto &r : o->rgn.v) {
            q.insert(q.end(), {2, (u16)r.t, (u16)r.b, (u16)r.l, (u16)r.r, 2});
            sum++;
        }
        p = {0, 6, 0, (u16)(22 + q.size() * 2), sum, 2, (u16)b.l, (u16)b.t, (u16)b.r, (u16)b.b};
        p.insert(p.end(), q.begin(), q.end());
        break;
    }
    default: return -1;
    }
    // the first place that no living object has
    int k = 0;
    for (bool used = true; used; k++) {
        used = false;
        for (auto &q : m.slot) used |= q.second == k;
        if (!used) break;
    }
    m.slot[h] = k;
    m.n = std::max(m.n, k + 1);
    metaRec(m, id, p);
    return k;
}

// deleteObj() calls this. An object that a metafile uses gets a DeleteObject record, and its place is free
// again.
static void metaForget(u16 h) {
    for (u16 q : metaDCs) {
        Meta &m = *(Meta *)dcs[q]->meta;
        auto it = m.slot.find(h);
        if (it == m.slot.end()) continue;
        metaRec(m, 0x1f0, {(u16)it->second});
        m.slot.erase(it);
    }
}

// Called for every function before it runs: true when it went into a metafile and must not run, with the
// result in r. a: the function, g: its arguments, of which g[0] is the DC.
bool metaCall(Api *a, Args &g, u32 &r) {
    if (metaDCs.empty() || !g.n || !metaDCs.count(g[0])) return false;
    if (strcmp(a->mod, "GDI") && strcmp(a->mod, "USER")) return false;
    // By name, because one function here can be GDI or USER. MoveToEx and the like are recorded as MoveTo.
    static std::map<string, const MetaFn *> names;
    if (names.empty())
        for (auto &f : metaFns) names[f.name] = &f;
    string n = a->name;
    auto it = names.find(n);
    bool ex = false;
    if (it == names.end() && n.size() > 2 && n.substr(n.size() - 2) == "Ex") {
        it = names.find(n.substr(0, n.size() - 2));
        ex = true;
    }
    if (it == names.end()) return false;
    const MetaFn &f = *it->second;
    DC *d = dcs[g[0]];
    Meta &m = *(Meta *)d->meta;
    u16 dc = g[0];
    r = 1;
    vector<u16> p;
    // W: append these arguments as words
    auto W = [&](std::initializer_list<int> l) {
        for (int i : l) p.push_back(g[i]);
    };
    if (f.how != 'x') {
        // Last to first, without the DC and without the pointer of an Ex function. Long values low word
        // first.
        int k = g.n - (ex ? 1 : 0);
        for (int i = k - 1; i > 0; i--) {
            p.push_back(LO(g[i]));
            if (a->sig[i] != 'w') p.push_back(HI(g[i]));
        }
        metaRec(m, f.id, p);
        if (f.how == 's') return false;
        return true;
    }
    switch (f.id) {
    // TextOut: length, text, y, x
    case 0x521: {
        int k = g[4];
        p = {(u16)k};
        if (k) putBytes(p, gp(g[3], k), k);
        W({2, 1});
        break;
    }
    // ExtTextOut: y, x, length, flags, rectangle if there is one, text, distances if given.
    case 0xa32: {
        int k = g[6];
        W({2, 1, 6, 3});
        if (HI(g[4])) {
            for (int i = 0; i < 4; i++) p.push_back(r16(g[4] + i * 2));
        } else
            // no rectangle: take back the flags that need one (2 opaque, 4 clipped)
            p[3] &= ~6;
        if (k) putBytes(p, gp(g[5], k), k);
        if (HI(g[7]))
            for (int i = 0; i < k; i++) p.push_back(r16(g[7] + i * 2));
        break;
    }
    // Polygon, Polyline: number, points
    case 0x324:
    case 0x325: {
        int k = g[2];
        p = {(u16)k};
        if (k) putBytes(p, gp(g[1], k * 4), k * 4);
        break;
    }
    // PolyPolygon: number of polygons, number of points of each, all points
    case 0x538: {
        int k = g[3], t = 0;
        p = {(u16)k};
        for (int i = 0; i < k; i++) {
            p.push_back(r16(g[2] + i * 2));
            t += p.back();
        }
        if (t) putBytes(p, gp(g[1], t * 4), t * 4);
        break;
    }
    // BitBlt, StretchBlt: the part of the source goes into the metafile as a DIB.
    case 0x940:
    case 0xb41: {
        DC *s = dcOf(g[5]);
        bool st = f.id == 0xb41;
        u32 rop = st ? g[10] : g[8];
        u8 q = rop >> 16;
        // The operation does not depend on a source (see rop3 in gdi.cpp): write it as PatBlt.
        if ((q >> 2 & 0x33) == (q & 0x33)) {
            p = {LO(rop), HI(rop)};
            W({4, 3, 2, 1});
            metaRec(m, 0x61d, p);
            return true;
        }
        if (!s || !s->s) return true;
        int sw = st ? g.s(8) : g.s(3), sh = st ? g.s(9) : g.s(4), x = g.s(6), y = g.s(7), x1 = x + sw,
            y1 = y + sh;
        // the source rectangle on its surface
        lp2dp(s, x, y);
        lp2dp(s, x1, y1);
        if (x > x1) std::swap(x, x1);
        if (y > y1) std::swap(y, y1);
        Rc b{x + s->ox, y + s->oy, x1 + s->ox, y1 + s->oy};
        p = {LO(rop), HI(rop)};
        // If the mapping changes its size it has to be a StretchBlt. A mirrored source keeps its negative
        // size and starts at the opposite edge.
        if (st || sw != b.w() || sh != b.h()) {
            p.push_back(sh < 0 ? -b.h() : b.h());
            p.push_back(sw < 0 ? -b.w() : b.w());
            p.insert(p.end(), {(u16)(sh < 0 ? b.h() : 0), (u16)(sw < 0 ? b.w() : 0)});
            W({4, 3, 2, 1});
            putDib(p, *s->s, b);
            metaRec(m, 0xb41, p);
        } else {
            p.insert(p.end(), {0, 0});
            W({4, 3, 2, 1});
            putDib(p, *s->s, b);
            metaRec(m, 0x940, p);
        }
        return true;
    }
    // StretchDIBits, SetDIBitsToDevice: parameters, header with colors, dots. All copied as they are.
    case 0xf43:
    case 0xd33: {
        bool st = f.id == 0xf43;
        FP bits = st ? g[9] : g[9], bi = g[10];
        const u8 *h = gp(bi, 40);
        u32 hn = dibColors(h);
        // usage 1: the table holds palette indexes of 2 bytes, not colors of 4
        if (g[11] == 1 && le4(h) >= 40 && le(h + 14) <= 8) hn = le4(h) + (hn - le4(h)) / 2;
        bool core = le4(h) == 12;
        int w = core ? le(h + 4) : (s32)le4(h + 4), ht = abs(core ? (int)le(h + 6) : (s32)le4(h + 8)),
            b = core ? le(h + 10) : le(h + 14);
        // The bytes of the dots. A header can give them itself when the picture is compressed.
        u32 size = (w * b + 31) / 32 * 4 * (st ? ht : std::min<int>(ht, g[8]));
        if (!core && le4(h + 16) && le4(h + 20)) size = le4(h + 20);
        if (st) {
            p = {LO(g[12]), HI(g[12]), (u16)g[11]};
            W({8, 7, 6, 5, 4, 3, 2, 1});
        } else
            W({11, 8, 7, 6, 5, 4, 3, 2, 1});
        putBytes(p, gp(bi, hn), hn);
        putBytes(p, gp(bits, size), size);
        break;
    }
    // SelectObject. A bitmap cannot go into a metafile. The DC gets the object too, for the return value of
    // the next call and for the functions that ask.
    case 0x12d: {
        OP o = obj(g[1]);
        if (!o || o->type == OBitmap) {
            r = 0;
            return true;
        }
        int k = metaObj(m, g[1]);
        if (k < 0) {
            r = 0;
            return true;
        }
        metaRec(m, o->type == ORgn ? 0x12c : 0x12d, {(u16)k});
        if (o->type == ORgn) return true;
        r = selectObj(dc, g[1]);
        return true;
    }
    // SelectPalette
    case 0x234: {
        int k = metaObj(m, g[1]);
        if (k < 0) {
            r = 0;
            return true;
        }
        metaRec(m, f.id, {(u16)k});
        r = d->hpal;
        d->hpal = g[1];
        d->pal = obj(g[1]);
        return true;
    }
    // ResizePalette takes a palette and no DC, so it does not come here.
    case 0x139: return false;
    // Escape: function, length, data
    case 0x626: {
        int k = std::min<u32>(g[2], 65000);
        p = {(u16)g[1], (u16)k};
        if (k && HI(g[3]))
            putBytes(p, gp(g[3], k), k);
        else
            p[1] = 0;
        break;
    }
    // FillRgn, FrameRgn, InvertRgn, PaintRgn, SelectClipRgn: places of region and brush in the table
    case 0x228: {
        int x = metaObj(m, g[1]), y = metaObj(m, g[2]);
        p = {(u16)x, (u16)y};
        break;
    }
    case 0x429: {
        int x = metaObj(m, g[1]), y = metaObj(m, g[2]);
        p = {(u16)x, (u16)y, (u16)g[4], (u16)g[3]};
        break;
    }
    case 0x12a:
    case 0x12b: p = {(u16)metaObj(m, g[1])}; break;
    case 0x12c:
        if (!g[1]) {
            metaRec(m, f.id, {0xffff});
            return true;
        }
        p = {(u16)metaObj(m, g[1])};
        break;
    default:
        // GetDeviceCaps: a metafile has no size or colors; index 2, the technology, is 5 = DT_METAFILE.
        if (n == "GetDeviceCaps") {
            r = g[1] == 2 ? 5 : 0;
            return true;
        }
        // The recording is thrown away. false: the usual DeleteDC then frees the DC.
        if (n == "DeleteDC") {
            metaDCs.erase(dc);
            delete (Meta *)d->meta;
            d->meta = nullptr;
            return false;
        }
        // FillRect, FrameRect and InvertRect of USER have no record. They become PatBlts, recorded in turn.
        Rc q = getRc(g[1]);
        auto pat = [&](int x, int y, int w, int h, u32 rop) {
            hostCall("GDI", "PatBlt", {dc, (u16)x, (u16)y, (u16)w, (u16)h, rop});
        };
        if (n == "InvertRect") {
            pat(q.l, q.t, q.w(), q.h(), 0x550009);
            return true;
        }
        extern u16 sysBrushOf(u16);
        u16 old = hostCall("GDI", "SelectObject", {dc, sysBrushOf(g[2])});
        if (n == "FillRect")
            pat(q.l, q.t, q.w(), q.h(), 0xf00021);
        else {
            pat(q.l, q.t, q.w(), 1, 0xf00021);
            pat(q.l, q.b - 1, q.w(), 1, 0xf00021);
            pat(q.l, q.t, 1, q.h(), 0xf00021);
            pat(q.r - 1, q.t, 1, q.h(), 0xf00021);
        }
        if (old) hostCall("GDI", "SelectObject", {dc, old});
        return true;
    }
    metaRec(m, f.id, p);
    return true;
}

// ---- Playing

// Carries out one record on the DC. The record and the table of handles are in the memory of the programs,
// because EnumMetaFile gives them to a function of the program, which passes them on to PlayMetaFileRecord.
// ht: the table, rec: the record, n: places in the table.
static void playRec(u16 dc, FP ht, FP rec, int n) {
    u32 len = r32(rec);
    if (len < 3) return;
    u16 id = r16(rec + 4);
    // k: number of parameter words, which start at q
    int k = (int)std::min<u32>(len - 3, 32000);
    FP q = rec + 6;
    // P: parameter word i, 0 past the end. L: two of them as a long. H: the handle whose place is in word i.
    auto P = [&](int i) -> u32 {
        return i < k ? r16(q + i * 2) : 0;
    };
    auto L = [&](int i) {
        return P(i) | P(i + 1) << 16;
    };
    auto H = [&](int i) -> u32 {
        int s = P(i);
        return s < n ? r16(ht + s * 2) : 0;
    };
    // keep: puts a new object into the first free place, the same rule as in metaObj
    auto keep = [&](u16 h) {
        for (int i = 0; i < n; i++)
            if (!r16(ht + i * 2)) {
                w16(ht + i * 2, h);
                return;
            }
        deleteObj(h);
    };
    auto call = [&](const char *f, std::initializer_list<u32> v) {
        return hostCall("GDI", f, v);
    };
    switch (id) {
    case 0: return;
    // DeleteObject. Records that make objects follow; most of them hold the structure that the function
    // takes.
    case 0x1f0: {
        u16 h = H(0);
        if (h) {
            if (P(0) < (u32)n) w16(ht + P(0) * 2, 0);
            call("DeleteObject", {h});
        }
        return;
    }
    case 0x2fa: keep(call("CreatePenIndirect", {q})); return;
    case 0x2fc: keep(call("CreateBrushIndirect", {q})); return;
    case 0x2fb: {
        if (k >= 25) keep(call("CreateFontIndirect", {q}));
        // A shorter name than 32 bytes is allowed in the file; fill up with zeros.
        else {
            u16 m = galloc(0x42, 64);
            FP z = glock(m);
            memcpy(gp(z, 50), gp(q, k * 2), k * 2);
            keep(call("CreateFontIndirect", {z}));
            gfree(m);
        }
        return;
    }
    case 0xf7: keep(call("CreatePalette", {q})); return;
    // brush from a DIB: style, usage, DIB
    case 0x142: {
        const u8 *h = gp(q + 4, 40);
        bool m = false;
        OP o = std::make_shared<Obj>(OBrush);
        o->style = 5;
        o->bmp = dibSurf(h, h + dibColors(h), nullptr, P(1), &m);
        if (o->bmp) {
            o->bmp->mono = m;
            keep(addObj(o));
        } else
            keep(makeBrush(0));
        return;
    }
    // Brush from a monochrome bitmap in the old form: a BITMAP in 32 bytes, then the dots.
    case 0x1f9: {
        int w = P(1), h = P(2), wb = P(3);
        OP o = std::make_shared<Obj>(OBrush);
        o->style = 3;
        o->bmp = std::make_shared<Surf>(std::clamp(w, 1, 8), std::clamp(h, 1, 8), true);
        for (int y = 0; y < o->bmp->h; y++)
            for (int x = 0; x < o->bmp->w; x++)
                o->bmp->row(y)[x] =
                    P(5) == 1 && r8(q + 32 + y * wb + (x >> 3)) >> (7 - (x & 7)) & 1 ? 0xffffff : 0;
        keep(addObj(o));
        return;
    }
    // region, see metaObj; a band can have more than one pair of left and right
    case 0x6ff: {
        OP o = std::make_shared<Obj>(ORgn);
        int i = 10;
        // t, b: top and bottom of the band, c: how many numbers follow
        for (u32 s = 0; s < P(4) && i < k; s++) {
            int c = P(i), t = (s16)P(i + 1), b = (s16)P(i + 2);
            for (int j = 0; j + 1 < c; j += 2) {
                Rc r{(s16)P(i + 3 + j), t, (s16)P(i + 4 + j), b};
                if (!r.empty()) o->rgn.v.push_back(r);
            }
            i += c + 4;
        }
        keep(addObj(o));
        return;
    }
    // From here on the records that use objects. Bitmaps are never selected.
    case 0x12d:
        if (u16 h = H(0)) {
            if (obj(h, OBitmap)) return;
            call("SelectObject", {dc, h});
        }
        return;
    case 0x12c: call("SelectClipRgn", {dc, P(0) == 0xffff ? 0 : H(0)}); return;
    case 0x234: call("GDISelectPalette", {dc, H(0), 0}); return;
    case 0x228: call("FillRgn", {dc, H(0), H(1)}); return;
    case 0x429: call("FrameRgn", {dc, H(0), H(1), P(3), P(2)}); return;
    case 0x12a: call("InvertRgn", {dc, H(0)}); return;
    case 0x12b: call("PaintRgn", {dc, H(0)}); return;
    // TextOut and ExtTextOut, whose parameters depend on the length of the text (rounded up to words)
    case 0x521: {
        int c = P(0), i = 1 + (c + 1) / 2;
        if (i + 1 < k) call("TextOut", {dc, P(i + 1), P(i), q + 2, (u32)c});
        return;
    }
    case 0xa32: {
        int c = P(2), i = 4;
        u32 fl = P(3);
        FP rc = 0;
        if (fl & 6) {
            rc = q + 8;
            i = 8;
        }
        FP s = q + i * 2;
        i += (c + 1) / 2;
        call("ExtTextOut", {dc, P(1), P(0), fl, rc, s, (u32)c, c && i + c <= k ? q + i * 2 : 0});
        return;
    }
    case 0x324:
    case 0x325:
        if ((int)P(0) * 2 < k) call(id == 0x324 ? "Polygon" : "Polyline", {dc, q + 2, P(0)});
        return;
    case 0x538: call("PolyPolygon", {dc, q + 2 + P(0) * 2, q + 2, P(0)}); return;
    // Escape (626h), SetPaletteEntries (37h), AnimatePalette (436h), ResizePalette (139h): nothing to do on a
    // screen.
    case 0x626:
    case 0x37:
    case 0x436:
    case 0x139:
    case 0x105: return;
    // BitBlt and StretchBlt: 940h, B41h with a DIB, 922h, B23h with a bitmap in the old form.
    // `none`: no picture at all, which shows in the length. The high byte of the function is the usual
    // number of parameters.
    case 0x940:
    case 0xb41:
    case 0x922:
    case 0xb23: {
        bool st = (id & 0xff) == 0x41 || (id & 0xff) == 0x23, dib = id == 0x940 || id == 0xb41,
             none = len == (u32)(id >> 8) + 3 && k < 14 && !(!dib && k > 9);
        int i = 2;
        int sw = 0, sh = 0;
        if (st) {
            sh = (s16)P(i++);
            sw = (s16)P(i++);
        }
        int sy = (s16)P(i++), sx = (s16)P(i++);
        // a word without a meaning takes the place of the source
        if (none) i++;
        int h = (s16)P(i++), w = (s16)P(i++), y = (s16)P(i++), x = (s16)P(i++);
        u32 rop = L(0);
        DC *d = dcOf(dc);
        if (!d) return;
        if (none) {
            call("PatBlt", {dc, (u16)x, (u16)y, (u16)w, (u16)h, rop});
            return;
        }
        std::shared_ptr<Surf> s;
        bool mono = false;
        if (dib) {
            const u8 *z = gp(q + i * 2, 40);
            s = dibSurf(z, z + dibColors(z), d, 0, &mono);
            if (s) s->mono = mono;
        } else if (P(i + 5) == 1) {
            // Old form: a BITMAP of 5 words (type, width, height, bytes per line, planes and bits per dot),
            // then the dots.
            int bw = P(i + 1), bh = P(i + 2), wb = P(i + 3);
            const u8 *z = gp(q + (i + 5) * 2, 1);
            s = std::make_shared<Surf>(std::max(bw, 1), std::max(bh, 1), true);
            if ((u32)(wb * bh) <= len * 2)
                for (int yy = 0; yy < bh; yy++)
                    for (int xx = 0; xx < bw; xx++)
                        s->row(yy)[xx] = z[yy * wb + (xx >> 3)] >> (7 - (xx & 7)) & 1 ? 0xffffff : 0;
        }
        if (!s) return;
        // Give the picture a DC of its own and copy from there.
        u16 b = bitmapFrom(s), m = hostCall("GDI", "CreateCompatibleDC", {dc});
        u16 old = selectObj(m, b);
        if (st)
            call("StretchBlt",
                {dc, (u16)x, (u16)y, (u16)w, (u16)h, m, (u16)sx, (u16)sy, (u16)sw, (u16)sh, rop});
        else
            call("BitBlt", {dc, (u16)x, (u16)y, (u16)w, (u16)h, m, (u16)sx, (u16)sy, rop});
        selectObj(m, old);
        freeDC(m);
        deleteObj(b);
        return;
    }
    // StretchDIBits: 11 words, then header, colors, dots. `c` is where the dots begin; see metaCall for usage
    // 1.
    case 0xf43: {
        const u8 *h = gp(q + 22, 40);
        u32 c = dibColors(h);
        if (P(2) == 1 && le4(h) >= 40 && le(h + 14) <= 8) c = le4(h) + (c - le4(h)) / 2;
        call("StretchDIBits",
            {dc, P(10), P(9), P(8), P(7), P(6), P(5), P(4), P(3), q + 22 + c, q + 22, P(2), L(0)});
        return;
    }
    // SetDIBitsToDevice: 9 words before the header
    case 0xd33: {
        const u8 *h = gp(q + 18, 40);
        u32 c = dibColors(h);
        if (P(0) == 1 && le4(h) >= 40 && le(h + 14) <= 8) c = le4(h) + (c - le4(h)) / 2;
        call("SetDIBitsToDevice",
            {dc, P(8), P(7), P(6), P(5), P(4), P(3), P(2), P(1), q + 18 + c, q + 18, P(0)});
        return;
    }
    }
    // All others: the parameters are the arguments from last to first. The signature of our function tells
    // which of them are words and which are longs.
    static std::map<u16, const MetaFn *> ids;
    if (ids.empty())
        for (auto &f : metaFns)
            if (f.how != 'x') ids[f.id] = &f;
    auto it = ids.find(id);
    if (it == ids.end()) {
        lg("metafile: unknown record %04x", id);
        return;
    }
    const char *sig = sigOf("GDI", it->second->name);
    if (!sig) return;
    vector<u32> v{dc};
    int i = k;
    for (const char *s = sig + 1; *s; s++) {
        if (*s == 'w') {
            if (--i < 0) return;
            v.push_back(P(i));
        } else {
            if ((i -= 2) < 0) return;
            v.push_back(L(i));
        }
    }
    hostCall("GDI", it->second->name, v);
}

// Calls f(table of handles, record, number of handles) for every record until f returns false or the records
// end. Returns 1, or 0 if f stopped, the metafile is bad or memory ran out.
static u32 eachRec(u16 dc, u16 hm, const std::function<bool(FP, FP, int)> &f) {
    FP base = glock(hm);
    u32 size = gsize(hm);
    if (!base || size < 18) return 0;
    const u8 *b = gp(base, 18);
    if (le(b + 2) != 9) {
        lg("metafile: bad header");
        return 0;
    }
    // The table (one word per object, zeros at first) and a buffer for one record, both visible to the
    // program.
    int n = std::max<int>(le(b + 10), 1);
    u16 ht = galloc(0x42, n * 2 + 2);
    u32 cap = 256;
    u16 rm = galloc(0x42, cap);
    u32 at = 18;
    bool ok = true;
    DC *d = dcOf(dc);
    // The metafile may leave its own objects selected. Remember what the DC has now.
    u16 pen = 0, br = 0, fo = 0, pa = 0;
    if (d) {
        pen = d->hpen;
        br = d->hbrush;
        fo = d->hfont;
        pa = d->hpal;
    }
    // Work on a copy, since the program's function can do anything to the metafile.
    vector<u8> all(c.lin(baseOf(HI(base)) + LO(base), size), c.lin(baseOf(HI(base)) + LO(base), size) + size);
    while (at + 6 <= size) {
        u32 len = le4(&all[at]);
        // a record of no sense, or function 0: the end
        if (len < 3 || len > (size - at) / 2) break;
        if (!le(&all[at + 4])) break;
        // grow the buffer, with some room behind the record
        if (len * 2 + 64 > cap) {
            gfree(rm);
            cap = len * 2 + 64;
            rm = galloc(0x42, cap);
            if (!rm) {
                ok = false;
                break;
            }
        }
        FP r = glock(rm);
        memcpy(c.lin(baseOf(HI(r)), len * 2), &all[at], len * 2);
        at += len * 2;
        if (!f(glock(ht), r, n)) {
            ok = false;
            break;
        }
    }
    // Select the old objects again, then delete the ones that are left in the table.
    if (dcOf(dc))
        for (u16 h : {pen, br, fo})
            if (h) hostCall("GDI", "SelectObject", {dc, h});
    if (pa && dcOf(dc)) hostCall("GDI", "GDISelectPalette", {dc, pa, 0});
    FP t = glock(ht);
    for (int i = 0; i < n; i++)
        if (u16 h = r16(t + i * 2)) hostCall("GDI", "DeleteObject", {h});
    gfree(ht);
    if (rm) gfree(rm);
    return ok;
}

// ---- The functions

API(GDI, PlayMetaFile, "ww") {
    u16 dc = a[0];
    return eachRec(dc, a[1], [&](FP h, FP r, int n) {
        playRec(dc, h, r, n);
        return true;
    });
}

API(GDI, PlayMetaFileRecord, "wppw") {
    playRec(a[0], a[1], a[2], a[3]);
    return 0;
}

// The function gets: DC, table of handles, record, number of handles, the caller's value.
API(GDI, EnumMetaFile, "wwpp") {
    u16 dc = a[0];
    FP f = a[2], l = a[3];
    return eachRec(dc, a[1], [&](FP h, FP r, int n) {
        return LO(callProc(f, {dc, HI(h), LO(h), HI(r), LO(r), (u16)n, HI(l), LO(l)}, cur->inst)) != 0;
    });
}

// With a name the metafile also goes into that file.
API(GDI, CreateMetaFile, "p") {
    u16 h = newDC();
    DC *d = dcs[h];
    Meta *m = new Meta;
    if (HI(a[0])) m->file = gstr(a[0]);
    d->meta = (vector<u8> *)m;
    metaDCs.insert(h);
    return h;
}

// The records with their header as a memory block. Its handle is the HMETAFILE.
static u16 metaBlock(const vector<u16> &w) {
    u16 h = galloc(0x2002, w.size() * 2);
    if (!h) return 0;
    FP p = glock(h);
    memcpy(c.lin(baseOf(HI(p)), w.size() * 2), w.data(), w.size() * 2);
    return h;
}

static bool metaSave(const string &dos, const vector<u16> &w) {
    string p;
    hostPath(dosFull(dos), p);
    std::ofstream o(p, std::ios::binary);
    o.write((const char *)w.data(), w.size() * 2);
    return o.good();
}

// Ends the recording and frees the DC.
API(GDI, CloseMetaFile, "w") {
    if (!metaDCs.count(a[0])) return 0;
    Meta *m = (Meta *)dcs[a[0]]->meta;
    metaRec(*m, 0, {});
    u32 n = m->w.size() + 9;
    // the header; the size counts words and includes the 9 of the header
    vector<u16> w{
        (u16)(m->file.empty() ? 1 : 2), 9, 0x300, LO(n), HI(n), (u16)m->n, LO(m->maxRec), HI(m->maxRec), 0};
    w.insert(w.end(), m->w.begin(), m->w.end());
    if (!m->file.empty()) metaSave(m->file, w);
    metaDCs.erase(a[0]);
    dcs[a[0]]->meta = nullptr;
    delete m;
    freeDC(a[0]);
    return metaBlock(w);
}

// From a file. Only files that begin with the plain header are taken.
API(GDI, GetMetaFile, "p") {
    string p;
    if (!hostPath(dosFull(gstr(a[0])), p)) return 0;
    std::ifstream f(p, std::ios::binary);
    vector<char> b((std::istreambuf_iterator<char>(f)), {});
    if (b.size() < 18 || le((u8 *)&b[2]) != 9) return 0;
    vector<u16> w((b.size() + 1) / 2);
    memcpy(w.data(), b.data(), b.size());
    return metaBlock(w);
}

API(GDI, CopyMetaFile, "wp") {
    FP p = glock(a[0]);
    if (!p) return 0;
    u32 n = gsize(a[0]);
    if (n < 18) return 0;
    // the block can be larger than the metafile in it
    u32 l = r32(p + 6) * 2;
    if (l >= 18 && l < n) n = l;
    vector<u16> w(n / 2);
    memcpy(w.data(), c.lin(baseOf(HI(p)) + LO(p), n), n / 2 * 2);
    if (HI(a[1])) metaSave(gstr(a[1]), w);
    return metaBlock(w);
}

API(GDI, DeleteMetaFile, "w") {
    return glock(a[0]) ? gfree(a[0]) == 0 : 0;
}

// The bits of a metafile are the block itself, so these return the handle they get.
API(GDI, SetMetaFileBits, "w") {
    return a[0];
}

API(GDI, SetMetaFileBitsBetter, "w") {
    return a[0];
}

API(GDI, GetMetaFileBits, "w") {
    return a[0];
}

API(GDI, IsValidMetaFile, "w") {
    FP p = glock(a[0]);
    return p && gsize(a[0]) >= 18 && r16(p + 2) == 9;
}
