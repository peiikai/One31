// app.mm: the Mac window of Original Windows Core. Shows the screen of Windows and passes on keys and mouse.
//
// This is the program `One31` of the app. (`One31Core` has its own window code in core/mac.mm.) It knows
// nothing about DOS or Windows: host.cpp runs them on a thread of its own, and this file talks to it only
// through the functions of host.h.
//
//   Screen   the view: takes the changed rows of the picture, lets scale.mm draw them, sends input
//   App      the window and the course of events: start, end, full screen, a test with made-up events
//   main     also the ways to run without a window: --setup, and tests with a number of instructions
//
// First start, settings, menus and the change of mode are in shell.mm, for both modes.
//
// Three units of length occur here. "Dots" are pixels of the Windows screen (sw x sh), "points" are the units
// of AppKit, and "Mac pixels" are what the display has: points times backingScaleFactor.
//
// Threads: hostMain has its own. Everything else runs on the main thread, except the completion handler in
// `present`, which is why busyTx is atomic.

#import <Cocoa/Cocoa.h>
#import <IOSurface/IOSurface.h>
#import <QuartzCore/QuartzCore.h>
#include "cpu.h"
#include "host.h"
#include "scale.h"
#include "setup.h"
#include "shell.h"
#include <atomic>
#include <thread>

// ---- Keyboard table

// Mac key code (the index) -> scan code of a PC keyboard, set 1. 0x100 is added for keys that send E0 first,
// such as the arrows. 0: the key does nothing in Windows. Example: scan[0] is A, 0x1e.
static const short scan[128] = {0x1e, 0x1f, 0x20, 0x21, 0x23, 0x22, 0x2c, 0x2d, 0x2e, 0x2f, 0x56, 0x30, 0x10,
    0x11, 0x12, 0x13, 0x15, 0x14, 0x02, 0x03, 0x04, 0x05, 0x07, 0x06, 0x0d, 0x0a, 0x08, 0x0c, 0x09, 0x0b,
    0x1b, 0x18, 0x16, 0x1a, 0x17, 0x19, 0x1c, 0x26, 0x24, 0x28, 0x25, 0x27, 0x2b, 0x33, 0x35, 0x31, 0x32,
    0x34, 0x0f, 0x39, 0x29, 0x0e, 0, 0x01, 0, 0, 0x2a, 0x3a, 0x38, 0x1d, 0x36, 0x138, 0x11d, 0, 0, 0x53, 0,
    0x37, 0, 0x4e, 0, 0x45, 0, 0, 0, 0x135, 0x11c, 0, 0x4a, 0, 0, 0, 0x52, 0x4f, 0x50, 0x51, 0x4b, 0x4c, 0x4d,
    0x47, 0, 0x48, 0x49, 0, 0, 0, 0x3f, 0x40, 0x41, 0x3d, 0x42, 0x43, 0, 0x57, 0, 0, 0, 0, 0, 0x44, 0, 0x58,
    0, 0, 0x152, 0x147, 0x149, 0x153, 0x3e, 0x14f, 0x3c, 0x151, 0x3b, 0x14b, 0x14d, 0x150, 0x148, 0};

// ---- The view

// Three shared pictures take turns: while the graphics chip still reads one, the next is written to another.
// tx: the pictures as Metal textures. busyTx: still being read. shown: the newest one, -1 before the first.
static CAMetalLayer *metal;
static Scaler *scaler;
static id<MTLTexture> tx[3];
static std::atomic<bool> busyTx[3];
static int shown = -1;

// held     keys that Windows believes to be down, by Mac key code
// sw, sh   size of the Windows screen in dots
// again    a picture could not be shown; the timer in App tries once more
// wasFull  the choice between window and full screen has been made, so do not go to full screen by itself
// settled  the window has reached its first place; before that its position is not worth remembering
// moving   on the way to or from full screen
// kept     where the window was last time; see Place in shell.h
@interface Screen : NSView {
@public
    bool held[128];
    int sw, sh;
    bool again, wasFull, settled, moving;
    Place kept;
}
@end
@implementation Screen

- (BOOL)acceptsFirstResponder {
    return YES;
}

// The click that brings the window to the front also counts for Windows.
- (BOOL)acceptsFirstMouse:(NSEvent *)e {
    return YES;
}

// y counts from the top, as in Windows.
- (BOOL)isFlipped {
    return YES;
}

