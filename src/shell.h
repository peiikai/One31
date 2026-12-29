// shell.h: what both modes share on the Mac: the C: drive, the mode, the first start, settings, menus and the
// change from one mode to the other. app.mm and core/mac.mm call these functions, all on the main thread.
//
// The usual order:
//   shellBegin   at the very start of main
//   shellMenus   while the menu bar is made
//   shellReady   when the app has started; its block starts Windows
//   shellLeave   for each wish to quit: the menu, the red button, the Dock
//   shellEnded   when Windows has ended

#pragma once
#import <Cocoa/Cocoa.h>
#include <string>

// Microsoft's KRNL386, USER and GDI, or ours. The values 0 and 1 are also the tags of menu items and buttons.
enum class Mode { Original, One };

// Reads the arguments and settings. mine: the mode of the calling program. Does not return when the other
// program of the app has to run.
bool shellBegin(int n, char **v, Mode mine);

// Calls start with the Mac path of the C: drive when it is ready. Sets Windows up first if there is none, and
// waits for another One31 that still uses the drive.
void shellReady(void (^start)(const std::string &drive));

// Adds the One31 and Mode menus. force: leaves without the help of Windows; it returns false if the user
// said no.
void shellMenus(NSMenu *bar, bool (^force)());

// Asks Windows to exit. Programs with unsaved work may refuse, and then all goes on.
void shellLeave();

// Windows has ended: goes on in the other mode if that was the reason, or quits. It returns only while the
// app is being opened again, and this copy then ends a moment later.
void shellEnded();

// A window as the user left it, in the coordinates of the Mac's screens. sw, sh: size of the Windows screen
// in it. An empty frame means that nothing is remembered. seamless is only used by One31 Core.
struct Place {
    NSRect frame;
    bool full, seamless;
    int sw, sh;
};

// The remembered window, moved onto a screen that exists now.
Place shellPlace();

// Remembers it. Each mode has its own.
void shellKeep(const Place &p);

// Windows asked to be started again (Restart Now in the Control Panel).
void shellRestart();
