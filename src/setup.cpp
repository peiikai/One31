// setup.cpp: installs Windows 3.1 from the user's own setup disks, and prepares the C: drive before each
// start. The functions for other files are described in setup.h.
//
// Nothing of Microsoft's comes with One31: our 16-bit files are in the app, everything else is read from the
// user's disks. Two things are changed, only on the user's Mac: the timer driver gets a patch, and our
// display driver gets pictures from the user's V7VGA.DRV.
//
// How an installation runs, see installWindows at the end:
//   1. Disks::add      reads the images: FAT12, files packed with SZDD (3.1) or KWAJ (3.11)
//   2. Disks::problem  checks with SETUP.INF that all disks are there
//   3. copies the files to C:, writes SYSTEM.INI and WIN.INI from the templates on the disks
//   4. prepareDrive    adds our drivers
//   5. runHidden       starts Windows once without a window; a script types the program groups
//
// Strings hold bytes here, whole files included. A damaged file throws std::runtime_error; add() and the
// setup window turn that into a message.

#include "setup.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <signal.h>
#include <spawn.h>
#include <sstream>
#include <mach-o/dyld.h>
#include <sys/wait.h>
#include <unistd.h>
namespace fs = std::filesystem;
using std::string;
using std::vector;
extern char **environ;

static string upper(string s) {
    for (char &c : s) c = toupper((unsigned char)c);
    return s;
}

static string lower(string s) {
    for (char &c : s) c = tolower((unsigned char)c);
    return s;
}

static bool load(const string &f, string &s) {
    std::ifstream i(f, std::ios::binary);
    if (!i) return false;
    std::stringstream b;
    b << i.rdbuf();
    s = b.str();
    return true;
}

static bool save(const string &f, const string &s) {
    std::ofstream o(f, std::ios::binary);
    o << s;
    o.close();
    return !o.fail();
}

// Reads n bytes at position `at` as a number, lowest byte first. wr writes one.
static uint32_t rd(const string &s, size_t at, int n) {
    if (at + n > s.size()) throw std::runtime_error("the file is damaged");
    uint32_t v = 0;
    for (int i = 0; i < n; i++) v |= (uint32_t)(uint8_t)s[at + i] << (8 * i);
    return v;
}

static void wr(string &s, size_t at, uint32_t v, int n) {
    if (at + n > s.size()) throw std::runtime_error("the file is damaged");
    for (int i = 0; i < n; i++) s[at + i] = v >> (8 * i);
}

// The full path of this program.
static string exePath() {
    char b[4096];
    uint32_t n = sizeof b;
    if (_NSGetExecutablePath(b, &n)) return "";
    std::error_code e;
    return fs::weakly_canonical(b, e).string();
}

// In the app the drivers are in Resources; a program built with make alone has them next to it.
string toolDir() {
    fs::path p = fs::path(exePath()).parent_path();
    std::error_code e;
    return (fs::exists(p / "../Resources/drivers", e) ? p / "../Resources/drivers" : p / "drivers").string();
}

// ---- The disks: FAT12 images, with files packed by Microsoft's COMPRESS (SZDD in 3.1, KWAJ in 3.11)

// Unpacks an SZDD file. `last` gets the last letter of its real name: PROGMAN.EX_ holds an E.
//
//   0  "SZDD" and 5 more bytes       10  size when unpacked, 4 bytes
//   9  last letter of the name       14  the packed data
//
// The data are groups of one byte of flags and eight items, lowest bit first. 1: a byte as it is. 0: two
// bytes that name a piece of the last 4096 bytes: 12 bits of position and 4 bits of length minus 3.
static string szdd(const string &d, char &last) {
    last = d.size() > 9 ? d[9] : 0;
    size_t size = rd(d, 10, 4), i = 14;
    // More than 16 MB cannot be right for a floppy disk.
    if (size > 16 << 20) throw std::runtime_error("a packed file is damaged");
    // The window starts full of spaces, and writing begins at 4080.
    string o, w(4096, ' ');
    o.reserve(size);
    int p = 4080;
    auto put = [&](char c) {
        o += c;
        w[p] = c;
        p = (p + 1) & 4095;
    };
    while (i < d.size() && o.size() < size) {
        int f = (uint8_t)d[i++];
        for (int k = 0; k < 8 && i < d.size() && o.size() < size; k++) {
            if (f >> k & 1)
                put(d[i++]);
            else {
                if (i + 1 >= d.size()) break;
                int a = (uint8_t)d[i], l = (uint8_t)d[i + 1];
                i += 2;
                a |= (l & 0xf0) << 4;
                for (int n = (l & 15) + 3; n--; a++) put(w[a & 4095]);
            }
        }
    }
    if (o.size() < size) throw std::runtime_error("a packed file is damaged");
    o.resize(size);
    return o;
}