- (CALayer *)makeBackingLayer {
    scaler = [Scaler new];
    metal = [CAMetalLayer layer];
    metal.device = scaler.device;
    metal.pixelFormat = MTLPixelFormatBGRA8Unorm;
    metal.opaque = YES;
    // Picture and window size change in the same step, so nothing flickers while the window is resized.
    metal.presentsWithTransaction = YES;
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    metal.colorspace = cs;
    CGColorSpaceRelease(cs);
    return metal;
}

// The view has a new size, or is on a display with other pixels: one drawable pixel for each Mac pixel.
- (void)sized {
    CGFloat k = self.window.backingScaleFactor ?: 1;
    metal.contentsScale = k;
    metal.drawableSize =
        CGSizeMake(MAX(1, round(self.bounds.size.width * k)), MAX(1, round(self.bounds.size.height * k)));
    [self present];
}

- (void)setFrameSize:(NSSize)z {
    [super setFrameSize:z];
    [self sized];
}

- (void)viewDidChangeBackingProperties {
    [super viewDidChangeBackingProperties];
    [self sized];
}

// Draws the newest picture at the size of the window. Does nothing while the window cannot be seen;
// windowDidChangeOcclusionState calls again when it can.
- (void)present {
    if (shown < 0) return;
    if (!(self.window.occlusionState & NSWindowOcclusionStateVisible)) return;
    id<CAMetalDrawable> d = [metal nextDrawable];
    if (!d) {
        again = true;
        return;
    }
    int k = shown;
    id<MTLCommandBuffer> c = [scaler.queue commandBuffer];
    [scaler draw:tx[k] to:d.texture commands:c];
    // One picture can be in several commands at the same time, for example during a resize. It is free again
    // when the last of them has finished.
    static std::atomic<int> uses[3];
    uses[k]++;
    busyTx[k] = true;
    [c addCompletedHandler:^(id<MTLCommandBuffer>) {
        if (!--uses[k]) busyTx[k] = false;
    }];
    [c commit];
    // presentsWithTransaction needs this order: wait until the commands are scheduled, then present.
    [c waitUntilScheduled];
    [d present];
}

// Windows draws the pointer itself, so the Mac's is an empty image over the picture. On the black bars beside
// the picture the normal arrow stays.
- (void)resetCursorRects {
    static NSCursor *none;
    if (!none)
        none = [[NSCursor alloc] initWithImage:[[NSImage alloc] initWithSize:NSMakeSize(16, 16)]
                                       hotSpot:NSZeroPoint];
    [self addCursorRect:[self picture] cursor:none];
}

// The part of the view that the Windows screen fills, in points.
- (NSRect)picture {
    CGFloat k = self.window.backingScaleFactor ?: 1;
    Fit f = fitIn(sw, sh, (int)round(self.bounds.size.width * k), (int)round(self.bounds.size.height * k));
    return NSMakeRect(f.x / k, f.y / k, f.w / k, f.h / k);
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    for (NSTrackingArea *a in self.trackingAreas) [self removeTrackingArea:a];
    [self addTrackingArea:[[NSTrackingArea alloc]
                              initWithRect:NSZeroRect
                                   options:NSTrackingMouseMoved | NSTrackingActiveInKeyWindow |
                                           NSTrackingInVisibleRect
                                     owner:self
                                  userInfo:nil]];
}

// Sends a mouse event. f is a flag of hostMouse: 1 move, 2/4 left down/up, 8/16 right down/up.
// A button event sends its position first, so that the click hits what the user sees.
- (void)mouse:(NSEvent *)e flags:(int)f {
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    NSRect r = [self picture];
    int x = floor((p.x - r.origin.x) * sw / r.size.width), y = floor((p.y - r.origin.y) * sh / r.size.height);
    hostMouse(1, x, y);
    if (f != 1) hostMouse(f, x, y);
}

- (void)mouseMoved:(NSEvent *)e {
    [self mouse:e flags:1];
}

- (void)mouseDragged:(NSEvent *)e {
    [self mouse:e flags:1];
}

- (void)rightMouseDragged:(NSEvent *)e {
    [self mouse:e flags:1];
}

- (void)mouseDown:(NSEvent *)e {
    [self mouse:e flags:2];
}

- (void)mouseUp:(NSEvent *)e {
    [self mouse:e flags:4];
}

- (void)rightMouseDown:(NSEvent *)e {
    [self mouse:e flags:8];
}

