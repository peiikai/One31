// What both modes share on the Mac: the C: drive, the mode, the first start, settings, menus and changing from one mode to the other.
#include "shell.h"
#include "leave.h"
#include "setup.h"
#include <fcntl.h>
#include <sys/file.h>
#include <thread>
#include <unistd.h>
using std::string;
static Mode mine;
static string drive;
static bool given, leaving;
static int nextMode = -1;
static string nextDrive;
static bool (^forceLeave)();

static NSString *S(const string &s) {
    return @(s.c_str()) ?: @"";
}

static NSUserDefaults *prefs() {
    return NSUserDefaults.standardUserDefaults;
}

static NSString *modeKey(Mode m) {
    return m == Mode::One ? @"one" : @"original";
}

static NSString *modeName(Mode m) {
    return m == Mode::One ? @"One31 Core" : @"Original Windows Core";
}

static NSString *modeAbout(Mode m) {
    return m == Mode::One
               ? @"Replaces the Windows kernel as well. KERNEL, USER and GDI are native Mac code. Enables seamless windows and dynamically adjusting resolution."
               : @"Replaces DOS. The original KERNEL, USER and GDI from your disks run on One31’s DOS, DPMI host and drivers.";
}

static string support() {
    return string(NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES)
                   .firstObject.UTF8String) +
           "/One31";
}

static bool ask(NSString *t, NSString *i, NSString *yes) {
    NSAlert *a = [NSAlert new];
    a.messageText = t;
    a.informativeText = i;
    [a addButtonWithTitle:yes];
    [a addButtonWithTitle:@"Cancel"];
    return [a runModal] == NSAlertFirstButtonReturn;
}

static void tell(NSString *t, NSString *i) {
    NSAlert *a = [NSAlert new];
    a.messageText = t;
    a.informativeText = i;
    [a runModal];
}

bool shellBegin(int n, char **v, Mode m) {
    mine = m;
    Mode want = [[prefs() stringForKey:@"mode"] isEqual:@"one"] ? Mode::One : Mode::Original;
    NSString *d = [prefs() stringForKey:@"drive"];
    drive = d.length ? d.UTF8String : support() + "/drive_c";
    for (int i = 1; i < n; i++) {
        string a = v[i];
        if (a == "--mode=one")
            want = Mode::One;
        else if (a == "--mode=original")
            want = Mode::Original;
        else if (a[0] != '-' && !given) {
            drive = a;
            given = true;
        }
    } // a drive on the command line is a test: the settings stay as they are
    if (want != mine && hasWindows(drive)) {
        NSString *p = [NSBundle.mainBundle.executablePath.stringByDeletingLastPathComponent
            stringByAppendingPathComponent:want == Mode::One ? @"One31Core" : @"One31"];
        execv(p.fileSystemRepresentation, v);
        fprintf(stderr, "cannot start %s\n", p.UTF8String);
    }
    return true;
}

