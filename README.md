# One31

A technical demo that runs Windows 3.1 and 3.11 on a Mac with Apple silicon, without an emulated PC and without DOS. You bring your own setup disks;
One31 contains nothing of Microsoft's.

Inspired by [neo98](https://github.com/horvath456/neo98), which runs Windows 98 programs and games on Apple silicon Macs and Linux.

## How it works

Windows 3.1 is less tied to the PC than it looks. Above its drivers it is a set of 16-bit protected mode libraries, KERNEL, USER and GDI,
that ask a small layer below them for files, memory, a timer, a keyboard, a mouse and a display. One31 supplies that layer directly on macOS.
Nothing boots, and there is no virtual hard disk, no VGA card and no MS-DOS. C: is a folder on your Mac.

![Layers of a PC emulator, a virtual machine and the two modes of One31](docs/layers.svg)

The Intel code still has to run somewhere. One31 translates it from 386 to ARM64 instructions, and an interpreter handles what the
translator cannot do exactly. So the processor is emulated, but only as far as Windows programs see it: 16-bit and 32-bit code in protected mode, and just
enough real mode to start. The rest of the PC is not there.

The two modes draw the line between Intel code and Mac code in different places:

- **Original Windows Core** runs Microsoft's KERNEL, USER and GDI from your disks. Below them, One31 is the DOS (INT 21h), the DPMI host (INT 31h) and the
  provider of 386 Enhanced Mode, so WIN386 is not loaded. Its 16-bit display, mouse and sound drivers are thin: each one hands the call to Mac code.
- **One31 Core** starts one level higher. KERNEL, USER and GDI are written anew in C++. A program's own code is translated as before, but its calls into
  Windows run natively. Because One31 now owns the window manager, it knows every window, can show each one as a Mac window and can resize the desktop at any time.

### One call, followed down

A program draws text with `TextOut`:

| | Original Windows Core | One31 Core |
|---|---|---|
| 1 | Far call into Microsoft's `GDI.EXE` | Far call to an entry point owned by One31 |
| 2 | GDI's 16-bit code runs, translated to ARM64 | One31's GDI, native code, draws the text |
| 3 | GDI calls the display driver, `W31DISP.DRV` | |
| 4 | The driver passes the call to the Mac (INT 2Fh), and native code draws | |
| 5 | Metal puts the finished screen in the window | Core Animation puts the window together with the others |

### Compared with other ways to run Windows 3.1

| | What it imitates | Runs Microsoft's Windows core | Intel code on Apple silicon |
|---|---|---|---|
| PC emulator (86Box, QEMU) | The hardware of a PC | Yes, on MS-DOS | Emulated, everything down to the drivers |
| DOSBox | A PC and DOS | Yes, on its own DOS | Emulated, everything down to the drivers |
| Virtual machine | The devices of a PC; the processor is real | Yes, on MS-DOS | Not possible: the guest needs an Intel processor |
| Wine | The Windows API, mostly 32-bit and 64-bit | No | Needs a translator such as Rosetta |
| **Original Windows Core** | DOS, DPMI, Enhanced Mode and the drivers | Yes | Translated: programs and the Windows core |
| **One31 Core** | The Windows 3.1 API | No | Translated: programs and the libraries they bring |

One31 Core is close to Wine in method, but it aims at one frozen target: it runs the real Program Manager and File Manager from your disks and tries to behave
like Windows 3.1 to the pixel. Original Windows Core is also its reference. A test makes the same calls on both and compares over 6,000 results,
and the differences that remain were looked at one by one.

**What you gain:** nothing to boot, screens as large as the Mac's in millions of colors, files shared with the Mac without disk images, and the Mac's own mouse, sound and windows.

**What you give up:** everything that needs the PC itself. DOS programs, virtual device drivers (VxDs) and software that talks to hardware directly do not run.
For those, a PC emulator is the better tool.

## Start

Download the app from [Releases](https://github.com/peiikai/One31/releases/latest) and unzip it. It needs macOS 14 or later on Apple silicon. Apple has not notarized it, so macOS blocks
the first start: open it once, then go to **System Settings > Privacy & Security** and click **Open Anyway**. You can also [build it yourself](#build).

1. Open One31.
2. Add images of your Windows 3.1 or 3.11 setup disks (`.img`, `.ima` and the like), or the folder they are in. One31 tells you which disks are missing.
3. Choose the core you prefer. You can change it later in Settings.
4. One31 shows where the C: drive will be: `~/Library/Application Support/One31/drive_c`. Click **Change…** to put it somewhere else.
5. Click **Set Up**. A few seconds later Windows starts.

The C: drive is a normal folder: **One31 > Show C: Drive in Finder**. Put programs there and start them from File Manager.
Control is Ctrl and Option is Alt.

## Two modes

- **Original Windows Core** replaces DOS. The original KERNEL, USER and GDI from your disks run on One31's DOS, DPMI host and drivers.
- **One31 Core** replaces the Windows kernel as well. KERNEL, USER and GDI are native Mac code. Enables seamless windows and dynamically adjusting resolution.

Choose in the **Mode** menu or in Settings. Both use the same C: drive. Windows exits and starts again when you change; programs with unsaved work ask first.
One31 remembers the position and size of its window, and full screen, separately for each mode.

| | Original Windows Core | One31 Core |
|---|---|---|
| KERNEL, USER, GDI | from your disks | One31's own, as Mac code |
| DOS, 386 Enhanced Mode, display, mouse, sound | One31's own | One31's own |
| Windows on the Mac | one window or full screen | the same, or each program window as a Mac window (View > Seamless Windows) |
| Screen size and colors | Control Panel, Display | the size of the Mac window |

Word 6, Excel 5, PowerPoint 4, Access 2 and SimCity 2000 start in both.

## What does not work

DOS programs, printing, serial ports, networks and recording sound. Only the English Windows 3.1 and 3.11 have been tested; Windows for Workgroups cannot be set up.

## Build

Needs macOS 14 on Apple silicon and the Xcode command line tools.

    make && open build/One31.app

How it works, and the tests: [docs/TECHNICAL.md](docs/TECHNICAL.md).

## License

One31's own code is dedicated to the public domain under [CC0 1.0](LICENSE). Windows is not included and belongs to Microsoft.

One31 is not connected to Microsoft. Windows is a trademark of Microsoft.