- (void)rightMouseUp:(NSEvent *)e {
    [self mouse:e flags:16];
}

// A key by its Mac key code. An "up" without a "down" is dropped: Windows did not see the key go down, for
// example because the window was not in front then.
- (void)key:(int)k down:(bool)d {
    if (k > 127 || !scan[k]) return;
    if (!d && !held[k]) return;
    held[k] = d;
    hostKey(scan[k], d);
}

// Command shortcuts belong to the Mac.
- (void)keyDown:(NSEvent *)e {
    if (!(e.modifierFlags & NSEventModifierFlagCommand)) [self key:e.keyCode down:true];
}

- (void)keyUp:(NSEvent *)e {
    [self key:e.keyCode down:false];
}

// Shift, Control, Option and Caps Lock arrive as a change of flags, not as key events.
- (void)flagsChanged:(NSEvent *)e {
    int k = e.keyCode;
    NSEventModifierFlags f = e.modifierFlags;
    // Caps Lock (57): the Mac reports only that it changed, a PC keyboard sends down and up.
    if (k == 57) {
        hostKey(0x3a, true);
        hostKey(0x3a, false);
        return;
    }
    // The flag of exactly this key. modifierFlags has a bit for the left and the right key of each kind:
    // 56/60 Shift, 59/62 Control, 58/61 Option.
    NSUInteger bit = k == 56   ? 2
                     : k == 60 ? 4
                     : k == 59 ? 1
                     : k == 62 ? 0x2000
                     : k == 58 ? 0x20
                     : k == 61 ? 0x40
                               : 0;
    if (bit) [self key:k down:(f & bit) != 0];
}

// Lets go of all keys, when the window loses the focus. The Mac sends their "up" to another window.
- (void)releaseAll {
    for (int k = 0; k < 128; k++)
        if (held[k]) [self key:k down:false];
}

// Remembers where the window is, for the next start. Not while it is still on its way.
- (void)keep {
    if (!settled || moving) return;
    NSWindow *n = self.window;
    kept.full = n.styleMask & NSWindowStyleMaskFullScreen;
    // In full screen the old frame stays, so that the window has a place to return to.
    if (!kept.full) {
        kept.frame = n.frame;
        kept.sw = sw;
        kept.sh = sh;
    }
    shellKeep(kept);
}

// Places the window for this size of the Windows screen, preferably where the user left it.
- (void)fit {
    if (moving) return;
    settled = true;
    NSWindow *me = self.window;
    bool full = me.styleMask & NSWindowStyleMaskFullScreen;
    // It was in full screen last time. windowDidEnterFullScreen goes on from there.
    if (kept.full && !full && !wasFull) {
        wasFull = moving = true;
        [me toggleFullScreen:nil];
        return;
    }
    // The old frame counts only for the same Windows screen, and only if its height fits the proportions to
    // within 3 points. t is the height of the title bar.
    if (!full && kept.frame.size.width && kept.sw == sw && kept.sh == sh) {
        wasFull = true;
        CGFloat t = me.frame.size.height - self.bounds.size.height,
                h = round(kept.frame.size.width * sh / sw) + t;
        NSRect f = kept.frame;
        if (fabs(h - f.size.height) < 3) {
            [me setFrame:f display:YES];
            return;
        }
    }
    [self fitNew];
}

// Without an earlier place. A screen as large as the Mac's, too large for a window with a title bar, starts
// in full screen.
- (void)fitNew {
    NSRect f0 = self.window.screen.frame, v0 = self.window.screen.visibleFrame;
    // 28 points are kept free for the title bar.
    if (!getenv("UITEST") && !(self.window.styleMask & NSWindowStyleMaskFullScreen) && !wasFull &&
        sw <= f0.size.width && sh <= f0.size.height && (sw > v0.size.width || sh > v0.size.height - 28)) {
        wasFull = true;
        fprintf(stderr, "screen %dx%d in full screen\n", sw, sh);
        [self.window toggleFullScreen:nil];
        return;
    }
    // Otherwise the largest size up to one point per dot (at least 960 points wide) that fits on the Mac's
    // screen. k: points per dot.
    NSWindow *n = self.window;
    if (n.styleMask & NSWindowStyleMaskFullScreen) return;
    NSRect v = n.screen.visibleFrame;
    CGFloat t = n.frame.size.height - self.bounds.size.height,
            k = MIN(MAX(1, 960. / sw), MIN(v.size.width / sw, (v.size.height - t) / sh));
    NSSize z = NSMakeSize(floor(sw * k), floor(sh * k) + t);
    // The middle and the top edge stay where they are, as far as the screen allows.
    NSRect f = n.frame;
    f.origin.x = NSMidX(f) - z.width / 2;
    f.origin.y = NSMaxY(f) - z.height;
    f.size = z;
    f.origin.x = MAX(v.origin.x, MIN(f.origin.x, NSMaxX(v) - z.width));
    f.origin.y = MAX(v.origin.y, MIN(f.origin.y, NSMaxY(v) - z.height));
    [n setFrame:f display:YES];
    fprintf(stderr, "screen %dx%d in a window of %.0fx%.0f points\n", sw, sh, self.bounds.size.width,
        self.bounds.size.height);
}

