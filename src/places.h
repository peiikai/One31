// What the two modes and the screen sizes see differently in the shared settings files.
// Program Manager, File Manager and Control Panel come back where they were, but on the screen.
#pragma once
#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>
inline void bringWindow(const std::string &f, int sw, int sh) { using std::string;
    if (access(f.c_str(), F_OK)) return; std::ifstream i(f, std::ios::binary); std::stringstream b; b << i.rdbuf(); string s = b.str(); size_t p = 0; while (p < s.size() && strncasecmp(&s[p], "window=", 7)) { p = s.find('\n', p); if (p == string::npos) return; p++; } if (p >= s.size()) return;
    p += 7; int v[4], n = 0; char sep = s.find(',', p) < s.find('\r', p) ? ',' : ' '; if (sscanf(&s[p], sep == ',' ? "%d ,%d ,%d ,%d%n" : "%d %d %d %d%n", v, v + 1, v + 2, v + 3, &n) != 4) return;
    int w = v[2] - v[0], h = v[3] - v[1]; if (w <= 0 || h <= 0 || (v[0] > -8 && v[1] > -8 && v[2] < sw + 8 && v[3] < sh + 8)) return;
    w = std::min(w, sw); h = std::min(h, sh); v[0] = std::clamp(v[0], 0, sw - w); v[1] = std::clamp(v[1], 0, sh - h); char t[64]; snprintf(t, 64, sep == ',' ? "%d,%d,%d,%d" : "%d %d %d %d", v[0], v[1], v[0] + w, v[1] + h); s.replace(p, n, t); i.close(); std::ofstream(f, std::ios::binary) << s; }
inline void bringControl(const std::string &f, int sw, int sh) { using std::string; // the Control Panel keeps X, Y, W and H on lines of their own
    if (access(f.c_str(), F_OK)) return; std::ifstream i(f, std::ios::binary); std::stringstream b; b << i.rdbuf(); string s = b.str(); i.close(); size_t sec = s.find("[MMCPL]"); if (sec == string::npos) return; size_t end = s.find("\n[", sec); if (end == string::npos) end = s.size();
    auto val = [&](char k) { size_t p = s.find(string("\n") + k + "=", sec); return p < end ? atoi(&s[p + 3]) : -1; }; auto set = [&](char k, int v) { size_t p = s.find(string("\n") + k + "=", sec) + 3, e = s.find_first_of("\r\n", p); string t = std::to_string(v); s.replace(p, e - p, t); end += t.size() - (e - p); };
    int x = val('X'), y = val('Y'), w = val('W'), h = val('H'); if (x < 0 || y < 0 || w <= 0 || h <= 0 || (x + w <= sw && y + h <= sh)) return;
    set('X', std::max(0, std::min(x, sw - w))); set('Y', std::max(0, std::min(y, sh - h))); std::ofstream(f, std::ios::binary) << s; }
inline void bringBack(const std::string &windows, int sw, int sh) { bringWindow(windows + "/PROGMAN.INI", sw, sh); bringWindow(windows + "/WINFILE.INI", sw, sh); bringControl(windows + "/CONTROL.INI", sw, sh); }
// Program Manager keeps the pictures of the icons in its group files, in the colour depth of the screen, and shows them black and white in another.
// It makes them anew when it finds another display driver, so after a change of the depth it is told that.
inline void iconDepth(const std::string &windows, int depth) {
    std::string f = windows + "/PROGMAN.INI", s, l; { std::ifstream i(f, std::ios::binary); if (!i) return; std::stringstream b; b << i.rdbuf(); s = b.str(); } const std::string mark = "[one31]\r\nicons=" + std::to_string(depth) + "\r\n"; if (s.find(mark) != std::string::npos) return;
    size_t p = s.find("[one31]"); if (p != std::string::npos) { size_t e = s.find("\n[", p); s.erase(p, e == std::string::npos ? e : e + 1 - p); } while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back(); s += "\r\n\r\n" + mark;
    std::string k = s; for (char &c : k) c = tolower((unsigned char)c); p = k.find("\ndisplay.drv="); if (p != std::string::npos) { p += 13; s.replace(p, s.find_first_of("\r\n", p) - p, "changed"); } std::ofstream(f, std::ios::binary) << s; }