static void openAgain(Mode m, const string &d) {
    NSURL *u = NSBundle.mainBundle.bundleURL;
    NSWorkspaceOpenConfiguration *o = [NSWorkspaceOpenConfiguration configuration];
    o.createsNewApplicationInstance = YES;
    NSString *mode = [@"--mode=" stringByAppendingString:modeKey(m)];
    if (given) {
        o.arguments = @[ S(d), mode ];
        NSMutableDictionary *e = [NSMutableDictionary new];
        for (NSString *k in @[ @"MUTE", @"SCREEN", @"SIZE", @"COLORS" ])
            if (const char *x = getenv(k.UTF8String)) e[k] = @(x);
        if (const char *x = getenv("SCRIPT2")) e[@"SCRIPT"] = @(x);
        if (const char *x = getenv("SCRIPT3")) e[@"SCRIPT2"] = @(x);
        if (const char *x = getenv("SETTINGSSHOT")) e[@"SETTINGSSHOT"] = @(x);
        e[@"SWITCH"] = getenv("SWITCH2") ? @(getenv("SWITCH2")) : @"0";
        e[@"SWITCH2"] = @"0";
        o.environment = e;
    } else {
        [prefs() setObject:modeKey(m) forKey:@"mode"];
        [prefs() setObject:S(d) forKey:@"drive"];
        [prefs() synchronize];
    }
    fprintf(stderr, "starting again: %s\n", mode.UTF8String);
    for (NSWindow *w in NSApp.windows) [w orderOut:nil];
    [NSWorkspace.sharedWorkspace openApplicationAtURL:u
                                        configuration:o
                                    completionHandler:^(NSRunningApplication *r, NSError *e) {
                                        dispatch_async(dispatch_get_main_queue(), ^{
                                            if (e)
                                                tell(@"One31 could not start again",
                                                    @"Your choice is saved. Open One31 again to use it.");
                                            fflush(nullptr);
                                            _exit(0);
                                        });
                                    }];
}

static NSString *placeKey() {
    return [@"window." stringByAppendingString:modeKey(mine)];
}

Place shellPlace() {
    Place p{};
    NSDictionary *d = given ? nil : [prefs() dictionaryForKey:placeKey()];
    if (!d) return p;
    p.full = [d[@"full"] boolValue];
    p.seamless = [d[@"seamless"] boolValue];
    p.sw = [d[@"sw"] intValue];
    p.sh = [d[@"sh"] intValue];
    NSRect f = NSRectFromString([d[@"frame"] isKindOfClass:NSString.class] ? d[@"frame"] : @"");
    if (f.size.width < 200 || f.size.height < 150) return p;
    NSScreen *best = NSScreen.mainScreen;
    CGFloat most = 0;
    for (NSScreen *s in NSScreen.screens) {
        NSRect i = NSIntersectionRect(s.frame, f);
        if (i.size.width * i.size.height > most) {
            most = i.size.width * i.size.height;
            best = s;
        }
    }
    NSRect v = best.visibleFrame;
    f.size.width = MIN(f.size.width, v.size.width);
    f.size.height = MIN(f.size.height, v.size.height);
    f.origin.x = MAX(v.origin.x, MIN(f.origin.x, NSMaxX(v) - f.size.width));
    f.origin.y = MAX(v.origin.y, MIN(f.origin.y, NSMaxY(v) - f.size.height));
    p.frame = f;
    return p;
}

void shellKeep(const Place &p) {
    if (given) return;
    [prefs() setObject:@{
        @"frame" : NSStringFromRect(p.frame),
        @"full" : @(p.full),
        @"seamless" : @(p.seamless),
        @"sw" : @(p.sw),
        @"sh" : @(p.sh)
    }
                forKey:placeKey()];
}

void shellRestart() {
    openAgain(mine, drive);
}

void shellEnded() {
    [prefs() synchronize];
    if (nextMode >= 0)
        openAgain((Mode)nextMode, nextDrive);
    else {
        fflush(nullptr);
        _exit(0);
    }
}

static void refused() {
    nextMode = -1;
    leaving = false;
    fprintf(stderr, "Windows goes on\n");
}

void shellLeave() {
    if (leaveReady() && !leaving) {
        leaving = true;
        leaveRefused = false;
        leaveState = 1;
        [NSTimer scheduledTimerWithTimeInterval:.3
                                        repeats:YES
                                          block:^(NSTimer *t) {
                                              if (leaveRefused.exchange(false)) {
                                                  [t invalidate];
                                                  refused();
                                              } else if (!leaving)
                                                  [t invalidate];
                                          }];
        return;
    }
    if (forceLeave && !forceLeave() && !leaving) nextMode = -1;
}

static void change(Mode m, const string &d) {
    nextMode = (int)m;
    nextDrive = d;
    shellLeave();
}