// Gets the changed rows from Windows and shows them. A change costs only its own rows.
//
// pa[i], pb[i]: the rows from pa to pb - 1 that picture i does not have yet. Each change is noted for all
// three pictures, because each is brought up to date only when its turn comes.
- (void)show {
    static IOSurfaceRef sf[3];
    static int pa[3], pb[3];
    int w, h, a, b;
    hostSize(w, h);
    hostDirty(a, b);
    // At the start, or for a new screen size: make the three pictures again, with all rows missing.
    if (w != sw || h != sh || !sf[0]) {
        for (int i = 0; i < 3; i++) {
            if (sf[i]) CFRelease(sf[i]);
            sf[i] = IOSurfaceCreate((__bridge CFDictionaryRef) @{
                (id)kIOSurfaceWidth : @(w),
                (id)kIOSurfaceHeight : @(h),
                (id)kIOSurfaceBytesPerElement : @4,
                (id)kIOSurfacePixelFormat : @((unsigned)'BGRA')
            });
            CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            CFPropertyListRef pl = CGColorSpaceCopyPropertyList(cs);
            IOSurfaceSetValue(sf[i], kIOSurfaceColorSpace, pl);
            CFRelease(pl);
            CFRelease(cs);
            pa[i] = 0;
            pb[i] = h;
            tx[i] = [scaler textureOf:sf[i]];
        }
        bool first = w != sw || h != sh;
        sw = w;
        sh = h;
        if (first) {
            // The window keeps the proportions, down to a quarter of the size.
            self.window.contentAspectRatio = NSMakeSize(w, h);
            self.window.contentMinSize = NSMakeSize(w / 4, h / 4);
            [self fit];
            [self.window invalidateCursorRectsForView:self];
        }
    }
    for (int i = 0; i < 3; i++)
        if (a < b) {
            pa[i] = MIN(pa[i], a);
            pb[i] = MAX(pb[i], b);
        }
    // A picture that is neither on the screen nor being read. Without one, the timer tries again.
    int k = -1;
    for (int i = 0; i < 3; i++)
        if (i != shown && !busyTx[i]) k = i;
    if (k < 0) {
        again = true;
        return;
    }
    again = false;
    IOSurfaceLock(sf[k], 0, nullptr);
    if (pa[k] < pb[k])
        hostRows((unsigned *)IOSurfaceGetBaseAddress(sf[k]), (int)IOSurfaceGetBytesPerRow(sf[k]) / 4,
            MAX(pa[k], 0), MIN(pb[k], h));
    IOSurfaceUnlock(sf[k], 0, nullptr);
    // An empty range: nothing is missing in this picture now.
    pa[k] = 1 << 30;
    pb[k] = 0;
    shown = k;
    [self present];
}

// The window's content as scaled, for tests. The caller releases it.
- (CGImageRef)copyPicture {
    return [scaler copyImage:tx[shown]
                       width:(int)metal.drawableSize.width
                      height:(int)metal.drawableSize.height];
}

@end

// ---- The application

// root: the C: drive as a Mac path. over: Windows has ended, so quitting needs no question.
@interface App : NSObject <NSApplicationDelegate, NSWindowDelegate> {
@public
    NSWindow *win;
    Screen *scr;
    std::string root;
    bool over;
}
@end
@implementation App

// shellReady sets Windows up first if there is none, and calls the block when the drive can be used.
- (void)applicationDidFinishLaunching:(NSNotification *)n {
    shellReady(^(const std::string &d) {
        self->root = d;
        [self begin];
    });
}