// Unpacks a KWAJ file, method 3: Huffman codes over a window of 4 KB. The file may hold its real name, which
// then replaces `name`.
//
//   8  method       10  where the packed data start       12  flags, which say what follows at 14:
//      1  size when unpacked, 4 bytes (needed here)
//      2  2 bytes that are skipped here
//      4  a length of 2 bytes and as many bytes, skipped
//      8, 16  the name and its extension, each ending with a 0 byte
static string kwaj(const string &d, string &name) {
    uint32_t how = rd(d, 8, 2), at = rd(d, 10, 2), f = rd(d, 12, 2);
    size_t p = 14;
    if (how != 3 || !(f & 1) || at > d.size())
        throw std::runtime_error("a file is packed in a way One31 does not know");
    size_t size = rd(d, p, 4);
    p += 4;
    if (size > 16 << 20) throw std::runtime_error("a packed file is damaged");
    if (f & 2) p += 2;
    if (f & 4) p += 2 + rd(d, p, 2);
    auto word = [&] {
        string r;
        while (p < d.size() && d[p] && r.size() < 9) r += d[p++];
        p++;
        return r;
    };
    string n;
    if (f & 8) n = word();
    if (f & 16) n += "." + word();
    if (!n.empty() && n.find('/') == string::npos && n[0] != '.') name = upper(n);
    size_t ip = at;
    uint32_t buf = 0;
    int have = 0;
    // The next k bits, highest first. Up to 4 zero bytes may be read past the end, since bits come in whole
    // bytes.
    auto bits = [&](int k) -> uint32_t {
        while (have < k) {
            if (ip >= d.size() + 4) throw std::runtime_error("a packed file is damaged");
            buf = buf << 8 | (ip < d.size() ? (uint8_t)d[ip] : 0);
            ip++;
            have += 8;
        }
        have -= k;
        return buf >> have & ((1u << k) - 1);
    };

    // A Huffman code: count[l] symbols have l bits; sym lists the symbols, short codes first.
    struct Tree {
        int count[17] = {};
        vector<int> sym;
    };

    // How each code table is stored. Six numbers are there, five tables use one.
    int kind[6];
    for (int &k : kind) k = bits(4);
    // Reads the code length of each of num symbols. The way k:
    //   0  all have the length `flat`          3  4 bits for each
    //   1  0 same as before, 10 one more, 11 and 4 bits: a new length
    //   2  2 bits: one less, same, one more, or 4 bits with a new length
    auto tree = [&](int k, int num, int flat) {
        vector<int> L;
        int c = 0;
        if (k == 0)
            L.assign(num, flat);
        else if (k == 3)
            for (int i = 0; i < num; i++) L.push_back(bits(4));
        else if (k == 1 || k == 2) {
            L.push_back(c = bits(4));
            while ((int)L.size() < num) {
                if (k == 1) {
                    if (bits(1)) c = bits(1) ? bits(4) : c + 1;
                } else {
                    int q = bits(2);
                    c = q == 3 ? bits(4) : c + q - 1;
                }
                L.push_back(c);
            }
        } else
            throw std::runtime_error("a packed file is damaged");
        Tree t;
        for (int l = 1; l <= 16; l++)
            for (int i = 0; i < num; i++)
                if (L[i] == l) {
                    t.count[l]++;
                    t.sym.push_back(i);
                }
        return t;
    };
    // m1, m2: length of a repeated piece (0: single bytes follow), ll: how many single bytes, of: upper bits
    // of the distance, li: the single bytes.
    Tree m1 = tree(kind[0], 16, 4), m2 = tree(kind[1], 16, 4), ll = tree(kind[2], 32, 5),
         of = tree(kind[3], 64, 6), li = tree(kind[4], 256, 8);
    // Reads one symbol: adds bit after bit until the code is one of its length.
    auto huff = [&](const Tree &t) {
        int code = 0, first = 0, index = 0;
        for (int l = 1; l <= 16; l++) {
            code |= bits(1);
            int c = t.count[l];
            if (code - first < c) return t.sym[index + code - first];
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        throw std::runtime_error("a packed file is damaged");
    };
    // The output starts with the window, 4096 spaces, which are cut off at the end.
    string o(4096, ' ');
    o.reserve(size + 4200);
    // After a run of single bytes a repeated piece uses table m2, except after a run of the full length 32.
    bool run = false;
    while (o.size() < size + 4096) {
        int l = huff(run ? m2 : m1);
        if (l) {
            // A piece of l + 2 bytes from `a` bytes back. It may overlap its own end, so byte by byte.
            l += 2;
            run = false;
            int a = huff(of) << 6;
            a |= bits(6);
            if (!a) a = 4096;
            while (l--) o += o[o.size() - a];
        } else {
            l = huff(ll) + 1;
            run = l != 32;
            while (l--) o += (char)huff(li);
        }
    }
    return o.substr(4096, size);
}

// File name -> contents.
using Files = std::map<string, string>;

// Adds one file to `out`, unpacked and with its real name. The first of two files with the same name stays.
static void keep(Files &out, string name, string d) {
    name = upper(name);
    if (d.compare(0, 4, "SZDD") == 0) {
        char c;
        d = szdd(d, c);
        // Setup files end with "_" in place of the last letter.
        if (!name.empty() && name.back() == '_') name.back() = c ? toupper((unsigned char)c) : '_';
    } else if (d.compare(0, 4, "KWAJ") == 0)
        d = kwaj(d, name);
    else if (d.compare(0, 3, "SZ ") == 0)
        throw std::runtime_error(name + " is packed in a way One31 does not know");
    out.emplace(name, std::move(d));
}

// Is this the image of a floppy disk? 160 KB to 3 MB, a jump at the start of the boot sector, 512 bytes per
// sector, and a FAT.
static bool isImage(const string &b) {
    return b.size() >= 160 * 1024 && b.size() <= 3 << 20 &&
           ((uint8_t)b[0] == 0xeb || (uint8_t)b[0] == 0xe9) && rd(b, 11, 2) == 512 && rd(b, 22, 2);
}

// All files of a FAT12 image, also those in folders.
//
// Boot sector: 13 sectors per cluster, 14 sectors before the FAT, 16 number of FATs, 17 entries in the root
// folder, 22 sectors per FAT. fat, ro, da: where the FAT, the root folder and the data start, in bytes.
static Files readImage(const string &b) {
    Files out;
    size_t spc = rd(b, 13, 1), res = rd(b, 14, 2), nf = rd(b, 16, 1), roots = rd(b, 17, 2),
           spf = rd(b, 22, 2), fat = res * 512, ro = (res + nf * spf) * 512, da = ro + roots * 32;
    if (!spc) throw std::runtime_error("not a readable disk");
    // The cluster after c. Two entries of 12 bits share 3 bytes.
    auto next = [&](uint32_t c) {
        return (rd(b, fat + c * 3 / 2, 2) >> (c & 1 ? 4 : 0)) & 0xfff;
    };
    // The contents of all clusters from c on. More than 4096 means that the chain runs in a circle.
    auto chain = [&](uint32_t c) {
        string o;
        for (int n = 0; c >= 2 && c < 0xff0; c = next(c)) {
            if (n++ > 4096) throw std::runtime_error("the disk is damaged");
            size_t at = da + (c - 2) * spc * 512;
            if (at + spc * 512 > b.size()) throw std::runtime_error("the disk is incomplete");
            o.append(b, at, spc * 512);
        }
        return o;
    };
    // Reads a folder: entries of 32 bytes with the name (8 + 3), 11 attributes, 26 first cluster, 28 size.
    std::function<void(const string &, int)> walk = [&](const string &d, int deep) {
        for (size_t i = 0; i + 32 <= d.size() && d[i]; i += 32) {
            uint8_t at = d[i + 11];
            // Deleted (E5h), the name of the disk (attribute 8), "." and "..".
            if ((uint8_t)d[i] == 0xe5 || at & 8 || d[i] == '.') continue;
            auto part = [&](int a, int n) {
                string s = d.substr(i + a, n);
                return s.substr(0, s.find_last_not_of(' ') + 1);
            };
            string n = part(0, 8), x = part(8, 3);
            if (!x.empty()) n += "." + x;
            if (n.find('/') != string::npos) continue;
            string c = chain(rd(d, i + 26, 2));
            // Attribute 16: a folder. Four levels are enough and end any circle.
            if (at & 16) {
                if (deep < 4) walk(c, deep + 1);
                continue;
            }
            // The last cluster is only partly used.
            size_t z = rd(d, i + 28, 4);
            if (z > c.size()) throw std::runtime_error("the disk is incomplete");
            c.resize(z);
            keep(out, n, c);
        }
    };
    if (da > b.size()) throw std::runtime_error("the disk is incomplete");
    walk(b.substr(ro, da - ro), 0);
    return out;
}

// See setup.h. A folder may hold images, or the files of copied disks. The second needs SETUP.INF, or else
// any folder with files would do.
string Disks::add(const string &path) {
    try {
        std::error_code e;
        Files got;
        string b;
        string name = fs::path(path).filename().string();
        if (fs::is_directory(path, e)) {
            vector<string> img, plain;
            int seen = 0;
            for (auto i =
                     fs::recursive_directory_iterator(path, fs::directory_options::skip_permission_denied, e);
                i != fs::recursive_directory_iterator(); i.increment(e)) {
                // Limits, in case the user drops a very large folder: 5000 entries, three folders deep.
                if (e || ++seen > 5000) break;
                if (i.depth() > 2) i.disable_recursion_pending();
                if (!i->is_regular_file(e) || i->path().filename().string()[0] == '.' ||
                    i->file_size(e) > 3 << 20)
                    continue;
                plain.push_back(i->path().string());
            }
            // By name, so that the result does not depend on the order in the file system.
            std::sort(plain.begin(), plain.end());
            bool copied = std::any_of(plain.begin(), plain.end(),
                [](auto &p) { return upper(fs::path(p).filename().string()) == "SETUP.INF"; });
            string bad;
            for (auto &p : plain) {
                if (!load(p, b)) continue;
                if (isImage(b)) {
                    string w = add(p);
                    if (!w.empty())
                        bad = w;
                    else
                        img.push_back(p);
                } else if (copied)
                    keep(got, fs::path(p).filename().string(), b);
            }
            if (img.empty() && got.empty())
                return bad.empty() ? "There are no disk images in “" + name + "”." : bad;
        } else {
            if (!load(path, b)) return "“" + name + "” cannot be read.";
            if (!isImage(b)) return "“" + name + "” is not an image of a floppy disk.";
            got = readImage(b);
        }
        // The numbered setup disks win over driver disks that bring files of the same name.
        bool main = std::any_of(got.begin(), got.end(),
            [](auto &f) { return std::regex_match(f.first, std::regex("DISK[1-9]")); });
        for (auto &[n, d] : got)
            if (main)
                files[n] = std::move(d);
            else
                files.emplace(n, std::move(d));
        return "";
    } catch (std::exception &x) {
        return "“" + fs::path(path).filename().string() + "”: " + x.what() + ".";
    }
}

// A text file from the disks without CR and without the end mark 1Ah. "" if it is not there.
static string text(const Files &f, const char *n) {
    auto i = f.find(n);
    string s = i == f.end() ? "" : i->second;
    s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
    while (!s.empty() && (s.back() == 26 || !s.back())) s.pop_back();
    return s;
}

// The lines of an INF or INI file by section, with lower case section names and without comments.
static std::map<string, vector<string>> sections(const string &t) {
    std::map<string, vector<string>> m;
    vector<string> *k = nullptr;
    std::istringstream i(t);
    string l;
    while (getline(i, l))
        if (!l.empty() && l[0] == '[')
            k = &m[lower(l.substr(1, l.find(']') - 1))];
        else if (k && l.find_first_not_of(" \t") != string::npos && l[0] != ';')
            k->push_back(l);
    return m;
}

// SETUP.INF says which file is on which disk, for example "3:CALC.EXE". A disk counts as missing when fewer
// than half of its files are here, so a few different files do not matter.
vector<string> Disks::missing() const {
    string t = text(files, "SETUP.INF");
    if (t.empty()) return {"Disk 1"};
    // Disk number -> files that are here, files it should have.
    std::map<string, std::pair<int, int>> n;
    std::set<string> seen;
    std::regex r("\\b([1-9]):([A-Za-z0-9_$~!-]+\\.[A-Za-z0-9_]+)");
    for (std::sregex_iterator i(t.begin(), t.end(), r), e; i != e; ++i) {
        string f = upper((*i)[2]);
        if (!seen.insert(string((*i)[1]) + f).second) continue;
        auto &c = n[(*i)[1]];
        c.second++;
        c.first += files.count(f);
    }
    vector<string> v;
    for (auto &[d, c] : n)
        if (c.first * 2 < c.second) v.push_back("Disk " + d);
    return v;
}

string Disks::problem() const {
    if (files.empty()) return "Add your Windows 3.1 or 3.11 setup disks.";
    string inf = text(files, "SETUP.INF");
    if (!inf.empty()) {
        if (inf.find("for Workgroups") != string::npos)
            return "These are disks of Windows for Workgroups. One31 needs plain Windows 3.1 or 3.11.";
        if (!std::regex_search(inf, std::regex("\\b3\\.1"))) return "These are not disks of Windows 3.1.";
    }
    // The sentence "Disk 2, Disk 5 and Disk 6 are still missing."
    auto m = missing();
    if (!m.empty()) {
        string s;
        for (size_t i = 0; i < m.size(); i++) s += (i ? i + 1 == m.size() ? " and " : ", " : "") + m[i];
        return s + (m.size() > 1 ? " are" : " is") + " still missing.";
    }
    // The files that Windows and this setup cannot do without.
    for (auto f : {"KRNL386.EXE", "USER.EXE", "GDI.EXE", "PROGMAN.EXE", "SYSTEM.SRC", "WIN.SRC",
             "CONTROL.SRC", "SYSTEM.DRV", "KEYBOARD.DRV", "TIMER.DRV", "MMSYSTEM.DLL", "V7VGA.DRV", "VGA.DRV",
             "VGASYS.FON", "VGAFIX.FON", "VGAOEM.FON"})
        if (!files.count(f)) return string("The file ") + f + " is not on these disks.";
    return "";
}

// ---- The display driver: pictures from the user's disks

// Our W31DISP.DRV comes without cursors, icons and button pictures, because those are Microsoft's. They are
// taken from the user's V7VGA.DRV, and the sizes and colors of window parts from VGA.DRV.
//
// These files have the NE format of 16-bit Windows. A header "NE" (its position is at byte 60 of the file)
// leads to several tables. The resource table is a shift count s and then, for each type: the type, a count,
// 4 bytes, and for each resource an entry of 12 bytes: position >> s, length >> s, flags, number, 4 bytes.
// A type or number with the bit 8000h is a number, without it the position of a name.

// One resource. entry: where its entry starts in the resource table.
struct Res {
    size_t entry;
    uint16_t type, id;
};

static vector<Res> resources(const string &t) {
    vector<Res> v;
    size_t k = 2;
    while (uint16_t ty = rd(t, k, 2)) {
        int n = rd(t, k + 2, 2);
        k += 8;
        for (; n--; k += 12) v.push_back({k, ty, (uint16_t)rd(t, k + 6, 2)});
    }
    return v;
}

// The resource table of file v. It ends where the table of names begins.
static string resTable(const string &v) {
    size_t ne = rd(v, 60, 4), a = ne + rd(v, ne + 36, 2), b = ne + rd(v, ne + 38, 2);
    if (b <= a || b > v.size()) throw std::runtime_error("the file is damaged");
    return v.substr(a, b - a);
}

// Puts the driver together. base: our driver without resources, v7 and vga: the user's two drivers.
static string displayDriver(const string &base, const string &v7, const string &vga) {
    string t = resTable(v7), t2 = resTable(vga);
    int sh = rd(t, 0, 2), sh2 = rd(t2, 0, 2);
    auto r = resources(t);
    // The data of the resource with the entry e in table tab of file f, s: the shift count.
    auto blob = [](const string &f, const string &tab, size_t e, int s) {
        size_t o = rd(tab, e, 2) << s, l = rd(tab, e + 2, 2) << s;
        if (o + l > f.size()) throw std::runtime_error("the file is damaged");
        return f.substr(o, l);
    };
    if (sh != 4) throw std::runtime_error("not the expected V7VGA.DRV");
    std::map<std::pair<int, int>, size_t> at;
    for (auto &x : r) at[{x.type, x.id}] = x.entry;
    // V7VGA.DRV has two sets of pictures. Those for small fonts are numbered 2000 higher, and these are
    // wanted, so the two sets change places. 8002h: bitmaps. A type with a name counts as well.
    for (auto &x : r)
        if (x.type == 0x8002 || !(x.type & 0x8000)) {
            auto w = at.find({x.type, ((x.id + 2000) & 0x7fff) | 0x8000});
            if (w != at.end())
                for (int i = 0; i < 4; i++) std::swap(t[x.entry + i], t[w->second + i]);
        }
    // The sizes and colors: the resource of 112 bytes with the number 1 under a named type.
    string cfg;
    for (auto &x : resources(t2))
        if (!(x.type & 0x8000) && x.id == 0x8001 && (rd(t2, x.entry + 2, 2) << sh2) == 112)
            cfg = blob(vga, t2, x.entry, sh2);
    if (cfg.empty()) throw std::runtime_error("not the expected VGA.DRV");
    // All data with their entries, but with VGA.DRV's sizes in place of V7VGA.DRV's.
    vector<std::pair<size_t, string>> b;
    for (auto &x : r)
        b.push_back({x.entry, !(x.type & 0x8000) && x.id == 0x8001 ? cfg : blob(v7, t, x.entry, sh)});
    // Our driver as tools/mkdrv.py makes it: header at 80h, one segment. The resource table goes in after the
    // segment table, at `in`, and everything behind it moves back.
    const size_t ne = 0x80, in = ne + 0x48;
    string o = base.substr(0, in);
    // non, end: the last table of the header, d0: the segment's data.
    size_t non = rd(base, ne + 44, 4), end = non + rd(base, ne + 32, 2), d0 = rd(base, ne + 64, 2) << 4;
    o += t + base.substr(in, end - in);
    // Header fields with positions of the tables behind the insertion: 4 entry points, 38 names, 40 modules,
    // 42 imported names; from the start of the header. 44: the last table, from the start of the file.
    for (int f : {4, 38, 40, 42}) wr(o, ne + f, rd(o, ne + f, 2) + t.size(), 2);
    wr(o, ne + 44, non + t.size(), 4);
    // 52 and 64: number of resources, and position of the segment. Data start at multiples of 16 (shift 4).
    wr(o, ne + 52, b.size(), 2);
    auto pad = [&] {
        o.resize((o.size() + 15) & ~15);
    };
    pad();
    wr(o, ne + 64, o.size() >> 4, 2);
    o += base.substr(d0);
    pad();
    // The pictures, each entered in its place in the table.
    for (auto &[e, x] : b) {
        wr(o, in + e, o.size() >> 4, 2);
        o += x;
    }
    return o;
}

// ---- Patches, made on the user's copy; the original stays next to it as .OLD

// TIMER.DRV relies on WIN386 in enhanced mode, and we have none. This makes it take its standard mode half.
// It looks for "mov ax, ...; test ax, 20h" and makes the test "test ax, 0", which is never true.
// True if something was changed.
static bool patchTimer(string &b) {
    int n = 0;
    for (size_t i = 3; i + 3 <= b.size(); i++)
        if (!memcmp(&b[i], "\xa9\x20\0", 3) && (uint8_t)b[i - 3] == 0xb8) {
            b[i + 1] = 0;
            n++;
        }
    return n;
}

// Earlier versions did this to the 3.10 kernel, for memory blocks of up to 64 MB. It is only used to
// recognize such a kernel and put the original back; see prepareDrive.
//
// at: position in a code segment that starts at 1620h in the file. from, to: bytes before and after.
// cave: the added code, in the place of a routine at 9569h.
static bool patchKernel(string &d) {
    static const uint8_t cave[] = {0xf6, 0xc4, 0x0f, 0x75, 0x22, 0x36, 0x66, 0x81, 0x3f, 0, 0, 0xff, 0, 0x76,
        0x18, 0x36, 0x66, 0x81, 0x3f, 0, 0, 0, 4, 0x77, 0x0e, 0x36, 0x66, 0x8b, 0x1f, 0x66, 0x83, 0xc3, 0x0f,
        0x80, 0xe3, 0xf0, 0xe9, 8, 0x77, 0xe9, 0xe9, 0x76, 0xe8, 0x48, 0xaa, 0x66, 0x81, 0xfa, 0, 0, 0xff, 0,
        0x76, 6, 0x66, 0xba, 0, 0, 0xff, 0, 0xc3};

    struct P {
        int at;
        string from, to;
    };

    const string lim("\0\0\0\4", 4), old("\0\0\xff\0", 4);
    // A near call at `at` to `to`: E8h and the distance from the next instruction.
    auto rel = [](int at, int to) {
        uint16_t v = to - at - 3;
        return string{(char)0xe8, (char)v, (char)(v >> 8)};
    };
    const P p[] = {{0xd52, rel(0xd52, 0xc7c), rel(0xd52, 0x9569)},
        {0x113f, rel(0x113f, 0x3fde), rel(0x113f, 0x9569 + 42)}, {0x3fef, old, lim},
        {0x4025, "\x66\x81\xfb" + old, "\x66\x81\xfb" + lim}, {0x400e, old, lim},
        {0x9569, string("\xc8\4\0\0\x56", 5), string((const char *)cave, sizeof cave)}};
    if (d.size() != 75490) return false;
    for (auto &x : p)
        if (d.compare(0x1620 + x.at, x.from.size(), x.from)) return false;
    for (auto &x : p) d.replace(0x1620 + x.at, x.to.size(), x.to);
    return true;
}

// Applies `patch` to file f. The original is kept as .OLD first. The new file gets its name only when it is
// complete.
static void patchFile(const string &f, bool (*patch)(string &)) {
    string s;
    if (!load(f, s)) return;
    string o = s;
    if (!patch(s)) return;
    std::error_code e;
    string bak = fs::path(f).replace_extension(".OLD").string();
    if (!fs::exists(bak, e) && !save(bak, o)) return;
    if (save(f + ".new", s)) fs::rename(f + ".new", f, e);
}

bool hasWindows(const string &drive) {
    std::error_code e;
    return !drive.empty() && fs::exists(drive + "/WINDOWS/SYSTEM/KRNL386.EXE", e) &&
           fs::exists(drive + "/WINDOWS/PROGMAN.EXE", e);
}

// See setup.h. Runs before every start, so each step must do nothing when its work is done already.
void prepareDrive(const string &drive) {
    string w = drive + "/WINDOWS", s = w + "/SYSTEM", a, b;
    std::error_code e;
    if (!hasWindows(drive)) return;
    // 1. Our 16-bit files, when they are new. The display driver is put together with the user's pictures
    // first.
    for (auto &f : fs::directory_iterator(toolDir(), e)) {
        string n = f.path().filename().string(), to = s + "/" + n;
        if (n[0] == '.' || !load(f.path().string(), a)) continue;
        if (n == "W31DISP.DRV") try {
                string v, g;
                if (!load(s + "/V7VGA.DRV", v) || !load(s + "/VGA.DRV", g)) continue;
                a = displayDriver(a, v, g);
            } catch (std::exception &x) {
                fprintf(stderr, "W31DISP.DRV: %s\n", x.what());
                continue;
            }
        if (!load(to, b) || a != b) {
            save(to, a);
            fprintf(stderr, "%s is new\n", n.c_str());
        }
    }
    // 2. Our settings under the names the project had before.
    for (auto file : {"/SYSTEM.INI", "/WIN.INI", "/PROGMAN.INI"})
        for (string was : {"[neo31]", "[win31native]", "[win31core]"})
            if (load(w + file, a)) {
                // l has one character more in front than a, so the "\n" found in l is at the place of the "["
                // in a.
                string l = "\n" + lower(a);
                size_t p = l.find("\n" + was);
                if (p == string::npos || l.find("\n[one31]") != string::npos) continue;
                a.replace(p, was.size(), "[one31]");
                save(w + file, a);
            }
    // 3. The timer driver.
    patchFile(s + "/TIMER.DRV", patchTimer);
    // 4. A kernel that an earlier version has patched: the kept original takes its place again.
    if (string k = s + "/KRNL386.EXE", old = s + "/KRNL386.OLD"; load(k, a) && load(old, b)) {
        string t = b;
        if (patchKernel(t) && t == a) {
            fs::rename(old, k, e);
            if (!e) fprintf(stderr, "KRNL386.EXE is the original again\n");
        }
    }
    // 5. Program Manager starts our helper W31CTL.EXE, which lets the Mac ask Windows to exit: the line load=
    // in the section [windows] of WIN.INI, after other programs that are there already.
    if (load(w + "/WIN.INI", a)) {
        size_t sec = lower(a).find("[windows]"), end = sec == string::npos ? sec : a.find("\n[", sec);
        b = lower(a);
        size_t p = sec == string::npos ? sec : b.find("\nload=", sec);
        if (p != string::npos && p < end) {
            size_t q = a.find_first_of("\r\n", p + 1);
            if (q == string::npos) q = a.size();
            if (b.substr(p, q - p).find("w31ctl") == string::npos) {
                a.insert(q, a[q - 1] == '=' ? "w31ctl.exe" : " w31ctl.exe");
                save(w + "/WIN.INI", a);
            }
        } else if (sec != string::npos) {
            a.insert(sec + 9, "\r\nload=w31ctl.exe");
            save(w + "/WIN.INI", a);
        }
    }
}

// ---- Laying the files out as an installed Windows
static string crlf(const string &s) {
    string o;
    for (char c : s) {
        if (c == '\n') o += '\r';
        o += c;
    }
    return o;
}

// SYSTEM.INI from the template SYSTEM.SRC of the disks: the values that Setup would fill in, with
// ours for display, mouse and sound, and our own section.
static string systemIni(const string &src) {
    static const std::map<string, string> boot = {{"shell", "progman.exe"}, {"display.drv", "w31disp.drv"},
        {"system.drv", "system.drv"}, {"comm.drv", "comm.drv"}, {"network.drv", ""},
        {"oemfonts.fon", "vgaoem.fon"}, {"fonts.fon", "vgasys.fon"}, {"fixedfon.fon", "vgafix.fon"},
        {"386grabber", "vga.3gr"}, {"286grabber", "vgacolor.2gr"}, {"mouse.drv", "w31mouse.drv"},
        {"keyboard.drv", "keyboard.drv"}, {"sound.drv", "mmsound.drv"}, {"language.dll", ""},
        {"taskman.exe", "taskman.exe"}, {"drivers", "mmsystem.dll"}};
    std::istringstream i(src);
    string l, sec, o;
    while (getline(i, l)) {
        if (!l.empty() && l[0] == '[') sec = lower(l.substr(0, l.find(']') + 1));
        string k = l.substr(0, l.find('='));
        k = k.substr(0, k.find_last_not_of(" \t") + 1);
        bool eq = l.find('=') != string::npos;
        if (sec == "[boot]" && eq && boot.count(k)) l = k + "=" + boot.at(k);
        // Replaced by the lines for our sound driver below.
        if (sec == "[drivers]" && (lower(k) == "wave" || lower(k) == "midi" || lower(k) == "midimapper"))
            continue;
        // An enhanced keyboard with 101 or 102 keys.
        if (sec == "[keyboard]" && k == "type") l = "type=4";
        if (sec == "[keyboard]" && k == "subtype") l = "subtype=";
        o += l + "\n";
        if (lower(l) == "[drivers]") o += "wave=w31snd.drv\nmidi=w31snd.drv\nmidimapper=w31map.drv\n";
    }
    return crlf(o.substr(0, o.find_last_not_of(" \t\n") + 1) + "\n\n[one31]\nscreen=1024x768\ncolors=256\n");
}

// WIN.INI from the template WIN.SRC. The section [fonts] is made new, with those fonts that `have` knows.
static string winIni(string t, const std::function<bool(const string &)> &have) {
    static const char *const f[][2] = {{"Arial (TrueType)", "ARIAL.FOT"},
        {"Arial Bold (TrueType)", "ARIALBD.FOT"}, {"Arial Bold Italic (TrueType)", "ARIALBI.FOT"},
        {"Arial Italic (TrueType)", "ARIALI.FOT"}, {"Courier New (TrueType)", "COUR.FOT"},
        {"Courier New Bold (TrueType)", "COURBD.FOT"}, {"Courier New Bold Italic (TrueType)", "COURBI.FOT"},
        {"Courier New Italic (TrueType)", "COURI.FOT"}, {"Times New Roman (TrueType)", "TIMES.FOT"},
        {"Times New Roman Bold (TrueType)", "TIMESBD.FOT"},
        {"Times New Roman Bold Italic (TrueType)", "TIMESBI.FOT"},
        {"Times New Roman Italic (TrueType)", "TIMESI.FOT"}, {"WingDings (TrueType)", "WINGDING.FOT"},
        {"Symbol (TrueType)", "SYMBOL.FOT"}, {"MS Sans Serif 8,10,12,14,18,24 (VGA res)", "SSERIFE.FON"},
        {"Courier 10,12,15 (VGA res)", "COURE.FON"}, {"MS Serif 8,10,12,14,18,24 (VGA res)", "SERIFE.FON"},
        {"Symbol 8,10,12,14,18,24 (VGA res)", "SYMBOLE.FON"}, {"Small Fonts (VGA res)", "SMALLE.FON"},
        {"Roman (Plotter)", "ROMAN.FON"}, {"Script (Plotter)", "SCRIPT.FON"},
        {"Modern (Plotter)", "MODERN.FON"}};
    size_t a = lower(t).find("\n[fonts]");
    if (a != string::npos) {
        size_t b = t.find("\n[", a + 1);
        t.erase(a + 1, b == string::npos ? string::npos : b - a);
    }
    t = t.substr(0, t.find_last_not_of(" \t\n") + 1) + "\n\n[fonts]\n";
    for (auto &x : f)
        if (have(x[1])) t += string(x[0]) + "=" + x[1] + "\n";
    return crlf(t);
}

// The script that makes the program groups, in the language of SCRIPT files (host.cpp). It types the names
// from SETUP.INF into Program Manager's own dialogs. Not there: MS-DOS Prompt and Windows Setup, which cannot
// work here.
static string groupScript(const string &inf) {
    auto s = sections(inf);
    // First File > Run: SETUP.REG registers the file types.
    string o = "wait 500\nkey alt+f\ntext r\nwait 200\ntext regedit /s setup.reg\nkey enter\nwait 1000\n";
    // The sections of SETUP.INF and the group names. The last group stays open.
    static const char *const g[][2] = {
        {"group1", "StartUp"}, {"group5", "Games"}, {"group4", "Accessories"}, {"group3", "Main"}};
    bool first = true;
    // A line in such a section begins with: "Title", FILE.EXE
    std::regex r("\"([^\"]+)\"\\s*,\\s*([^,\\s]+).*");
    for (auto &x : g) {
        o += "key alt+f\ntext n\nwait 200\n";
        // Alt+G: a program group, not a program.
        if (!first) o += "key alt+g\nkey enter\nwait 200\n";
        first = false;
        o += string("text ") + x[1] + "\nkey enter\nwait 300\n";
        for (auto &l : s[x[0]]) {
            std::smatch m;
            if (!std::regex_match(l, m, r)) continue;
            string p = upper(m[2]);
            if (p == "DOSPRMPT.PIF" || p == "SETUP.EXE") continue;
            o += "key alt+f\ntext n\nwait 200\nkey enter\nwait 200\ntext " + string(m[1]) +
                 "\nkey tab\ntext " + lower(p) + "\nkey enter\nwait 400\n";
        }
        if (string(x[1]) != "Main") o += "key ctrl+f4\nwait 200\n";
    }
    // Exit Windows, and confirm it.
    return o + "key alt+f\ntext x\nwait 300\nkey enter\nwait 5000\nend\n";
}

// Runs Windows on `drive` without a window, driven by the file `script`. Returns the exit code, -1 if it
// could not start or crashed, -2 if it took longer than `seconds`. Messages go to setup.log on the drive.
static int runHidden(const string &drive, const string &script, int seconds) {
    vector<string> env;
    // The environment without the variables for our own tests.
    for (char **e = environ; *e; e++) {
        string v = *e;
        bool ours = false;
        for (auto n : {"SCRIPT=", "SCREEN=", "COLORS=", "TRACE=", "CHECK=", "SCRIPT2=", "UITEST="})
            ours |= !v.compare(0, strlen(n), n);
        if (!ours) env.push_back(v);
    }
    env.push_back("SCRIPT=" + script);
    env.push_back("SCREEN=1024x768");
    vector<char *> ep;
    for (auto &x : env) ep.push_back(x.data());
    ep.push_back(nullptr);
    // 30000 million instructions as a limit; see main in app.mm. One31Core takes other arguments, so the
    // setup has to run in One31.
    string exe = exePath(), d = drive, lim = "30000";
    char *av[] = {exe.data(), d.data(), lim.data(), nullptr};
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    string log = drive + "/setup.log";
    posix_spawn_file_actions_addopen(&fa, 2, log.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    pid_t p;
    int r = posix_spawn(&p, exe.c_str(), &fa, nullptr, av, ep.data());
    posix_spawn_file_actions_destroy(&fa);
    if (r) return -1;
    for (int i = 0; i < seconds * 10; i++) {
        int st;
        if (waitpid(p, &st, WNOHANG) == p) return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        usleep(100000);
    }
    kill(p, SIGKILL);
    waitpid(p, nullptr, 0);
    return -2;
}

// See setup.h. Works in the folder `drive`.partial and gives it the real name at the end.
string installWindows(
    const Disks &k, const string &drive, const std::function<void(double, const string &)> &progress) {
    std::error_code e;
    string why = k.problem();
    if (!why.empty()) return why;
    if (fs::exists(drive, e) && !fs::is_empty(drive, e))
        return "“" + drive + "” is not empty. One31 does not install over other files.";
    string tmp = drive + ".partial";
    fs::remove_all(tmp, e);
    auto fail = [&](const string &s) {
        fs::remove_all(tmp, e);
        return s;
    };
    string w = tmp + "/WINDOWS", s = w + "/SYSTEM";
    for (auto d : {s, tmp + "/TEMP", tmp + "/disks"})
        if (!fs::create_directories(d, e) && e)
            return fail("The folder for the C: drive cannot be made: " + e.message() + ".");
    // Below 60 MB the setup does not begin.
    if (fs::space(tmp, e).available < 60u << 20) return fail("There is not enough free space.");
    // Where the files go: sys and the extensions in sx to WINDOWS\SYSTEM, the extensions in wx to WINDOWS.
    // Every file is also kept in C:\DISKS.
    static const std::set<string> sys = {"KRNL386.EXE", "KRNL286.EXE", "USER.EXE", "GDI.EXE", "DOSX.EXE",
                                      "WIN386.EXE", "DSWAP.EXE", "WSWAP.EXE", "SYSEDIT.EXE", "WINOLDAP.MOD",
                                      "WINOA386.MOD", "MMTASK.TSK"},
                                  sx = {"DRV", "DLL", "FON", "FOT", "TTF", "CPL", "2GR", "3GR", "386"},
                                  wx = {"EXE", "HLP", "BMP", "WRI", "WAV", "MID", "SCR", "DAT", "REG", "INF"};
    size_t n = 0;
    for (auto &[f, d] : k.files) {
        if (n++ % 8 == 0) progress(.5 * n / k.files.size(), "Copying files…");
        string x = f.substr(f.rfind('.') + 1);
        bool ok = save(tmp + "/disks/" + f, d);
        if (sys.count(f) || sx.count(x))
            ok &= save(s + "/" + f, d);
        else if (wx.count(x))
            ok &= save(w + "/" + f, d);
        if (!ok) return fail("The file " + f + " cannot be written.");
    }
    // The settings files.
    if (!save(w + "/SYSTEM.INI", systemIni(text(k.files, "SYSTEM.SRC"))) ||
        !save(w + "/WIN.INI",
            winIni(text(k.files, "WIN.SRC"), [&](const string &f) { return fs::exists(s + "/" + f, e); })) ||
        !save(w + "/CONTROL.INI", k.files.at("CONTROL.SRC")))
        return fail("The settings files cannot be written.");
    prepareDrive(tmp);
    if (!fs::exists(s + "/W31DISP.DRV", e))
        return fail("The display driver cannot be made from these disks.");
    // The first start, which makes the program groups.
    progress(.6, "Starting Windows and making the program groups…");
    if (!save(tmp + "/groups.txt", groupScript(text(k.files, "SETUP.INF"))))
        return fail("The settings files cannot be written.");
    int r = runHidden(tmp, tmp + "/groups.txt", 120);
    // It worked if Program Manager knows the four groups. The log's end tells what happened if not.
    string ini;
    load(w + "/PROGMAN.INI", ini);
    int groups = 0;
    for (size_t p = 0; (p = upper(ini).find(".GRP", p)) != string::npos; p++) groups++;
    if (groups < 4) {
        string log;
        load(tmp + "/setup.log", log);
        size_t t = log.size() > 300 ? log.size() - 300 : 0;
        fprintf(stderr, "setup: exit %d, %d groups\n%s\n", r, groups, log.substr(t).c_str());
        return fail("Windows did not start for its first run. One31 is tested with the English Windows 3.1.");
    }
    fs::remove(tmp + "/groups.txt", e);
    fs::remove(tmp + "/setup.log", e);
    // Everything is there: the folder gets its real name.
    progress(.95, "Finishing…");
    if (fs::exists(drive, e)) fs::remove(drive, e);
    fs::rename(tmp, drive, e);
    if (e) return fail("The C: drive cannot be put in place: " + e.message() + ".");
    progress(1, "Windows is ready.");
    return "";
}