// ---- the first start: from the user's disks to a C: drive
@interface Drop : NSView {
@public
    void (^got)(NSArray<NSURL *> *);
    bool over;
}
@end
@implementation Drop

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)i {
    over = true;
    self.needsDisplay = YES;
    return NSDragOperationCopy;
}

- (void)draggingExited:(id<NSDraggingInfo>)i {
    over = false;
    self.needsDisplay = YES;
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)i {
    over = false;
    self.needsDisplay = YES;
    got([i.draggingPasteboard readObjectsForClasses:@[ NSURL.class ]
                                            options:@{NSPasteboardURLReadingFileURLsOnlyKey : @YES}]);
    return YES;
}

- (void)drawRect:(NSRect)r {
    NSBezierPath *p = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(self.bounds, 2, 2)
                                                      xRadius:10
                                                      yRadius:10];
    [(over ? NSColor.selectedContentBackgroundColor : NSColor.quaternaryLabelColor) setFill];
    [p fill];
    CGFloat d[] = {6, 4};
    [p setLineDash:d count:2 phase:0];
    p.lineWidth = 1.5;
    [NSColor.tertiaryLabelColor setStroke];
    [p stroke];
}

@end
@interface Setup : NSObject <NSWindowDelegate> {
@public
    NSWindow *win;
    Drop *drop;
    NSTextField *list, *state, *place;
    NSButton *go, *pick, *other, *where, *core[2];
    bool moved;
    NSProgressIndicator *bar;
    NSMutableArray<NSString *> *names;
    void (^done)();
}
@end
static Disks disks;
static bool busy;
@implementation Setup

- (NSTextField *)label:(NSString *)t at:(NSRect)r size:(CGFloat)z {
    NSTextField *f = [NSTextField wrappingLabelWithString:t];
    f.frame = r;
    f.font = z > 14 ? [NSFont boldSystemFontOfSize:z] : [NSFont systemFontOfSize:z];
    f.selectable = NO;
    [win.contentView addSubview:f];
    return f;
}

- (NSButton *)button:(NSString *)t at:(NSRect)r do:(SEL)a {
    NSButton *b = [NSButton buttonWithTitle:t target:self action:a];
    b.frame = r;
    [win.contentView addSubview:b];
    return b;
}