// Opens the window and starts Windows.
- (void)begin {
    win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 960, 720)
                                      styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                        backing:NSBackingStoreBuffered
                                          defer:NO];
    win.title = @"One31";
    win.releasedWhenClosed = NO;
    win.contentAspectRatio = NSMakeSize(4, 3);
    win.contentMinSize = NSMakeSize(640, 480);
    win.delegate = self;
    win.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
    win.backgroundColor = NSColor.blackColor;
    scr = [[Screen alloc] initWithFrame:NSMakeRect(0, 0, 960, 720)];
    // Until Windows reports its real size.
    scr->sw = 640;
    scr->sh = 480;
    scr.wantsLayer = YES;
    scr.layerContentsRedrawPolicy = NSViewLayerContentsRedrawNever;
    win.contentView = scr;
    [win center];
    scr->kept = shellPlace();
    if (scr->kept.frame.size.width) [win setFrame:scr->kept.frame display:NO];
    [win makeFirstResponder:scr];
    // A test must not take the focus from what the user is doing.
    if (getenv("UITEST"))
        [win orderFrontRegardless];
    else {
        [win makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
    }
    // The Control Panel offers no screen larger than the Mac's.
    NSSize mac = (win.screen ?: NSScreen.mainScreen).frame.size;
    hostMonitor(mac.width, mac.height);
    // Windows runs on its own thread until it ends. 42h is the code of ExitWindows for "restart Windows"; our
    // Display item in the Control Panel uses it to apply a new screen size.
    std::thread([self] {
        char *a[] = {(char *)"win31", (char *)self->root.c_str()};
        int r = hostMain(2, a, true);
        dispatch_async(dispatch_get_main_queue(), ^{
            if (r == 0x42) {
                self->over = true;
                shellRestart();
            } else
                [self ended];
        });
    }).detach();
    // Looks 60 times a second whether the picture has changed. TIMING=1 prints how long an update takes.
    NSTimer *t =
        [NSTimer timerWithTimeInterval:1.0 / 60
                               repeats:YES
                                 block:^(NSTimer *) {
                                     static u64 last = ~0ull;
                                     u64 k = hostVersion();
                                     if (k != last || self->scr->again) {
                                         last = k;
                                         double t = CACurrentMediaTime();
                                         [self->scr show];
                                         t = (CACurrentMediaTime() - t) * 1000;
                                         static double sum = 0, top = 0;
                                         static int n = 0;
                                         n++;
                                         sum += t;
                                         top = MAX(top, t);
                                         static bool tm = getenv("TIMING");
                                         if (tm && n % 10 == 0)
                                             fprintf(stderr, "%d updates, %.2f ms each, longest %.2f\n", n,
                                                 sum / n, top);
                                     }
                                 }];
    // The common modes include menus and window resizing, so the picture goes on during both.
    [NSRunLoop.mainRunLoop addTimer:t forMode:NSRunLoopCommonModes];
    if (getenv("UITEST")) [self uitest];
}

