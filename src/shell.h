// What both modes share on the Mac: the C: drive, the mode, the first start, settings, menus and changing from one mode to the other.
#pragma once
#import <Cocoa/Cocoa.h>
#include <string>
enum class Mode { Original, One }; // Microsoft's KRNL386, USER and GDI, or ours
bool shellBegin(int n, char **v, Mode mine);          // reads the arguments; does not return when the other program of the app has to run
void shellReady(void (^start)(const std::string &drive)); // sets Windows up first when there is none, waits for another One31 on the same drive
void shellMenus(NSMenu *bar, bool (^force)());        // the One31 and Mode menus. force: leave without our helper; false = the user said no
void shellLeave();                                    // ask Windows to exit
void shellEnded();                                    // Windows has ended: go on in the other mode, or quit
struct Place { NSRect frame; bool full, seamless; int sw, sh; }; // a window as the user left it. sw, sh: the Windows screen in it; an empty frame: nothing kept
Place shellPlace();                                   // brought back onto a screen that is there
void shellKeep(const Place &p);                       // each mode has its own
void shellRestart();                                  // Windows asked to be started again
