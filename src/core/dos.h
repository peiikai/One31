// dos.h: DOS for One31 Core, the functions of INT 21h. Included by kernel.cpp.
//
// Programs call DOS directly or through KERNEL's DOS3Call; KERNEL's own _lopen and the rest use openFile()
// and the table of open files below. It is adapted from ../host.cpp, which does the same for the original
// core. A fix here may be needed there too.
//
// Drive C: is the Mac folder rootDir and the only drive. Names keep the DOS form 8.3: a Mac file with a
// longer name is not listed, though a program that knows its name can open it.
//
//   full(), host()          from a DOS name to a full one and to the Mac path
//   findFirst(), findNext() searching a folder
//   openFile()              opening and creating
//   int21()                 the interrupt itself; the function number is in AH
//
// Results as in DOS: the carry flag says whether it failed, and AX is then the error number. cf(false)
// reports success, dosErr(n) an error. The usual numbers:
//   1 no such function   2 no such file   3 no such folder     4 too many open files
//   5 access denied      6 bad handle     8 not enough memory  18 no more files      80 file exists already
//
// Registers: c.w(AX) is the word AX. c.b(n) is a byte: 0 AL, 1 CL, 2 DL, 3 BL, 4 AH, 5 CH, 6 DH, 7 BH.

// ---- files

// The full name in capitals, "C:\DIR\FILE", without "." and "..". Without a folder it is in the
// current one.
static string full(string p) {
    int d = drive;
    p = upper(p);
    std::replace(p.begin(), p.end(), '/', '\\');
    // cwd belongs to drive C:, but is used for other letters too: no other drive exists.
    if (p.size() > 1 && p[1] == ':') {
        d = p[0] - 'A';
        p = p.substr(2);
    }
    if (p.empty() || p[0] != '\\') p = "\\" + cwd + "\\" + p;
    // Take it apart at the backslashes; the one added at the end closes the last part.
    std::vector<string> v;
    string t;
    for (char x : p + "\\") {
        if (x != '\\') {
            t += x;
            continue;
        }
        if (t == "..") {
            if (!v.empty()) v.pop_back();
        } else if (!t.empty() && t != ".")
            v.push_back(t);
        t.clear();
    }
    string o = string(1, 'A' + d) + ":\\";
    for (size_t i = 0; i < v.size(); i++) o += (i ? "\\" : "") + v[i];
    return o;
}

// The Mac path of a DOS name. False: the file does not exist. out is then where it would be, or "" if its
// folder does not exist or it is not on C:.
static bool host(const string &dos, string &out) {
    string f = full(dos);
    if (f[0] != 'C') {
        out = "";
        return false;
    }
    // h grows part by part. DOS does not care about capitals and the Mac's names can have any, so each part
    // is searched in its folder. ok turns false at a missing part; only the last one may be missing.
    string h = rootDir, t;
    bool ok = true;
    f = f.substr(3);
    if (f.empty()) {
        out = h;
        return true;
    }
    for (char x : f + "\\") {
        if (x != '\\') {
            t += x;
            continue;
        }
        if (!ok) {
            out = "";
            return false;
        }
        bool hit = false;
        if (DIR *d = opendir(h.c_str())) {
            while (dirent *e = readdir(d))
                if (!strcasecmp(e->d_name, t.c_str())) {
                    h += string("/") + e->d_name;
                    hit = true;
                    break;
                }
            closedir(d);
        }
        if (!hit) {
            h += "/" + t;
            ok = false;
        }
        t.clear();
    }
    out = h;
    return ok;
}

// An open file. refs: handles that share it (INT 21h 45h and 46h). con: a device such as CON or NUL, or one
// of the five standard handles; it has no Mac file, fd stays -1.
struct File {
    int fd = -1;
    int refs = 1;
    string name;
    bool con = false;
};

// The table of handles, one for all programs. 0 to 4 are the standard ones, set up in coreMain.
static File *hnd[256];