// UITEST=folder: sends real Mac events through the view: opens the group Games, starts Minesweeper and ends
// it with Option+F4. The pictures a1 to a4.ppm go to the folder. For tools/uitest.sh, which also explains the
// drive it needs; the positions below are dots of that screen.
- (void)uitest {
    static id busy;
    if (getenv("TIMING"))
        busy = [NSProcessInfo.processInfo
            beginActivityWithOptions:NSActivityUserInitiated | NSActivityLatencyCritical
                              reason:@"timing"];
    NSString *dir = @(getenv("UITEST"));
    static double t = 3;
    // at(d, b): runs b, d seconds after the step before it.
    // m: a mouse event at a dot, n: count of clicks. k: a key event by Mac key code c.
    // shot: saves the Windows screen.
    auto at = [&](double d, void (^b)(void)) {
        t += d;
        dispatch_after(
            dispatch_time(DISPATCH_TIME_NOW, (int64_t)(t * NSEC_PER_SEC)), dispatch_get_main_queue(), b);
    };
    static void (^m)(NSEventType, int, int, int) = ^(NSEventType k, int x, int y, int n) {
        NSRect r = [self->scr picture];
        NSPoint q = [self->scr convertPoint:NSMakePoint(r.origin.x + (x + .5) * r.size.width / self->scr->sw,
                                                r.origin.y + (y + .5) * r.size.height / self->scr->sh)
                                     toView:nil];
        [NSApp sendEvent:[NSEvent mouseEventWithType:k
                                            location:q
                                       modifierFlags:0
                                           timestamp:NSProcessInfo.processInfo.systemUptime
                                        windowNumber:self->win.windowNumber
                                             context:nil
                                         eventNumber:0
                                          clickCount:n
                                            pressure:1]];
    };
    static void (^k)(NSEventType, int, NSUInteger) = ^(NSEventType y, int c, NSUInteger f) {
        NSEvent *e = [NSEvent keyEventWithType:y
                                      location:NSZeroPoint
                                 modifierFlags:f
                                     timestamp:NSProcessInfo.processInfo.systemUptime
                                  windowNumber:self->win.windowNumber
                                       context:nil
                                    characters:@""
                   charactersIgnoringModifiers:@""
                                     isARepeat:NO
                                       keyCode:c];
        fprintf(stderr, "test key %d, front window: %d\n", c, self->win.isKeyWindow);
        [self->win sendEvent:e];
    };
    static void (^shot)(NSString *) =
        ^(NSString *n) { hostShot([dir stringByAppendingPathComponent:n].UTF8String); };
    auto click = [&](int x, int y, int n) {
        for (int i = 0; i < n; i++) {
            at(.08, ^{ m(NSEventTypeLeftMouseDown, x, y, i + 1); });
            at(.06, ^{ m(NSEventTypeLeftMouseUp, x, y, i + 1); });
        }
    };
    // UISIZE=1400x1050 stretches the window first.
    if (const char *z = getenv("UISIZE")) {
        int w = 0, h = 0;
        sscanf(z, "%dx%d", &w, &h);
        at(-1, ^{ [self->win setContentSize:NSMakeSize(w, h)]; });
        at(1, ^{});
    }
    at(0, ^{ shot(@"a1.ppm"); });
    // The icon of Games, then the icon of Minesweeper.
    click(122, 640, 2);
    at(1, ^{ shot(@"a2.ppm"); });
    click(148, 110, 2);
    at(1.5, ^{ shot(@"a3.ppm"); });
    // 58 is the left Option key, 118 is F4. UITEST_BLUR takes the focus away between the two.
    at(.1, ^{ k(NSEventTypeFlagsChanged, 58, NSEventModifierFlagOption | 0x20); });
    if (getenv("UITEST_BLUR"))
        at(.02, ^{ [self windowDidResignKey:[NSNotification notificationWithName:@"test" object:nil]]; });
    at(.05, ^{ k(NSEventTypeKeyDown, 118, NSEventModifierFlagOption | 0x20); });
    at(.05, ^{ k(NSEventTypeKeyUp, 118, NSEventModifierFlagOption | 0x20); });
    at(.05, ^{ k(NSEventTypeFlagsChanged, 58, 0); });
    at(1, ^{
        shot(@"a4.ppm");
        NSBitmapImageRep *b = [[NSBitmapImageRep alloc] initWithCGImage:[self->scr copyPicture]];
        [[b representationUsingType:NSBitmapImageFileTypePNG
                         properties:@{}] writeToFile:[dir stringByAppendingPathComponent:@"layer.png"]
                                          atomically:YES];
    });
    // With TIMING also a mouse move for each of 240 pictures.
    if (getenv("TIMING"))
        for (int i = 0; i < 240; i++)
            at(1. / 60, ^{
                m(NSEventTypeMouseMoved, 100 + i * (self->scr->sw - 200) / 240,
                    100 + i * (self->scr->sh - 200) / 240, 0);
            });
    at(4, ^{ hostQuit(); });
}

// Windows has ended, normally or with an error.
- (void)ended {
    if (over) return;
    over = true;
    std::string e = hostError();
    if (!e.empty()) {
        NSAlert *a = [NSAlert new];
        a.messageText = @"Windows stopped unexpectedly";
        a.informativeText =
            [NSString stringWithFormat:@"%s\nThe details are in One31.log next to the C: drive.", e.c_str()];
        [a runModal];
    }
    shellEnded();
}

// Leaves without asking Windows, when our helper W31CTL.EXE does not answer or the user
// asks to quit a second time. False: the user said no.
- (bool)force {
    NSAlert *a = [NSAlert new];
    a.messageText = @"Turn Windows off?";
    a.informativeText =
        @"Windows is not ready to exit by itself. Work that is not saved in a Windows program is lost.";
    [a addButtonWithTitle:@"Cancel"];
    [a addButtonWithTitle:@"Turn Off"];
    if ([a runModal] != NSAlertSecondButtonReturn) return false;
    over = true;
    hostQuit();
    shellEnded();
    return true;
}

