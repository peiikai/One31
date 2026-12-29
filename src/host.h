// What the window (or a test script) sees of the machine.
#pragma once
#include <string>
#include <vector>
int hostMain(int n, char **v, bool live);   // runs Windows until it ends; 0 when it was left normally
unsigned long long hostVersion();             // changes when the picture does
void hostMonitor(int w, int h);              // size of the Mac's screen, before hostMain
void hostSize(int &w, int &h);
void hostDirty(int &a, int &b);              // rows changed since the last call
void hostRows(unsigned *pixels, int wide, int a, int b);
void hostShot(const char *file);            // as a PPM picture
void hostKey(int scan, bool down);          // set 1 scan code, 0x100 added for E0 keys
void hostMouse(int flags, int x, int y);    // flags: 1 move, 2/4 left down/up, 8/10h right down/up; pixels
void hostQuit();                            // stop at once
std::string hostError();                    // why it stopped, "" when Windows was left normally
