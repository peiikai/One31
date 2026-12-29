# How One31 works

`One31.app` holds two programs: `One31` runs Windows' own KRNL386, USER and GDI, `One31Core` runs ours. The mode decides which one goes on;
`One31` starts `One31Core` in its own place. A change of mode ends Windows and opens the app again.

- C: is `~/Library/Application Support/One31/drive_c` or the folder chosen in Settings (`drive` and `mode` in the app's preferences). The log is `One31.log` next to it.
- `One31.app/Contents/MacOS/One31 --setup drive_c disks...` does the setup from the command line. `One31 drive_c --mode=one` starts another drive and leaves the settings alone.
- One drive is used by one One31 at a time (`flock` on the folder).
- `prepareDrive` runs before every start: it puts our drivers in `WINDOWS\SYSTEM` when they are new, patches the timer driver and has Program Manager load `W31CTL.EXE`
  (`load=` in `WIN.INI`). That helper asks twice a second (INT 2Fh AX=3133h BX=3) whether the Mac wants Windows to exit and calls ExitWindows.
- No file is exchanged for a change of mode: our core does not load KRNL386, USER, GDI or the display driver. Only the icons in the group files
  depend on the colour depth; `iconDepth` in `src/places.h` lets Program Manager make them again.
- Setup checks the disks with the file list in `SETUP.INF` and creates the program groups by typing into Program Manager, in a run without a window.

## Tests and files

Tests, all on copies of `DRIVE`: `tools/sweep.sh` (starts and closes every bundled program),
`tools/tasks.sh` (File Manager, saving a file, colours), `tools/uitest.sh` (the live window with Mac events).
`SCRIPT=file ./build/one31 DRIVE millions` runs without a window; the script commands are listed in `host.cpp`.
`tools/leave.sh DRIVE` changes the mode with unsaved work, `tools/big.sh DRIVE FOLDER` starts Office and SimCity in both modes.
`tools/keytest.sh` opens and closes a program 200 times.
`tools/compare.sh` compares our display driver with VGA.DRV pixel by pixel, `tools/palette.sh` shows 256 colour pictures.
`DRIVE=folder` makes the tests copy another drive. Live test windows: `--env SCREEN=1024x768`.
`tools/fuzz.sh SECONDS SEED PROCESSES` runs random programs on the translator and the interpreter; run it after each change to `cpu.*` or `jit.cpp`.
`JIT=0` uses the interpreter alone, `CHECK=1` runs every block with both and reports differences (slow), `JITSTATS=1` prints what was translated and which instructions still go to the interpreter.
`POLL=60` speeds up scripts for programs that never idle (Excel, Access). `TRACE=1` or `2` logs calls, `WATCH=selector` logs each change of a descriptor, `DUMPMEM=file` writes guest memory when it stops.

Each source file starts with what it is for and the rules to know before changing it. For the core start with `src/core/core.h`, for the original one with `src/host.cpp`.
The layout comes from `.clang-format`: `xcrun clang-format -i src/*.cpp src/*.mm src/*.h src/core/*`.

| File | What |
|---|---|
| `src/cpu.*` | 386 interpreter: real mode and ring 3 protected mode, restartable faults; no 387: its instructions do nothing, as on the real chip (Word tests for one), and WIN87EM calculates in software |
| `src/jit.cpp` | translator from 386 to ARM64 code; what it cannot do exactly it leaves to the interpreter |
| `tools/fuzz.cpp` | random programs on both engines |
| `src/host.cpp` | loader, DOS (INT 21h), DPMI (INT 31h), BIOS, timer, keyboard, real time, test scripts |
| `src/app.mm` | the Mac window of the original core |
| `src/core/` | our own KERNEL, USER and GDI, and their Mac windows |
| `src/shell.mm` | what both modes share on the Mac: first start, settings, mode menu, change of mode |
| `src/setup.cpp` | reads the setup disks (packed with SZDD in 3.1, KWAJ in 3.11) and lays out C:; adds our drivers and patches the timer driver |
| `src/leave.h`, `src/drv/control.s` | how the Mac asks Windows to exit |
| `src/places.h` | settings files that the modes see differently |
| `src/drv/mouse.s` | our 16-bit mouse driver: absolute position, built by `tools/mkdrv.py` |
| `tools/gendisp.py` | writes our 16-bit display driver: every entry point passes its call to the host (INT 2Fh AX=3132h) |
| `src/display.h` | the display driver's native half: all drawing, 256 or 16.7 million colours, any size |
| `src/drv/display.cpl.s`, `tools/cplres.py` | the Display item of the Control Panel: code, icon and dialogs; its settings service is INT 2Fh AX=3133h in `host.cpp` |
| `src/vga.h` | 640x480x16 VGA for Windows' own VGA.DRV, kept as the reference for `tools/compare.sh` |

## WinG on wide screens

With millions of colours WinG can turn a picture into 24 bits in a buffer of its own. It works out the length of a line with 16 bits, so pictures wider than 2730 pixels
got a buffer that was too small, and SimCity 2000 stopped with a General Protection Fault in WING.DLL. Whether WinG draws this way depends on its own speed test, which it repeats for each
new driver (`[WinG]` in `WIN.INI`). `wingFix` in `src/host.cpp` corrects the calculation in memory while Windows loads the library. A buffer over 16 MB is refused by the kernel, and WinG then draws without one.

## Blocks over 16 MB

The original kernel gives out blocks of up to 16 MB minus 64 KB, and One31 leaves that as it is. A 5120x1440 wallpaper in 24 bit colour needs
22 MB, so in Original Windows Core it does not show. At 256 colours a wallpaper of that size needs 7 MB and does; with millions of colours on,
USER turns every wallpaper into millions first. Our own kernel has no such limit. Earlier versions patched the
3.10 kernel; `prepareDrive` puts its original bytes back. The host has 160 MB of memory and reports 128 MB of it to Windows.

## Sound

`W31SND.DRV` (`src/drv/sound.s`) is the wave and MIDI output device, `W31MAP.DRV` the same code in the place of the MIDI Mapper
(MMSYSTEM does not register one procedure for both). SYSTEM.INI `[drivers]`: `wave=w31snd.drv`, `midi=w31snd.drv`,
`midimapper=w31map.drv`. The drivers only pass messages on (INT 2Fh AX=3134h); `src/sound.h` answers them and `src/audio.mm` mixes
wave streams (8/16 bit PCM, any rate) with the General MIDI instruments of macOS. Finished buffers come back as an interrupt.

- MIDI files with Microsoft's mark contain the music twice; of those only channels 1-10 are played, not the version for simple cards.
- No recording, and no sound for DOS programs or programs that use a Sound Blaster directly.
- In a test without a window `AUDIO=file.wav` records what would be heard. In the app `MUTE=1` keeps it silent and `TIMING=1`
  writes the time of each note to the log.

## 386 enhanced mode

Windows runs in 386 enhanced mode: INT 2Fh AX=1600h answers 3.10 (`STANDARD=1` gives standard mode). There is no WIN386 and there are
no virtual device drivers (`device=` lines in `[386Enh]` do nothing). What programs relied on is done here:

- `patchTimer` in `src/setup.cpp` makes the timer driver use its own timers instead of VTDAPI.386 (original: TIMER.OLD).
- Interrupts run on a stack of their own (`enter()` in `src/host.cpp`), because WinG uses SS and SP for data in its drawing loops, and
  the instruction after a load of SS is not interrupted.

## Screen size

Control Panel, Display: size, colours and a restart that applies them (Windows ends with code 42h, the Mac app starts a new
copy of itself). Sizes larger than the Mac's screen are not offered. It writes these lines, which can also be edited by hand:

`screen=1024x768` under `[one31]` in `C:\WINDOWS\SYSTEM.INI`, 640x480 to 8192x4096, read at the start.
`colors=millions` below it gives 16.7 million colours, `colors=256` or no line 256.
A screen as large as the Mac's opens in full screen, dot for dot; Control+Command+F leaves and enters it. The menu bar and the Dock appear at the edge of the screen, as in any Mac app.
A stretched picture is drawn by `src/scale.mm` with Metal: every dot gets the same size and only the seam between two dots is blended. `tools/scaletest.mm` measures that.
`SCREEN=5120x1440 COLORS=millions` in the environment overrides both, for the tests.
`display.drv=vga.drv` in the same file brings back Windows' own 16 colour driver .
The `W31DISP.DRV` on the C: drive contains cursors, icons and button pictures from the user's disks, so it must not be passed on. The one in the app has none; `displayDriver` in `src/setup.cpp` adds them.

## What GDI and USER need from a display driver

- With 256 colours a DIB's colour table arrives already converted: physical colours, one word each, right after the
  header. With 24 bits per pixel it is the program's own table.
- NUMCOLORS must be positive: Minesweeper turns black and white when a 24 bit driver reports -1.
- Program Manager converts the icons in its .GRP files at the first start with another colour depth and saves them.
  Going back to 16 colours converts them again.
- V7VGA.DRV has two sets of pictures; those for small fonts are numbered 2000 higher.
- A pointer may lead to a segment that is not in memory: the host returns its selector, the 16-bit side loads it and calls again.
- Program Manager, File Manager and Control Panel save their positions and return there even when the screen is smaller
  now. The host corrects the .INI files at the start.
- Keys must not come faster than from a real keyboard: Alt and F4 down and up within a millisecond get lost. The host
  keeps 12 ms between them.
- USER places dialogs on multiples of 8 pixels with 16 colours, not with 256.

## What KRNL386 3.10 needs from the host (found by running it)

- It starts in real mode. Its MZ header has minalloc = maxalloc = 0, so DOS loads it at the top of
  conventional memory. Loaded low, its own segments end above 1 MB and a selector-to-paragraph divide overflows.
- INT 2Fh 1687h for the mode switch, then INT 2Fh 168Ah "MS-DOS": without that vendor entry it refuses
  to start. Entry AX=0100h returns a writable selector of the LDT; it edits descriptors there directly.
- It opens CON five times and scans low memory for "CON " at equal distances to measure DOS's file
  table entries (59 bytes for DOS 4 to 6). The list of lists (INT 21h 52h) must lead to that table.
- It executes 0F FF on purpose (CPU test, INT 6 handler), so host calls must stay in our own segment.
- File reads (INT 21h 3Fh) go straight into code segments: do not check for write access.
- Segments load on demand through exception 0Bh; the faulting instruction must be restartable.
- It idles through INT 2Fh 1689h.
- KEYBOARD.DRV ends its interrupt with the specific form (61h to port 20h). Keys must wait for it.
- The mouse event procedure (from MOUSE.DRV Enable) takes AX flags (8000h = absolute, 0 to 65535), and
  returns far with all registers to be restored by us.
- INT 21h 55h (child PSP) must give the child its own handle table (32h = 20, 34h = 18h). Copy the
  parent's and each ending program frees the kernel's table; the third start then crashes.
- INT 25h/26h return with the flags still on the stack; File Manager pops them itself.

## The translator

- Both engines count instructions the same way, and script time comes from that count, so a script gives the same pictures with both.
- A block leaves before an instruction that would fault; the interpreter then repeats that instruction and raises the fault. So nothing in a block may change anything before all its checks are done.
- Flags are kept as operands and result and worked out when read. AF after shifts and products is undefined on the chip; both engines clear it.
- `Cpu::lin` is for the host and drops translations of the memory it returns. Writing through `c.mem[]` directly does not.
- Blocks depend on the code segment, protected mode and the size of the stack segment (`Jit::ctx`).
- Comparing the engines says nothing about `display.h`, which both use: compare pictures with an older build for that.
- M3 Max: 89 million instructions/s interpreted, about 2,400 translated in a small loop. SimCity 2000 start script: 23.2 s, now 4.4 s.

## Our own core

Here Windows' three core files are not loaded at all. `src/core/` is our own version of them as native
Mac code; only the programs themselves run in the 386 interpreter. Program Manager, the accessories, COMMDLG, SHELL and the Control Panel items stay the user's files.

    ./build/one31core drive_c WINMINE.EXE           # one program

It starts as a classic desktop: one Mac window with the wallpaper, up to 1600x1200; resizing the window resizes the desktop,
a double click on the bare desktop opens the Task List. View > Seamless Windows makes every program window a Mac window
of its own, and back, while programs run. Each start is classic again (`SEAMLESS=1` starts seamless).

The Mac menu "Programs" starts others. Left Option is Alt, right Option types special characters.
Programs really write to `drive_c`.

| Program | State |
|---|---|
| Minesweeper, Solitaire, Calculator, Notepad, Write | used: played, calculated, typed, dialogs, Write saves a file |
| Program Manager, File Manager, Control Panel, Help | used: groups, starting programs, folders and files, Color/Fonts/Keyboard/International, help search |
| Paintbrush, Clock (digital) | drawing shapes and the Save As window; running time |
| Cardfile, Calendar, Character Map, Terminal | open and paint, little more tried |
| Clipboard Viewer, PIF Editor, Print Manager, Packager, Recorder, Task List, RegEdit, Dr. Watson | open their window, nothing more tried |
| Sound Recorder, Media Player | play WAV and MIDI files; no recording |
| Excel 5 | starts with an empty sheet; not tried further |
| Word 6 | works: type, format, save, close, open again; not tried: printing, spelling, help |
| SimCity 2000 | new and saved cities, building, power plant dialog in 3D (CTL3D), music, closes cleanly; the CD film is skipped |
| Access 2 | Cue Cards, opens the sample database and a table; forms, queries, reports not tried |
| PowerPoint 4, PowerPoint Viewer | new presentation, typing, clip art; Viewer only opens its window |
| Organization Chart | opens its first dialog, no more tried |
| Urban Renewal Kit (SCURK) | works: picks and shows buildings, tools, quit. Is told the screen has 256 colours |
| Demos on the SimCity CD: SimTower, SimTown, Widget Workshop | their installers work; SimTower runs its guided demo, the other two their show |
| Marty (same CD) | starts, then crashes: it wants a microphone, recording is missing |
| SkiFree 1.0, Castle of the Winds 1.1A, Googolpede 1.4, Hyperoid 1.1 (free downloads) | played for a moment each: skiing, making a character and walking in the hamlet, a round, flying and shooting |
| Graph 5 | does nothing alone, also with Microsoft's core: it runs only from inside other programs |
| WinPopup | does not start |

A program that insists on 256 colours: `Palette256=FILE.EXE` under `[One31]` in `WIN.INI`. The colours are then right, but moving colours (palette animation) stand still.

Sound: `MMSYSTEM.DLL` and the sound drivers are the user's files and run in the interpreter; `src/core/media.h` has what is under them
(installable drivers, `TIMER.DRV`, the link to `src/sound.h`). `WING.DLL` is our own (end of `gdi.cpp`), because the original reads the
memory of the original GDI. For tests: `AUDIO=file.wav` records without a window, `HIST=1` shows the last instructions before a stop,
`STEP=function` those after a function returns.

Speed: `src/jit.cpp`, the translator of the original core , turns 386 code into ARM code. `JIT=0` uses the
interpreter alone, `CHECK=1` runs both and prints differences (`CHECK` lines), `bash tools/fuzz.sh 20 100 3` compares random programs. The core
must use `c.lin()` when it writes memory that may hold code; writing `c.mem[]` directly leaves old translations. WinG pictures are compared
with the program's memory before each drawing call; `pixelFree` in `kernel.cpp` lists the calls that need no comparison.

Drawing the classic desktop: the wallpaper is the picture of the view and every window a `CALayer` on it (`hostScene`); only the newest scene
is shown. While a window is dragged the Mac moves it straight from the mouse event (`hostDrag`, `moveDragged`) and the core follows. Script
line `glide x y x2 y2 ms title` (with `HIDDEN=1`) drags with 120 mouse events a second and prints the longest wait between pictures.

What Word needed (its "not enough memory" hides other failures): INT 21h 59h must return the last error, not clear it; `GetSystemMenu` of a
child window outside an MDI client has Switch To; hidden files (kept as the Mac's hidden flag) stay out of a normal search; a program and a
library that import each other are unloaded together (`freeRing`).

Missing: printing, recording sound, palette animation, OLE between programs (untried), video (untried), serial ports, network, DOS programs,
device drivers. A function we do not have stops the program with a message that names it ("The program needs
MMSYSTEM.TIMEGETDEVCAPS ..."); that list is the to-do list.

Tests: `SCRIPT=file ./build/one31core drive_c` runs without windows (commands in `mac.mm`, `hostScript`), `HIDDEN=1` uses real
Mac windows outside the screen with made-up mouse and key events. `MUTE=1`, `LIMIT=seconds`, `SHOTS=folder`, `SIZE=WxH`, `TRACE=1`.