static int newH(File *f) {
    for (int i = 5; i < 255; i++)
        if (!hnd[i]) {
            hnd[i] = f;
            return i;
        }
    return -1;
}

static void dosErr(int e) {
    lastErr = e;
    c.w(AX) = e;
    cf(true);
}

// A Mac time as DOS stores it: d = date (year since 1980, month, day), h = time (hours, minutes,
// seconds / 2).
static void dosTime(time_t t, u16 &d, u16 &h) {
    tm m;
    localtime_r(&t, &m);
    d = (std::max(m.tm_year - 80, 0)) << 9 | (m.tm_mon + 1) << 5 | m.tm_mday;
    h = m.tm_hour << 11 | m.tm_min << 5 | m.tm_sec / 2;
}

struct Found {
    string name;
    struct stat st;
};

// The searches that are not finished, by a number that lies in the program's search record (DTA).
static std::map<u32, std::deque<Found>> finds;
static u32 findId = 1;

// Does the name n match the pattern p? Both have the form fcb() makes; "?" fits any character.
static bool wild(const char *p, const char *n) {
    for (int i = 0; i < 11; i++)
        if (p[i] != '?' && p[i] != n[i]) return false;
    return true;
}

// Name and extension in 11 characters, filled with blanks: "A.TXT" becomes "A       TXT", "*.*" becomes
// eleven question marks. o needs 12 bytes. False: the name does not fit the 8.3 form.
static bool fcb(const string &n, char *o) {
    memset(o, ' ', 11);
    o[11] = 0;
    if (n == ".." || n == ".") {
        memcpy(o, n.data(), n.size());
        return true;
    }
    size_t d = n.rfind('.');
    string a = n.substr(0, d), b = d == string::npos ? "" : n.substr(d + 1);
    bool ok = a.size() <= 8 && b.size() <= 3 && !a.empty();
    auto put = [&](const string &s, char *q, int l) {
        for (int i = 0; i < l && i < (int)s.size(); i++) {
            if (s[i] == '*') {
                while (i < l) q[i++] = '?';
                break;
            }
            q[i] = toupper(s[i]);
        }
    };
    put(a, o, 8);
    put(b, o + 8, 3);
    return ok;
}

// The attribute read-only is the Mac's missing permission to write, hidden is the Mac's own hidden flag.
static bool isRO(const struct stat &s) {
    return !S_ISDIR(s.st_mode) && !(s.st_mode & 0200);
}

static void setRO(const string &h, bool on) {
    struct stat s;
    if (!stat(h.c_str(), &s) && !S_ISDIR(s.st_mode) && isRO(s) != on)
        chmod(h.c_str(), on ? s.st_mode & 0555 : (s.st_mode & 0777) | 0200);
}

static bool isHidden(const struct stat &s) {
    return s.st_flags & UF_HIDDEN;
}

static void setHidden(const string &h, bool on) {
    struct stat s;
    if (!stat(h.c_str(), &s) && isHidden(s) != on)
        chflags(h.c_str(), on ? s.st_flags | UF_HIDDEN : s.st_flags & ~UF_HIDDEN);
}

// Delivers the next file of the search whose record is at dtaLin. The record has 43 bytes; the program sees
//   15h attributes   16h time   18h date   1Ah size   1Eh name
// and the bytes before are for DOS. We keep the number of the search at 0Ch.
static void findNext() {
    u32 id = g32(dtaLin + 0x0c);
    auto it = finds.find(id);
    if (it == finds.end() || it->second.empty()) {
        if (it != finds.end()) finds.erase(it);
        return dosErr(18);
    }
    Found f = it->second.front();
    it->second.pop_front();
    u16 d, h;
    dosTime(f.st.st_mtime, d, h);
    u8 *q = c.lin(dtaLin, 43);
    // Attributes: 1 read-only, 2 hidden, 10h folder, 20h archive. Every file has archive set.
    q[0x15] = (S_ISDIR(f.st.st_mode) ? 0x10 : 0x20) | (isRO(f.st) ? 1 : 0) | (isHidden(f.st) ? 2 : 0);
    p16(dtaLin + 0x16, h);
    p16(dtaLin + 0x18, d);
    p32(dtaLin + 0x1a, S_ISDIR(f.st.st_mode) ? 0 : f.st.st_size);
    memset(q + 0x1e, 0, 13);
    strncpy((char *)q + 0x1e, upper(f.name).c_str(), 12);
    c.w(AX) = 0;
    cf(false);
}