- (void)open {
    names = [NSMutableArray new];
    win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 560, 628)
                                      styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                NSWindowStyleMaskMiniaturizable
                                        backing:NSBackingStoreBuffered
                                          defer:NO];
    win.title = @"One31";
    win.releasedWhenClosed = NO;
    win.delegate = self;
    [self label:@"Set up Windows 3.1" at:NSMakeRect(24, 578, 512, 28) size:20];
    [self label:
            @"One31 does not include Windows. Add images of your own Windows 3.1 or 3.11 setup disks, and One31 makes a C: drive from them. Your disk images are only read."
             at:NSMakeRect(24, 532, 512, 40)
           size:13];
    drop = [[Drop alloc] initWithFrame:NSMakeRect(24, 354, 512, 166)];
    [drop registerForDraggedTypes:@[ NSPasteboardTypeFileURL ]];
    Setup *me = self;
    drop->got = ^(NSArray<NSURL *> *u) { [me take:u]; };
    [win.contentView addSubview:drop];
    list = [self label:@"Drag disk images here, or a folder with all of them."
                    at:NSMakeRect(44, 366, 472, 142)
                  size:12];
    list.textColor = NSColor.secondaryLabelColor;
    state = [self label:@"" at:NSMakeRect(24, 308, 512, 36) size:12];
    bar = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(24, 292, 512, 16)];
    bar.indeterminate = NO;
    bar.maxValue = 1;
    bar.hidden = YES;
    [win.contentView addSubview:bar];
    [self label:@"Which core do you prefer?" at:NSMakeRect(24, 264, 512, 18) size:13].font =
        [NSFont boldSystemFontOfSize:13];
    for (int i = 0; i < 2; i++) {
        int y = 238 - i * 58;
        core[i] = [NSButton radioButtonWithTitle:modeName((Mode)i) target:self action:@selector(choice:)];
        core[i].tag = i;
        core[i].frame = NSMakeRect(24, y, 512, 20);
        core[i].state = i ? NSControlStateValueOff : NSControlStateValueOn;
        [win.contentView addSubview:core[i]];
        NSTextField *t = [self label:modeAbout((Mode)i) at:NSMakeRect(44, y - 32, 492, 30) size:11];
        t.textColor = NSColor.secondaryLabelColor;
    }
    [self label:@"You can change this later in Settings." at:NSMakeRect(24, 126, 512, 16) size:11];
    [self label:@"C: drive" at:NSMakeRect(24, 96, 390, 18) size:13].font = [NSFont boldSystemFontOfSize:13];
    place = [NSTextField labelWithString:@""];
    place.frame = NSMakeRect(24, 74, 396, 16);
    place.font = [NSFont systemFontOfSize:11];
    place.textColor = NSColor.secondaryLabelColor;
    place.lineBreakMode = NSLineBreakByTruncatingMiddle;
    [win.contentView addSubview:place];
    where = [self button:@"Change…" at:NSMakeRect(432, 70, 110, 32) do:@selector(move:)];
    [self showPlace];
    pick = [self button:@"Choose Disks…" at:NSMakeRect(18, 18, 130, 32) do:@selector(choose:)];
    other = [self button:@"Use an Existing C: Drive…"
                      at:NSMakeRect(156, 18, 200, 32)
                      do:@selector(existing:)];
    go = [self button:@"Set Up" at:NSMakeRect(432, 18, 110, 32) do:@selector(install:)];
    go.keyEquivalent = @"\r";
    go.enabled = NO;
    [win center];
    [win makeKeyAndOrderFront:nil];
    [NSApp activate];
}

- (void)choice:(NSButton *)b {
    for (int i = 0; i < 2; i++) core[i].state = i == b.tag ? NSControlStateValueOn : NSControlStateValueOff;
}

- (void)take:(NSArray<NSURL *> *)u {
    if (busy) return;
    NSString *bad = nil;
    for (NSURL *x in [u sortedArrayUsingComparator:^(
             NSURL *a, NSURL *b) { return [a.path localizedStandardCompare:b.path]; }]) {
        string w = disks.add(x.path.UTF8String);
        if (w.empty()) {
            if (![names containsObject:x.lastPathComponent]) [names addObject:x.lastPathComponent];
        } else
            bad = S(w);
    }
    if (names.count)
        list.stringValue = [@"Added:\n" stringByAppendingString:[names componentsJoinedByString:@", "]];
    if (!disks.any()) {
        state.stringValue = bad ?: @"";
        state.textColor = NSColor.systemRedColor;
        return;
    }
    string p = disks.problem();
    go.enabled = p.empty();
    state.stringValue = bad ?: p.empty() ? @"All the disks are here." : S(p);
    state.textColor = bad ? NSColor.systemRedColor : NSColor.labelColor;
}

- (void)choose:(id)s {
    NSOpenPanel *p = [NSOpenPanel openPanel];
    p.canChooseDirectories = YES;
    p.allowsMultipleSelection = YES;
    p.message = @"Choose the images of your Windows 3.1 or 3.11 setup disks, or the folder they are in.";
    [p beginSheetModalForWindow:win
              completionHandler:^(NSModalResponse r) {
                  if (r == NSModalResponseOK) [self take:p.URLs];
              }];
}

