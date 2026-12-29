// host.h: what the Mac side sees of the machine in Original Windows Core.
//
// host.cpp has the functions. app.mm calls them: it starts hostMain() on a thread of its own and calls the
// others from the Mac's main thread while Windows runs. One31 Core does not use this file.

#pragma once
#include <string>
#include <vector>

// Runs Windows until it ends. v[1] is the folder of drive C:, live = false a test without a window.
// Returns 0 when Windows was left normally, 42h when it wants to start again, 1 after an error.
int hostMain(int n, char **v, bool live);

// ---- The picture. In pixels of the Windows screen, from the top left

// Changes when the picture does.
unsigned long long hostVersion();

// Size of the Mac's screen, before hostMain(). The Control Panel offers nothing larger.
void hostMonitor(int w, int h);

// Size of the Windows screen.
void hostSize(int &w, int &h);

// Rows changed since the last call: from a up to b, b not included. None if a >= b.
void hostDirty(int &a, int &b);

// Copies rows a to b with the mouse pointer to a picture of 0xffRRGGBB, `wide` pixels from row to row.
// `pixels` is the start of the picture, not of row a.
void hostRows(unsigned *pixels, int wide, int a, int b);

// Writes the whole screen to a PPM file.
void hostShot(const char *file);

// ---- Input and the end

// Set 1 scan code, 0x100 added for keys that send E0h first.
void hostKey(int scan, bool down);

// flags: 1 move, 2 left down, 4 left up, 8 right down, 10h right up.
void hostMouse(int flags, int x, int y);

// Stops at once, without asking the programs.
void hostQuit();

// Why it stopped, "" when Windows was left normally.
std::string hostError();
