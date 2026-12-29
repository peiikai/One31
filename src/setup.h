// setup.h: installs Windows 3.1 from the user's own setup disks, and keeps an installed C: drive ready for
// One31. No user interface: shell.mm has the window, app.mm the command line (--setup).
//
// Functions that can fail return a sentence for the user, and "" when all is well.

#pragma once
#include <functional>
#include <map>
#include <string>
#include <vector>

// The files of all disks added so far.
struct Disks {
    // Unpacked, by upper case name: files["PROGMAN.EXE"]. Each setup disk also has a mark such as "DISK1".
    std::map<std::string, std::string> files;

    // Adds a disk image, a folder of images, or a folder with copied disks.
    std::string add(const std::string &path);

    // Names of the disks that are still needed, such as "Disk 3".
    std::vector<std::string> missing() const;

    // Why this set cannot be used.
    std::string problem() const;

    bool any() const { return !files.empty(); }
};

// True if this Mac folder holds an installed Windows.
bool hasWindows(const std::string &drive);

// Makes `drive`, which must not hold any files yet. A failed setup leaves nothing behind. progress gets a
// part from 0 to 1 and a text, on the thread of the caller. Takes a few seconds, so not for the main thread.
std::string installWindows(const Disks &d, const std::string &drive,
    const std::function<void(double, const std::string &)> &progress);

// Before each start, in both modes: our drivers and patches are in place and up to date.
void prepareDrive(const std::string &drive);

// The folder with our own 16-bit files, such as W31DISP.DRV.
std::string toolDir();
