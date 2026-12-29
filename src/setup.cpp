// Installs Windows 3.1 from the user's own setup disks. Our 16-bit files come with the app; everything of Microsoft's is read from
// the user's disks, and changed (timer driver, pictures of the display driver) only on the user's Mac.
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

static string exePath() {
    char b[4096];
    uint32_t n = sizeof b;
    if (_NSGetExecutablePath(b, &n)) return "";
    std::error_code e;
    return fs::weakly_canonical(b, e).string();
}

string toolDir() {
    fs::path p = fs::path(exePath()).parent_path();
    std::error_code e;
    return (fs::exists(p / "../Resources/drivers", e) ? p / "../Resources/drivers" : p / "drivers").string();
}

// ---- the disks: FAT12 pictures, with files packed by Microsoft's COMPRESS (SZDD in 3.1, KWAJ in 3.11)
static string szdd(const string &d, char &last) {
    last = d.size() > 9 ? d[9] : 0;
    size_t size = rd(d, 10, 4), i = 14;
    if (size > 16 << 20) throw std::runtime_error("a packed file is damaged");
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

// KWAJ, the other packing of COMPRESS (Windows 3.11): Huffman codes over a 4 KB window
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

    struct Tree {
        int count[17] = {};
        vector<int> sym;
    };

    int kind[6];
    for (int &k : kind) k = bits(4);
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
    Tree m1 = tree(kind[0], 16, 4), m2 = tree(kind[1], 16, 4), ll = tree(kind[2], 32, 5),
         of = tree(kind[3], 64, 6), li = tree(kind[4], 256, 8);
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
    string o(4096, ' ');
    o.reserve(size + 4200);
    bool run = false;
    while (o.size() < size + 4096) {
        int l = huff(run ? m2 : m1);
        if (l) {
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

using Files = std::map<string, string>;

static void keep(Files &out, string name, string d) {
    name = upper(name);
    if (d.compare(0, 4, "SZDD") == 0) {
        char c;
        d = szdd(d, c);
        if (!name.empty() && name.back() == '_') name.back() = c ? toupper((unsigned char)c) : '_';
    } else if (d.compare(0, 4, "KWAJ") == 0)
        d = kwaj(d, name);
    else if (d.compare(0, 3, "SZ ") == 0)
        throw std::runtime_error(name + " is packed in a way One31 does not know");
    out.emplace(name, std::move(d));
}

static bool isImage(const string &b) {
    return b.size() >= 160 * 1024 && b.size() <= 3 << 20 &&
           ((uint8_t)b[0] == 0xeb || (uint8_t)b[0] == 0xe9) && rd(b, 11, 2) == 512 && rd(b, 22, 2);
}

static Files readImage(const string &b) {
    Files out;
    size_t spc = rd(b, 13, 1), res = rd(b, 14, 2), nf = rd(b, 16, 1), roots = rd(b, 17, 2),
           spf = rd(b, 22, 2), fat = res * 512, ro = (res + nf * spf) * 512, da = ro + roots * 32;
    if (!spc) throw std::runtime_error("not a readable disk");
    auto next = [&](uint32_t c) {
        return (rd(b, fat + c * 3 / 2, 2) >> (c & 1 ? 4 : 0)) & 0xfff;
    };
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
    std::function<void(const string &, int)> walk = [&](const string &d, int deep) {
        for (size_t i = 0; i + 32 <= d.size() && d[i]; i += 32) {
            uint8_t at = d[i + 11];
            if ((uint8_t)d[i] == 0xe5 || at & 8 || d[i] == '.') continue;
            auto part = [&](int a, int n) {
                string s = d.substr(i + a, n);
                return s.substr(0, s.find_last_not_of(' ') + 1);
            };
            string n = part(0, 8), x = part(8, 3);
            if (!x.empty()) n += "." + x;
            if (n.find('/') != string::npos) continue;
            string c = chain(rd(d, i + 26, 2));
            if (at & 16) {
                if (deep < 4) walk(c, deep + 1);
                continue;
            }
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
                if (e || ++seen > 5000) break;
                if (i.depth() > 2) i.disable_recursion_pending();
                if (!i->is_regular_file(e) || i->path().filename().string()[0] == '.' ||
                    i->file_size(e) > 3 << 20)
                    continue;
                plain.push_back(i->path().string());
            }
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
        // the numbered setup disks win over driver disks that bring files of the same name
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

static string text(const Files &f, const char *n) {
    auto i = f.find(n);
    string s = i == f.end() ? "" : i->second;
    s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
    while (!s.empty() && (s.back() == 26 || !s.back())) s.pop_back();
    return s;
}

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

vector<string> Disks::missing() const { // SETUP.INF says which file is on which disk
    string t = text(files, "SETUP.INF");
    if (t.empty()) return {"Disk 1"};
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
    auto m = missing();
    if (!m.empty()) {
        string s;
        for (size_t i = 0; i < m.size(); i++) s += (i ? i + 1 == m.size() ? " and " : ", " : "") + m[i];
        return s + (m.size() > 1 ? " are" : " is") + " still missing.";
    }
    for (auto f : {"KRNL386.EXE", "USER.EXE", "GDI.EXE", "PROGMAN.EXE", "SYSTEM.SRC", "WIN.SRC",
             "CONTROL.SRC", "SYSTEM.DRV", "KEYBOARD.DRV", "TIMER.DRV", "MMSYSTEM.DLL", "V7VGA.DRV", "VGA.DRV",
             "VGASYS.FON", "VGAFIX.FON", "VGAOEM.FON"})
        if (!files.count(f)) return string("The file ") + f + " is not on these disks.";
    return "";
}

// ---- our display driver borrows cursors, icons and button pictures from the user's V7VGA.DRV, sizes and colours from VGA.DRV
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

static string resTable(const string &v) {
    size_t ne = rd(v, 60, 4), a = ne + rd(v, ne + 36, 2), b = ne + rd(v, ne + 38, 2);
    if (b <= a || b > v.size()) throw std::runtime_error("the file is damaged");
    return v.substr(a, b - a);
}

static string displayDriver(const string &base, const string &v7, const string &vga) {
    string t = resTable(v7), t2 = resTable(vga);
    int sh = rd(t, 0, 2), sh2 = rd(t2, 0, 2);
    auto r = resources(t);
    auto blob = [](const string &f, const string &tab, size_t e, int s) {
        size_t o = rd(tab, e, 2) << s, l = rd(tab, e + 2, 2) << s;
        if (o + l > f.size()) throw std::runtime_error("the file is damaged");
        return f.substr(o, l);
    };
    if (sh != 4) throw std::runtime_error("not the expected V7VGA.DRV");
    std::map<std::pair<int, int>, size_t> at;
    for (auto &x : r) at[{x.type, x.id}] = x.entry;
    for (auto &x : r)
        if (x.type == 0x8002 || !(x.type & 0x8000)) {
            auto w = at.find({x.type, ((x.id + 2000) & 0x7fff) | 0x8000});
            if (w != at.end())
                for (int i = 0; i < 4; i++) std::swap(t[x.entry + i], t[w->second + i]);
        } // two sets of pictures; the one for small fonts is numbered 2000 higher
    string cfg;
    for (auto &x : resources(t2))
        if (!(x.type & 0x8000) && x.id == 0x8001 && (rd(t2, x.entry + 2, 2) << sh2) == 112)
            cfg = blob(vga, t2, x.entry, sh2);
    if (cfg.empty()) throw std::runtime_error("not the expected VGA.DRV");
    vector<std::pair<size_t, string>> b;
    for (auto &x : r)
        b.push_back({x.entry, !(x.type & 0x8000) && x.id == 0x8001 ? cfg : blob(v7, t, x.entry, sh)});
    // our driver without resources (tools/mkdrv.py): header at 80h, one segment; the table goes in after the segment table
    const size_t ne = 0x80, in = ne + 0x48;
    string o = base.substr(0, in);
    size_t non = rd(base, ne + 44, 4), end = non + rd(base, ne + 32, 2), d0 = rd(base, ne + 64, 2) << 4;
    o += t + base.substr(in, end - in);
    for (int f : {4, 38, 40, 42}) wr(o, ne + f, rd(o, ne + f, 2) + t.size(), 2);
    wr(o, ne + 44, non + t.size(), 4);
    wr(o, ne + 52, b.size(), 2);
    auto pad = [&] {
        o.resize((o.size() + 15) & ~15);
    };
    pad();
    wr(o, ne + 64, o.size() >> 4, 2);
    o += base.substr(d0);
    pad();
    for (auto &[e, x] : b) {
        wr(o, in + e, o.size() >> 4, 2);
        o += x;
    }
    return o;
}

// ---- one patch, made on the user's copy; the original stays next to it as .OLD
static bool patchTimer(string &
        b) { // in enhanced mode TIMER.DRV relies on WIN386; make it take its standard mode half (test ax,20h never true)
    int n = 0;
    for (size_t i = 3; i + 3 <= b.size(); i++)
        if (!memcmp(&b[i], "\xa9\x20\0", 3) && (uint8_t)b[i - 3] == 0xb8) {
            b[i + 1] = 0;
            n++;
        }
    return n;
}

static bool patchKernel(string &
        d) { // earlier versions did this to the 3.10 kernel (blocks of up to 64 MB). Only used to recognise it, see prepareDrive
    static const uint8_t cave[] = {0xf6, 0xc4, 0x0f, 0x75, 0x22, 0x36, 0x66, 0x81, 0x3f, 0, 0, 0xff, 0, 0x76,
        0x18, 0x36, 0x66, 0x81, 0x3f, 0, 0, 0, 4, 0x77, 0x0e, 0x36, 0x66, 0x8b, 0x1f, 0x66, 0x83, 0xc3, 0x0f,
        0x80, 0xe3, 0xf0, 0xe9, 8, 0x77, 0xe9, 0xe9, 0x76, 0xe8, 0x48, 0xaa, 0x66, 0x81, 0xfa, 0, 0, 0xff, 0,
        0x76, 6, 0x66, 0xba, 0, 0, 0xff, 0, 0xc3};

    struct P {
        int at;
        string from, to;
    };

    const string lim("\0\0\0\4", 4), old("\0\0\xff\0", 4);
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

void prepareDrive(const string &drive) {
    string w = drive + "/WINDOWS", s = w + "/SYSTEM", a, b;
    std::error_code e;
    if (!hasWindows(drive)) return;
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
    for (auto file : {"/SYSTEM.INI", "/WIN.INI", "/PROGMAN.INI"})
        for (string was : {"[neo31]", "[win31native]", "[win31core]"})
            if (load(w + file, a)) { // our settings under the names the project had before
                string l = "\n" + lower(a);
                size_t p = l.find("\n" + was);
                if (p == string::npos || l.find("\n[one31]") != string::npos) continue;
                a.replace(p, was.size(), "[one31]");
                save(w + file, a);
            }
    patchFile(s + "/TIMER.DRV", patchTimer);
    if (string k = s + "/KRNL386.EXE", old = s + "/KRNL386.OLD"; load(k, a) && load(old, b)) {
        string t = b;
        if (patchKernel(t) && t == a) {
            fs::rename(old, k, e);
            if (!e) fprintf(stderr, "KRNL386.EXE is the original again\n");
        }
    } // the kept original takes its place again
    if (load(
            w + "/WIN.INI", a)) { // Program Manager starts our helper, which lets the Mac ask Windows to exit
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

// ---- laying the files out as an installed Windows
static string crlf(const string &s) {
    string o;
    for (char c : s) {
        if (c == '\n') o += '\r';
        o += c;
    }
    return o;
}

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
        if (sec == "[drivers]" && (lower(k) == "wave" || lower(k) == "midi" || lower(k) == "midimapper"))
            continue;
        if (sec == "[keyboard]" && k == "type") l = "type=4";
        if (sec == "[keyboard]" && k == "subtype") l = "subtype=";
        o += l + "\n";
        if (lower(l) == "[drivers]") o += "wave=w31snd.drv\nmidi=w31snd.drv\nmidimapper=w31map.drv\n";
    }
    return crlf(o.substr(0, o.find_last_not_of(" \t\n") + 1) + "\n\n[one31]\nscreen=1024x768\ncolors=256\n");
}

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

static string groupScript(const string &
        inf) { // Setup's program groups, typed into Program Manager's own dialogs. Not there: MS-DOS Prompt and Windows Setup, which cannot work here
    auto s = sections(inf);
    string o = "wait 500\nkey alt+f\ntext r\nwait 200\ntext regedit /s setup.reg\nkey enter\nwait 1000\n";
    static const char *const g[][2] = {
        {"group1", "StartUp"}, {"group5", "Games"}, {"group4", "Accessories"}, {"group3", "Main"}};
    bool first = true;
    std::regex r("\"([^\"]+)\"\\s*,\\s*([^,\\s]+).*");
    for (auto &x : g) {
        o += "key alt+f\ntext n\nwait 200\n";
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
    return o + "key alt+f\ntext x\nwait 300\nkey enter\nwait 5000\nend\n";
}

static int runHidden(
    const string &drive, const string &script, int seconds) { // Windows without a window, driven by a script
    vector<string> env;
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
    if (fs::space(tmp, e).available < 60u << 20) return fail("There is not enough free space.");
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
    if (!save(w + "/SYSTEM.INI", systemIni(text(k.files, "SYSTEM.SRC"))) ||
        !save(w + "/WIN.INI",
            winIni(text(k.files, "WIN.SRC"), [&](const string &f) { return fs::exists(s + "/" + f, e); })) ||
        !save(w + "/CONTROL.INI", k.files.at("CONTROL.SRC")))
        return fail("The settings files cannot be written.");
    prepareDrive(tmp);
    if (!fs::exists(s + "/W31DISP.DRV", e))
        return fail("The display driver cannot be made from these disks.");
    progress(.6, "Starting Windows and making the program groups…");
    if (!save(tmp + "/groups.txt", groupScript(text(k.files, "SETUP.INF"))))
        return fail("The settings files cannot be written.");
    int r = runHidden(tmp, tmp + "/groups.txt", 120);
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
    progress(.95, "Finishing…");
    if (fs::exists(drive, e)) fs::remove(drive, e);
    fs::rename(tmp, drive, e);
    if (e) return fail("The C: drive cannot be put in place: " + e.message() + ".");
    progress(1, "Windows is ready.");
    return "";
}
