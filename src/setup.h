// Installs Windows 3.1 from the user's own setup disks, and keeps an installed C: drive ready for One31. No Mac user interface here.
#pragma once
#include <functional>
#include <map>
#include <string>
#include <vector>
struct Disks {
    std::map<std::string, std::string> files; // expanded, by upper case name
    std::string add(const std::string &path); // a disk image, a folder of images or of copied disks; "" or what is wrong with it
    std::vector<std::string> missing() const; // names of the disks that are still needed
    std::string problem() const;              // why this set cannot be used, "" when it is complete
    bool any() const { return !files.empty(); }
};
bool hasWindows(const std::string &drive);
// Makes `drive` (which must not hold a Windows yet). "" or what went wrong; a failed setup leaves nothing behind.
std::string installWindows(const Disks &d, const std::string &drive, const std::function<void(double, const std::string &)> &progress);
void prepareDrive(const std::string &drive); // before each start: our drivers and patches are in place and up to date
std::string toolDir();                       // where our own 16-bit files are
