// places.h: corrects Windows' settings files (.INI) before Windows starts.
//
// Both modes use the same C: drive, but not always the same screen size or number of colors. Two things
// that Windows saved during the last run can then be wrong for the next one:
//
//   1. Window positions. Program Manager, File Manager and Control Panel return to the place where they
//      were closed. On a smaller screen that place may not exist.   -> bringBack()
//   2. Icon pictures. Program Manager stores them for one color depth and shows them in black and white
//      at another.                                                  -> iconDepth()
//
// Call these only while Windows is not running: it reads the files at the start and may write them later.
// A missing file or setting is normal (a new drive has none yet), so every function then does nothing.

#pragma once

#include <algorithm>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>

// ---- Window positions

// Moves the window in the "Window=" line of file `f` back onto a screen of sw x sh pixels.
//
// The line holds four numbers and then more values that must stay as they are:
//   PROGMAN.INI   Window=60 40 700 520 1       left, top, right, bottom
//   WINFILE.INI   Window=60,40,640,480, , ,1   left, top, width, height
//
// FIXME: the code below takes the numbers of WINFILE.INI for right and bottom as well. A File Manager far
// to the right then looks as if it had a negative width and is not brought back.
inline void bringWindow(const std::string &f, int sw, int sh) {
    using std::string;

    if (access(f.c_str(), F_OK)) return;

    // Binary, so that the CR LF line ends survive.
    std::ifstream i(f, std::ios::binary);
    std::stringstream b;
    b << i.rdbuf();
    string s = b.str();

    // Go from line to line until one starts with "window=", in any mix of capitals.
    size_t p = 0;
    while (p < s.size() && strncasecmp(&s[p], "window=", 7)) {
        p = s.find('\n', p);
        if (p == string::npos) return;
        p++;
    }
    if (p >= s.size()) return;
    p += 7;

    // Read the four numbers. n becomes the length of their text, which is all that gets replaced below.
    int v[4], n = 0;
    char sep = s.find(',', p) < s.find('\r', p) ? ',' : ' ';
    if (sscanf(&s[p], sep == ',' ? "%d ,%d ,%d ,%d%n" : "%d %d %d %d%n", v, v + 1, v + 2, v + 3, &n) != 4)
        return;

    // Leave a window alone that is already on the screen. Up to 8 pixels outside are fine: the frame of a
    // maximized window lies just past the edge.
    int w = v[2] - v[0], h = v[3] - v[1];
    if (w <= 0 || h <= 0 || (v[0] > -8 && v[1] > -8 && v[2] < sw + 8 && v[3] < sh + 8)) return;

    // Make it no larger than the screen, then move it only as far as needed.
    w = std::min(w, sw);
    h = std::min(h, sh);
    v[0] = std::clamp(v[0], 0, sw - w);
    v[1] = std::clamp(v[1], 0, sh - h);

    char t[64];
    snprintf(t, 64, sep == ',' ? "%d,%d,%d,%d" : "%d %d %d %d", v[0], v[1], v[0] + w, v[1] + h);
    s.replace(p, n, t);

    i.close();
    std::ofstream(f, std::ios::binary) << s;
}

// The same for the Control Panel, which keeps its position in CONTROL.INI as four lines:
//   [MMCPL]
//   X=88
//   Y=88
//   W=430
//   H=240
// These are a position and a size, not two corners as in bringWindow().
inline void bringControl(const std::string &f, int sw, int sh) {
    using std::string;

    if (access(f.c_str(), F_OK)) return;

    std::ifstream i(f, std::ios::binary);
    std::stringstream b;
    b << i.rdbuf();
    string s = b.str();
    i.close();

    // The section runs from `sec` to `end`, where the next one begins.
    size_t sec = s.find("[MMCPL]");
    if (sec == string::npos) return;
    size_t end = s.find("\n[", sec);
    if (end == string::npos) end = s.size();

    // val: the number after "k=" in this section, or -1 if there is none.
    auto val = [&](char k) {
        size_t p = s.find(string("\n") + k + "=", sec);
        return p < end ? atoi(&s[p + 3]) : -1;
    };

    // set: replaces that number. Only for keys that val() has found. `end` moves along with the text.
    auto set = [&](char k, int v) {
        size_t p = s.find(string("\n") + k + "=", sec) + 3, e = s.find_first_of("\r\n", p);
        string t = std::to_string(v);
        s.replace(p, e - p, t);
        end += t.size() - (e - p);
    };

    int x = val('X'), y = val('Y'), w = val('W'), h = val('H');
    if (x < 0 || y < 0 || w <= 0 || h <= 0 || (x + w <= sw && y + h <= sh)) return;

    // The size stays: a Control Panel larger than the screen starts at the top left corner.
    set('X', std::max(0, std::min(x, sw - w)));
    set('Y', std::max(0, std::min(y, sh - h)));
    std::ofstream(f, std::ios::binary) << s;
}

// All three programs. `windows` is the WINDOWS folder as a Mac path, sw x sh the new screen size.
inline void bringBack(const std::string &windows, int sw, int sh) {
    bringWindow(windows + "/PROGMAN.INI", sw, sh);
    bringWindow(windows + "/WINFILE.INI", sw, sh);
    bringControl(windows + "/CONTROL.INI", sw, sh);
}

// ---- Icons

// Makes Program Manager draw its icons again if the color depth has changed. `depth` is 8 or 24 bits.
//
// The pictures are in the group files (.GRP). Program Manager makes them anew when the display driver is
// not the one it noted as "display.drv=" in PROGMAN.INI. Our driver has the same name at every depth, so
// Program Manager would not notice. We therefore
//   - keep the last depth in a section of our own:  [one31] icons=24
//   - overwrite the driver's name when the depth is a different one. Program Manager then sees a "new"
//     driver, draws the icons and writes the right name back.
inline void iconDepth(const std::string &windows, int depth) {
    std::string f = windows + "/PROGMAN.INI", s, l;
    {
        std::ifstream i(f, std::ios::binary);
        if (!i) return;
        std::stringstream b;
        b << i.rdbuf();
        s = b.str();
    }

    // Same depth as last time: nothing to do.
    const std::string mark = "[one31]\r\nicons=" + std::to_string(depth) + "\r\n";
    if (s.find(mark) != std::string::npos) return;

    // Take our old section out and put the new one at the end, after one empty line.
    size_t p = s.find("[one31]");
    if (p != std::string::npos) {
        size_t e = s.find("\n[", p);
        s.erase(p, e == std::string::npos ? e : e + 1 - p);
    }
    while (!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
    s += "\r\n\r\n" + mark;

    // Search in a lower case copy, because Windows does not care about capitals, but change the original.
    std::string k = s;
    for (char &c : k) c = tolower((unsigned char)c);
    p = k.find("\ndisplay.drv=");
    if (p != std::string::npos) {
        p += 13; // the length of "\ndisplay.drv="
        s.replace(p, s.find_first_of("\r\n", p) - p, "changed");
    }

    std::ofstream(f, std::ios::binary) << s;
}