- (void)existing:(id)s {
    NSOpenPanel *p = [NSOpenPanel openPanel];
    p.canChooseDirectories = YES;
    p.canChooseFiles = NO;
    p.message = @"Choose the folder that holds WINDOWS.";
    [p beginSheetModalForWindow:win
              completionHandler:^(NSModalResponse r) {
                  if (r != NSModalResponseOK) return;
                  if (!hasWindows(p.URL.path.UTF8String)) {
                      self->state.stringValue = @"There is no Windows 3.1 in that folder.";
                      self->state.textColor = NSColor.systemRedColor;
                      return;
                  }
                  drive = p.URL.path.UTF8String;
                  [prefs() setObject:p.URL.path forKey:@"drive"];
                  [self finish];
              }];
}

- (void)showPlace {
    place.stringValue = S(drive).stringByAbbreviatingWithTildeInPath;
    place.toolTip = S(drive);
}

- (void)wrong:(NSString *)t {
    state.stringValue = t;
    state.textColor = NSColor.systemRedColor;
}

- (void)move:(id)s {
    NSOpenPanel *p = [NSOpenPanel openPanel];
    p.canChooseDirectories = p.canCreateDirectories = YES;
    p.canChooseFiles = NO;
    p.prompt = @"Choose";
    p.message = @"One31 makes a folder named drive_c in the folder you choose.";
    [p beginSheetModalForWindow:win
              completionHandler:^(NSModalResponse r) {
                  if (r == NSModalResponseOK) [self moveTo:p.URL.path];
              }];
}

- (void)moveTo:(NSString *)d {
    NSFileManager *m = NSFileManager.defaultManager;
    NSString *to = [d stringByAppendingPathComponent:@"drive_c"];
    BOOL dir = NO;
    bool there = [m fileExistsAtPath:to isDirectory:&dir];
    if (hasWindows(d.UTF8String) || hasWindows(to.UTF8String)) {
        [self wrong:@"There is a Windows in that folder already. To run it, click Use an Existing C: Drive."];
        return;
    }
    if (there && (!dir || [m contentsOfDirectoryAtPath:to error:nil].count)) {
        [self wrong:@"That folder has a drive_c with other files in it. Choose another folder."];
        return;
    }
    if (![m isWritableFileAtPath:d]) {
        [self wrong:@"One31 may not write in that folder. Choose another one."];
        return;
    }
    drive = to.fileSystemRepresentation;
    moved = true;
    [self showPlace];
    [self take:@[]];
}

- (void)install:(id)s {
    busy = true;
    go.enabled = pick.enabled = other.enabled = where.enabled = core[0].enabled = core[1].enabled = NO;
    bar.hidden = NO;
    state.textColor = NSColor.labelColor;
    [NSFileManager.defaultManager createDirectoryAtPath:S(drive).stringByDeletingLastPathComponent
                            withIntermediateDirectories:YES
                                             attributes:nil
                                                  error:nil];
    std::thread([self] {
        string w;
        try {
            w = installWindows(disks, drive, [self](double f, const string &t) {
                NSString *n = S(t);
                dispatch_async(dispatch_get_main_queue(), ^{
                    self->bar.doubleValue = f;
                    self->state.stringValue = n;
                });
            });
        } catch (std::exception &x) {
            w = string("Setup failed: ") + x.what() + ".";
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            busy = false;
            if (w.empty()) {
                [self finish];
                return;
            }
            self->bar.hidden = YES;
            self->pick.enabled = self->other.enabled = self->where.enabled = self->go.enabled =
                self->core[0].enabled = self->core[1].enabled = YES;
            self->state.stringValue = S(w);
            self->state.textColor = NSColor.systemRedColor;
        });
    }).detach();
}

- (void)finish {
    win.delegate = nil;
    [win orderOut:nil];
    done();
}

- (BOOL)windowShouldClose:(NSWindow *)w {
    if (busy) return NO;
    _exit(0);
}

- (void)picture:(NSString *)f {
    NSView *v = win.contentView.superview;
    NSBitmapImageRep *r = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
    [v cacheDisplayInRect:v.bounds toBitmapImageRep:r];
    [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:f atomically:YES];
}

@end