// Starts a search. p: name with wildcards, attr: which special files to list too (2 hidden, 10h folders).
static void findFirst(string p, int attr) {
    p = full(p);
    size_t k = p.rfind('\\');
    string dir = p.substr(0, k + 1), pat = p.substr(k + 1), h;
    // 8 asks for the name of the disk alone: it has none.
    if (attr == 8) return dosErr(18);
    if (!host(dir, h)) return dosErr(3);
    char pf[12], nf[12];
    fcb(pat, pf);
    std::deque<Found> l;
    if (DIR *d = opendir(h.c_str())) {
        while (dirent *e = readdir(d)) {
            string n = e->d_name;
            // "." and "..", but not in the root, and no other name that begins with a dot.
            if (n[0] == '.' && !(n.size() < 3 && dir.size() > 3)) continue;
            if (!fcb(n, nf) || !wild(pf, nf)) continue;
            Found f;
            f.name = n;
            if (stat((h + "/" + n).c_str(), &f.st)) continue;
            if ((S_ISDIR(f.st.st_mode) && !(attr & 16)) || (isHidden(f.st) && !(attr & 2))) continue;
            l.push_back(f);
        }
        closedir(d);
    }
    std::sort(l.begin(), l.end(),
        // In order of the names; the Mac gives them in any order.
        [](const Found &a, const Found &b) { return strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
    c.lin(dtaLin, 43)[0] = 3;
    // The start of the record as in DOS: the drive (3 = C:) and the pattern.
    memcpy(c.lin(dtaLin + 1, 11), pf, 11);
    p32(dtaLin + 0x0c, findId);
    finds[findId++] = l;
    findNext();
}

// In sound.h: looks at MIDI files before a program opens them.
static void midiFile(const string &name);

// Opens a file or device; the handle comes back in AX, as from INT 21h 3Dh. mode: 0 read, 1 write, 2 both;
// the bits for sharing above are ignored. act: 1 open, 2 create or empty, 4 create, but fail if it exists.
static void openFile(const string &name, int mode, int act) {
    midiFile(name);
    // The device names. DOS knows them in every folder and with any extension.
    string h;
    string u = upper(name);
    size_t k = u.find_last_of("\\:/");
    string leaf = k == string::npos ? u : u.substr(k + 1);
    leaf = leaf.substr(0, leaf.find('.'));
    if (leaf == "NUL" || leaf == "CON" || leaf == "AUX" || leaf == "PRN" || leaf == "LPT1" ||
        leaf == "COM1") {
        File *f = new File;
        f->con = true;
        f->name = leaf;
        c.w(AX) = newH(f);
        return cf(false);
    }
    // Drivers for expanded memory and the disk cache, which programs look for by opening their names.
    if (leaf.find("XXXX") != string::npos || leaf == "EMMXXXX0" || leaf == "SMARTAAR") return dosErr(2);
    bool ex = host(name, h);
    struct stat st;
    if (h.empty()) return dosErr(3);
    if (ex && !stat(h.c_str(), &st) && S_ISDIR(st.st_mode)) return dosErr(5);
    if (!ex && act == 1) return dosErr(2);
    if (ex && act == 4) return dosErr(80);
    int m = mode & 3, fl = m == 0 ? O_RDONLY : m == 1 ? O_WRONLY : O_RDWR;
    if (act != 1) fl = O_RDWR | O_CREAT | O_TRUNC;
    int fd = open(h.c_str(), fl, 0644);
    if (fd < 0) return dosErr(5);
    File *f = new File;
    f->fd = fd;
    f->name = name;
    int i = newH(f);
    if (i < 0) {
        close(fd);
        delete f;
        return dosErr(4);
    }
    c.w(AX) = i;
    cf(false);
}

// Memory below 1 MB, in paragraphs of 16 bytes. Nothing calls it.
static u32 dosAlloc(u32 paras) {
    if (dosTop + paras > 0x9ff0) return 0;
    u32 s = dosTop;
    dosTop += paras;
    return s;
}

static void int21() {
    // dsdx: linear address of DS:DX, where most functions take a name or buffer.
    u8 ah = c.b(4), al = c.b(0);
    auto dsdx = [&] {
        return at(DS, c.w(DX));
    };
    // The functions with a file name are worth seeing at the first level: 3Ch, 3Dh, 43h, 4Bh, 4Eh.
    if (trace > 1 || (trace && (ah == 0x3d || ah == 0x3c || ah == 0x4b || ah == 0x4e || ah == 0x43)))
        lg("int21 ax=%04x bx=%04x cx=%04x dx=%04x %s", c.w(AX), c.w(BX), c.w(CX), c.w(DX),
            ah == 0x3d || ah == 0x3c || ah == 0x4b || ah == 0x4e || ah == 0x43 ? cstr(dsdx()).c_str() : "");
    // H: the open file whose handle is in BX, or null with error 6 set.
    auto H = [&]() -> File * {
        u32 h = c.w(BX);
        if (h > 255 || !hnd[h]) {
            dosErr(6);
            return nullptr;
        }
        return hnd[h];
    };
    time_t now = time(nullptr);
    tm m;
    localtime_r(&now, &m);
    string h, h2;
    switch (ah) {
    // ---- characters: they go to the log
    case 0x02: fputc(c.b(DX), stderr); break;
    case 0x06:
        if (c.b(DX) != 255)
            fputc(c.b(DX), stderr);
        else {
            c.fl |= ZF;
            c.b(0) = 0;
        }
        break;
    case 0x09: fprintf(stderr, "DOS: %s\n", cstr(dsdx(), '$').c_str()); break;
    case 0x0b: c.b(0) = 0; break;
    // ---- drives and the search record
    case 0x0d: break;
    case 0x0e:
        if (c.b(DX) == 2) drive = 2;
        // The number of drive letters.
        c.b(0) = 26;
        break;
    case 0x19: c.b(0) = drive; break;
    case 0x11:
    case 0x12:
    case 0x32: c.b(0) = 0xff; break; // old style search, drive parameter block: not there
    case 0x1a:
        dtaSel = c.s[DS].sel;
        dtaOff = c.w(DX);
        dtaLin = dsdx();
        break;
    case 0x2f:
        c.loadSeg(ES, dtaSel);
        c.w(BX) = dtaOff;
        break;
    // ---- interrupt handlers
    case 0x25: vecOf(al) = mk(c.s[DS].sel, c.w(DX)); break;
    case 0x35:
        c.loadSeg(ES, HI(vecOf(al)));
        c.w(BX) = LO(vecOf(al));
        break;
    // ---- date and time; setting them does nothing
    case 0x2a:
        c.w(CX) = m.tm_year + 1900;
        c.b(6) = m.tm_mon + 1;
        c.b(2) = m.tm_mday;
        c.b(0) = m.tm_wday;
        break;
    case 0x2c: {
        timeval tv;
        gettimeofday(&tv, nullptr);
        c.b(5) = m.tm_hour;
        c.b(1) = m.tm_min;
        c.b(6) = m.tm_sec;
        c.b(2) = tv.tv_usec / 10000;
        break;
    }
    case 0x2b:
    case 0x2d: c.b(0) = 0; break;
    case 0x2e: break;
    // ---- what kind of DOS this is
    case 0x54: c.b(0) = 0; break;
    case 0x30:
        // 6.00
        c.w(AX) = 0x0006;
        c.w(BX) = 0;
        c.w(CX) = 0;
        break;
    case 0x33:
        // 0: Ctrl+C checking is off. 5: started from drive 3 = C:. 6: the version, 6.00.
        if (al == 0)
            c.b(DX) = 0;
        else if (al == 5)
            c.b(DX) = 3;
        else if (al == 6) {
            c.w(BX) = 0x0006;
            c.w(DX) = 0;
        }
        break;
    // The address of the "DOS is busy" flag.
    case 0x34:
        c.loadSeg(ES, 0x47);
        c.w(BX) = 0xf0;
        break;
    // Free space: always 256 MB of 1 GB, as clusters of 32 * 512 bytes.
    case 0x36:
        c.w(AX) = 32;
        c.w(BX) = 0x4000;
        c.w(CX) = 512;
        c.w(DX) = 0xffff;
        break;
    case 0x37:
        c.b(0) = 0;
        c.b(DX) = '/';
        break;
    // Country: that of the USA. Offsets: 0 date order, 2 currency, 7 thousands, 9 decimals, 11 date, 13 time,
    // 16 digits after the point, 22 lists.
    case 0x38: {
        u8 *q = c.lin(dsdx(), 34);
        memset(q, 0, 34);
        q[2] = '$';
        q[7] = ',';
        q[9] = '.';
        q[11] = '/';
        q[13] = ':';
        q[16] = 2;
        q[22] = ',';
        c.w(BX) = 1;
        c.w(AX) = 1;
        cf(false);
        break;
    }
    // ---- folders: make, remove, change to, ask for
    case 0x39:
        if (host(cstr(dsdx()), h) || h.empty() || mkdir(h.c_str(), 0755)) return dosErr(h.empty() ? 3 : 5);
        cf(false);
        break;
    case 0x3a:
        if (!host(cstr(dsdx()), h) || rmdir(h.c_str())) return dosErr(5);
        cf(false);
        break;
    case 0x3b: {
        string f = cstr(dsdx());
        struct stat st;
        if (!host(f, h) || stat(h.c_str(), &st) || !S_ISDIR(st.st_mode)) return dosErr(3);
        cwd = full(f).substr(3);
        cf(false);
        break;
    }
    case 0x47: {
        u32 a = at(DS, c.w(SI));
        memcpy(c.lin(a, 64), cwd.c_str(), std::min<size_t>(cwd.size() + 1, 64));
        c.w(AX) = 0x100;
        cf(false);
        break;
    }
    // ---- open and close
    // Create; 5Bh fails if the file exists. Of the attributes in CX only hidden is used.
    case 0x3c:
    case 0x5b: {
        string n = cstr(dsdx());
        u16 at = c.w(CX);
        openFile(n, 2, ah == 0x3c ? 2 : 4);
        if (!(c.fl & CF) && host(n, h)) setHidden(h, at & 2);
        break;
    }
    case 0x3d: openFile(cstr(dsdx()), al, 1); break;
    // Open or create: the low half of DL says what to do if the file exists, the high half if it does not.
    // CX tells what happened: 1 opened, 2 created, 3 emptied.
    case 0x6c: {
        string f = cstr(at(DS, c.w(SI)));
        int a = c.b(DX);
        bool ex = host(f, h);
        openFile(f, c.b(BX), ex ? (a & 2 ? 2 : a & 1 ? 1 : 4) : (a & 16 ? 4 : 1));
        if (!(c.fl & CF)) c.w(CX) = ex ? (a & 2 ? 3 : 1) : 2;
        break;
    }
    case 0x3e: {
        File *f = H();
        if (!f) return;
        if (!--f->refs) {
            if (f->fd >= 0) close(f->fd);
            delete f;
        }
        hnd[c.w(BX)] = nullptr;
        cf(false);
        break;
    }
    // ---- read and write
    case 0x3f: {
        File *f = H();
        if (!f) return;
        if (f->con) {
            c.w(AX) = 0;
            return cf(false);
        }
        // DOS takes 16 bits of the address, a program with 32-bit data EDX.
        u32 n = c.w(CX), o = c.pm && c.s[DS].big ? c.r[DX] : c.w(DX);
        ssize_t k = n ? read(f->fd, c.lin(at(DS, o), n), n) : 0;
        if (k < 0) return dosErr(5);
        c.w(AX) = k;
        cf(false);
        break;
    }
    case 0x40: {
        File *f = H();
        if (!f) return;
        u32 n = c.w(CX);
        if (f->con) {
            if (c.w(BX) < 3) fwrite(c.lin(dsdx(), n), 1, n, stderr);
            c.w(AX) = n;
            return cf(false);
        }
        // Writing 0 bytes cuts the file off at the current position.
        if (!n) {
            ftruncate(f->fd, lseek(f->fd, 0, SEEK_CUR));
            c.w(AX) = 0;
            return cf(false);
        }
        ssize_t k = write(f->fd, c.lin(dsdx(), n), n);
        if (k < 0) return dosErr(5);
        c.w(AX) = k;
        cf(false);
        break;
    }
    // ---- delete, position, attributes
    case 0x41: {
        struct stat st;
        if (!host(cstr(dsdx()), h)) return dosErr(2);
        if (!stat(h.c_str(), &st) && isRO(st)) return dosErr(5);
    }
        if (unlink(h.c_str())) return dosErr(5);
        cf(false);
        break;
    // Position: CX:DX is the distance, AL from where; the new position comes back in DX:AX.
    case 0x42: {
        File *f = H();
        if (!f) return;
        if (f->con) {
            c.w(AX) = c.w(DX) = 0;
            return cf(false);
        }
        off_t p = lseek(f->fd, (s32)((u32)c.w(CX) << 16 | c.w(DX)),
            al == 0   ? SEEK_SET
            : al == 1 ? SEEK_CUR
                      : SEEK_END);
        if (p < 0) return dosErr(25);
        c.w(AX) = p;
        c.w(DX) = p >> 16;
        cf(false);
        break;
    }
    // Attributes: AL 0 reads, 1 writes them. Only read-only and hidden can be changed.
    case 0x43: {
        struct stat st;
        if (!host(cstr(dsdx()), h) || stat(h.c_str(), &st)) return dosErr(2);
        if (al == 1) {
            setHidden(h, c.w(CX) & 2);
            setRO(h, c.w(CX) & 1);
        }
        if (!al) c.w(CX) = (S_ISDIR(st.st_mode) ? 16 : 32) | (isRO(st) ? 1 : 0) | (isHidden(st) ? 2 : 0);
        c.w(AX) = c.w(CX);
        cf(false);
        break;
    }
    // ---- device control
    case 0x44:
        switch (al) {
        case 0: {
            File *f = H();
            if (!f) return;
            // Bit 7: a device. For a file, the low bits are the drive, 2 = C:.
            c.w(DX) = c.w(AX) = f->con ? 0x80d3 : 0x0002;
            return cf(false);
        }
        case 1: return cf(false);
        // 6, 7: ready to read, to write. 8: 1 = not a removable disk. 9, 0Ah: 0 = not on a network.
        case 7:
        case 6: c.b(0) = 255; return cf(false);
        case 8: c.w(AX) = 1; return cf(false);
        case 9: c.w(DX) = 0; return cf(false);
        case 0xa: c.w(DX) = 0; return cf(false);
        case 0xe: c.b(0) = 0; return cf(false);
        case 0xb: return cf(false);
        default: return dosErr(1);
        }
    // ---- copies of handles
    // 45h gives a second handle for the file, 46h makes handle CX stand for the file in BX.
    case 0x45: {
        File *f = H();
        if (!f) return;
        f->refs++;
        c.w(AX) = newH(f);
        cf(false);
        break;
    }
    case 0x46: {
        File *f = H();
        if (!f) return;
        int t = c.w(CX);
        if (t > 255) return dosErr(6);
        if (hnd[t] && !--hnd[t]->refs) {
            if (hnd[t]->fd >= 0) close(hnd[t]->fd);
            delete hnd[t];
        }
        hnd[t] = f;
        f->refs++;
        cf(false);
        break;
    }
    // ---- memory: blocks of the global heap, so AX is a selector and not a paragraph
    case 0x48: {
        u16 h = galloc(0x40, c.w(BX) * 16);
        if (!h) {
            c.w(BX) = 0;
            return dosErr(8);
        }
        c.w(AX) = h;
        cf(false);
        break;
    }
    case 0x49:
        gfree(c.s[ES].sel);
        c.loadSeg(ES, 0);
        cf(false);
        break;
    // Changing the size only reports success; the block stays as it is.
    case 0x4a: cf(false); break;
    // ---- programs. 4Ch ends the running one, 51h and 62h give its PSP. Changing the PSP (50h) is ignored.
    case 0x4c: throw TaskExit{al};
    case 0x4d: c.w(AX) = 0; break;
    // ---- searching, renaming, file times
    case 0x4e: findFirst(cstr(dsdx()), c.w(CX)); break;
    case 0x4f: findNext(); break;
    case 0x50: break;
    case 0x51:
    case 0x62: c.w(BX) = cur->psp; break;
    case 0x56: {
        string to = cstr(at(ES, c.w(DI)));
        if (!host(cstr(dsdx()), h)) return dosErr(2);
        if (host(to, h2)) return dosErr(5);
        if (h2.empty()) return dosErr(3);
        if (rename(h.c_str(), h2.c_str())) return dosErr(5);
        cf(false);
        break;
    }
    // The time of a file: AL 0 reads it. Setting it is ignored.
    case 0x57: {
        File *f = H();
        if (!f) return;
        if (!al) {
            struct stat st;
            if (f->con || fstat(f->fd, &st)) st.st_mtime = now;
            u16 d, t;
            dosTime(st.st_mtime, d, t);
            c.w(DX) = d;
            c.w(CX) = t;
        }
        cf(false);
        break;
    }
    // ---- the rest
    // How DOS looks for memory: always 0, the first block that fits.
    case 0x58:
        if (!al) c.w(AX) = 0;
        cf(false);
        break;
    // What went wrong last. AX error, BH class (8: not found), BL advice (4: stop the program), CH where.
    // Word needs the real number here, so intr() does not clear lastErr before this call.
    case 0x59:
        c.w(AX) = lastErr;
        c.b(7) = 8;
        c.b(3) = 4;
        c.b(5) = 1;
        break;
    // Locking, writing buffers to the disk, more handles: nothing to do.
    case 0x5c:
    case 0x68: cf(false); break;
    case 0x67: cf(false); break;
    case 0x60: {
        string f = full(cstr(at(DS, c.w(SI))));
        strcpy((char *)c.lin(at(ES, c.w(DI)), 128), f.c_str());
        cf(false);
        break;
    }
    // Code page: 437, the American one.
    case 0x66:
        c.w(BX) = c.w(DX) = 437;
        cf(false);
        break;
    // Unknown functions. Error 1 for those DOS 6 has; 70h and above belong to later or other systems.
    case 0x65:
    case 0x5d:
    case 0x5e:
    case 0x5f:
    case 0x63:
    default:
        if (trace || (ah != 0x5d && ah != 0x5e && ah != 0x5f && ah < 0x70 && ah != 0xdc))
            lg("int21 unsupported ax=%04x", c.w(AX));
        if (ah < 0x70) dosErr(1);
        break;
    }
}