// Quitting and closing the window both ask Windows to exit. The app ends when Windows has: see shellEnded.
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)s {
    if (over) return NSTerminateNow;
    shellLeave();
    return NSTerminateCancel;
}

- (BOOL)windowShouldClose:(NSWindow *)w {
    shellLeave();
    return NO;
}

- (void)windowDidResignKey:(NSNotification *)n {
    fprintf(stderr, "focus lost\n");
    [scr releaseAll];
}

// Nothing is drawn while the window cannot be seen, so draw when it can be seen again.
- (void)windowDidChangeOcclusionState:(NSNotification *)n {
    [scr present];
}

// Full screen takes a moment. `moving` keeps the sizes in between from being remembered.
- (void)windowWillEnterFullScreen:(NSNotification *)n {
    scr->moving = true;
}

- (void)windowDidEnterFullScreen:(NSNotification *)n {
    scr->moving = false;
    scr->settled = scr->wasFull = true;
    [scr keep];
}

- (void)windowDidFailToEnterFullScreen:(NSWindow *)w {
    scr->moving = false;
}

- (void)windowWillExitFullScreen:(NSNotification *)n {
    scr->moving = true;
}

- (void)windowDidExitFullScreen:(NSNotification *)n {
    scr->moving = false;
    // Forget the full screen first, or fit would go straight back to it.
    scr->kept.full = false;
    [scr fit];
    [scr keep];
}

// The user has taken hold of the window: from now on its position counts.
- (void)windowWillMove:(NSNotification *)n {
    scr->settled = true;
}

- (void)windowWillStartLiveResize:(NSNotification *)n {
    scr->settled = true;
}

- (void)windowDidMove:(NSNotification *)n {
    [scr keep];
}

- (void)windowDidResize:(NSNotification *)n {
    [scr keep];
    [win invalidateCursorRectsForView:scr];
}

@end

// ---- Without a window

// One31 --setup drive_c disks...   Each disk is an image or a folder. Progress and problems go to stderr.
static int setup(int n, char **v) {
    Disks d;
    for (int i = 3; i < n; i++) {
        std::string w = d.add(v[i]);
        if (!w.empty()) fprintf(stderr, "%s\n", w.c_str());
    }
    std::string w = installWindows(d, v[2], [](double f, const std::string &t) {
        static std::string l;
        if (t != l) fprintf(stderr, "%3.0f%% %s\n", f * 100, t.c_str());
        l = t;
    });
    if (!w.empty()) fprintf(stderr, "%s\n", w.c_str());
    return !w.empty();
}

int main(int n, char **v) {
    if (n > 3 && !strcmp(v[1], "--setup")) return setup(n, v);
    // One31 drive_c 30000   A test, or the first run of a setup: ends after 30000 million instructions.
    // host.cpp reads SCRIPT=file. If Windows asks for a restart, SCRIPT2 is the script that goes on after it.
    if (n > 2 && isdigit(v[2][0])) {
        prepareDrive(v[1]);
        int r = hostMain(n, v, false);
        if (r == 0x42 && getenv("SCRIPT2")) {
            setenv("SCRIPT", getenv("SCRIPT2"), 1);
            unsetenv("SCRIPT2");
            execv(v[0], v);
        }
        return r;
    }
    @autoreleasepool {
        // May start One31Core in the place of this program and then does not return.
        shellBegin(n, v, Mode::Original);
        [NSApplication sharedApplication];
        NSApp.activationPolicy = NSApplicationActivationPolicyRegular;
        App *a = [App new];
        NSMenu *bar = [NSMenu new], *w = [[NSMenu alloc] initWithTitle:@"View"];
        shellMenus(bar, ^{ return [a force]; });
        [bar addItemWithTitle:@"View" action:nil keyEquivalent:@""].submenu = w;
        NSMenuItem *f = [w addItemWithTitle:@"Enter Full Screen"
                                     action:@selector(toggleFullScreen:)
                              keyEquivalent:@"f"];
        f.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagControl;
        NSApp.mainMenu = bar;
        NSApp.delegate = a;
        [NSApp run];
    }
    return 0;
}