// ---- settings and menus
@interface Shell : NSObject <NSMenuItemValidation> {
    NSWindow *win;
    NSButton *radio[2];
}
@end
static Shell *shell;
@implementation Shell

- (void)mode:(id)s {
    Mode m = (Mode)[s tag];
    if (m != mine &&
        ask([NSString stringWithFormat:@"Change to the %@?", modeName(m)],
            @"Windows exits and starts again in the other mode. Programs with unsaved work ask you first. Your C: drive stays the same.",
            @"Change"))
        change(m, drive);
    [self marks];
}

- (void)marks {
    for (int i = 0; i < 2; i++)
        radio[i].state = i == (int)mine ? NSControlStateValueOn : NSControlStateValueOff;
}

- (void)showDrive:(id)s {
    [NSWorkspace.sharedWorkspace openURL:[NSURL fileURLWithPath:S(drive)]];
}

- (void)otherDrive:(id)s {
    NSOpenPanel *p = [NSOpenPanel openPanel];
    p.canChooseDirectories = YES;
    p.canChooseFiles = NO;
    p.message = @"Choose the folder that holds WINDOWS.";
    if ([p runModal] != NSModalResponseOK) return;
    string d = p.URL.path.UTF8String;
    if (!hasWindows(d)) {
        tell(@"There is no Windows 3.1 in that folder", @"Choose the folder that holds WINDOWS.");
        return;
    }
    if (d != drive &&
        ask(@"Use this C: drive?", @"Windows exits and starts again from the other drive.", @"Change"))
        change(mine, d);
}

- (void)settings:(id)s {
    if (!win) {
        win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 480, 300)
                                          styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
        win.title = @"One31 Settings";
        win.releasedWhenClosed = NO;
        [win center];
        NSView *v = win.contentView;
        auto label = [&](NSString *t, NSRect r, bool b) {
            NSTextField *f = [NSTextField wrappingLabelWithString:t];
            f.frame = r;
            f.font = b ? [NSFont boldSystemFontOfSize:13] : [NSFont systemFontOfSize:11];
            if (!b) f.textColor = NSColor.secondaryLabelColor;
            f.selectable = NO;
            [v addSubview:f];
            return f;
        };
        label(@"Mode", NSMakeRect(24, 262, 432, 18), true);
        for (int i = 0; i < 2; i++) {
            int y = 232 - i * 62;
            radio[i] = [NSButton radioButtonWithTitle:modeName((Mode)i) target:self action:@selector(mode:)];
            radio[i].tag = i;
            radio[i].frame = NSMakeRect(24, y, 432, 20);
            [v addSubview:radio[i]];
            label(modeAbout((Mode)i), NSMakeRect(44, y - 34, 412, 32), false);
        }
        label(@"C: Drive", NSMakeRect(24, 96, 432, 18), true);
        label(S(drive).stringByAbbreviatingWithTildeInPath, NSMakeRect(24, 58, 432, 32), false);
        NSButton *a = [NSButton buttonWithTitle:@"Show in Finder" target:self action:@selector(showDrive:)],
                 *b = [NSButton buttonWithTitle:@"Use Another…" target:self action:@selector(otherDrive:)];
        a.frame = NSMakeRect(18, 18, 130, 32);
        b.frame = NSMakeRect(156, 18, 130, 32);
        [v addSubview:a];
        [v addSubview:b];
    }
    [self marks];
    [win makeKeyAndOrderFront:nil];
    if (const char *f = getenv("SETTINGSSHOT")) {
        NSView *v = win.contentView.superview;
        NSBitmapImageRep *r = [v bitmapImageRepForCachingDisplayInRect:v.bounds];
        [v cacheDisplayInRect:v.bounds toBitmapImageRep:r];
        [[r representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:@(f) atomically:YES];
    }
}

- (void)quit:(id)s {
    nextMode = -1;
    shellLeave();
}

- (BOOL)validateMenuItem:(NSMenuItem *)i {
    if (i.action == @selector(mode:)) i.state = i.tag == (int)mine;
    return YES;
}

@end

void shellMenus(NSMenu *bar, bool (^force)()) {
    forceLeave = force;
    shell = [Shell new];
    NSMenu *m = [NSMenu new], *k = [[NSMenu alloc] initWithTitle:@"Mode"];
    [bar addItemWithTitle:@"" action:nil keyEquivalent:@""].submenu = m;
    [bar addItemWithTitle:@"Mode" action:nil keyEquivalent:@""].submenu = k;
    auto add = [](NSMenu *q, NSString *t, SEL a, NSString *key) {
        NSMenuItem *i = [q addItemWithTitle:t action:a keyEquivalent:key];
        i.target = shell;
        return i;
    };
    [m addItemWithTitle:@"About One31" action:@selector(orderFrontStandardAboutPanel:) keyEquivalent:@""];
    [m addItem:NSMenuItem.separatorItem];
    add(m, @"Settings…", @selector(settings:), @",");
    add(m, @"Show C: Drive in Finder", @selector(showDrive:), @"");
    [m addItem:NSMenuItem.separatorItem];
    [m addItemWithTitle:@"Hide One31" action:@selector(hide:) keyEquivalent:@"h"];
    [m addItem:NSMenuItem.separatorItem];
    add(m, @"Quit One31", @selector(quit:), @"q");
    for (Mode x : {Mode::Original, Mode::One}) add(k, modeName(x), @selector(mode:), @"").tag = (int)x;
    if (const char *t = getenv("FULLTEST"))
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, atof(t) * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
            for (NSWindow *w in NSApp.windows)
                if (w.visible && w.styleMask & NSWindowStyleMaskResizable) [w toggleFullScreen:nil];
        }); // a test
    if (const char *t = getenv("SWITCH"); t && atof(t) > 0)
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, atof(t) * NSEC_PER_SEC), dispatch_get_main_queue(), ^{
            if (getenv("SETTINGSSHOT")) [shell settings:nil];
            change(mine == Mode::One ? Mode::Original : Mode::One, drive);
        });
} // a test: change the mode after so many seconds

void shellReady(void (^start)(const string &)) {
    void (^go)() = ^{
        int f = open(drive.c_str(), O_RDONLY);
        for (int i = 0; f >= 0 && flock(f, LOCK_EX | LOCK_NB); i++) {
            if (i == 100) {
                tell(@"This C: drive is already in use", @"Another copy of One31 is running with it.");
                _exit(1);
            }
            usleep(100000);
        } // kept until the end: two at a time would spoil the files
        if (freopen((drive + "/../One31.log").c_str(), "w", stderr)) setvbuf(stderr, nullptr, _IOLBF, 0);
        prepareDrive(drive);
        start(drive);
    };
    if (hasWindows(drive)) {
        go();
        return;
    }
    static Setup *s;
    s = [Setup new];
    s->done = ^{
        if (s->moved && !given) [prefs() setObject:S(drive) forKey:@"drive"];
        Mode m = s->core[1].state == NSControlStateValueOn ? Mode::One : Mode::Original;
        if (m != mine) {
            openAgain(m, drive);
            return;
        }
        if (!given) [prefs() setObject:modeKey(m) forKey:@"mode"];
        go();
    };
    [s open];
    if (const char *d = getenv("SETUPDISKS")) {
        [s take:@[ [NSURL fileURLWithPath:@(d)] ]];
        if (const char *w = getenv("SETUPWHERE")) [s moveTo:@(w)];
        const char *p = getenv("SETUPSHOT");
        if (p)
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_main_queue(), ^{
                [s picture:@(p)];
                if (s->go.enabled) [s install:nil];
            });
        if (getenv("SETUPONE")) [s choice:s->core[1]];
    }
} // a test
