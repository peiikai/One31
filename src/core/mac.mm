// core/mac.mm: the Mac side of One31 Core. The counterpart of app.mm.
//
// The core (kernel.cpp, user.cpp and the others) runs on a thread of its own and draws every window into
// memory. This file shows those pictures, hands in keys and mouse, and has `main`. Two ways to show them:
//
//   classic    one Mac window with the whole desktop. The wallpaper is the picture of its view, and each
//              top-level window of Windows is a CALayer on it: hostScene -> showScene
//   seamless   a Mac window for every top-level window: hostWindow, hostOrder, hostGone
//
// From the core come the functions host...(), declared in user.h. They are called on the core's thread and
// only queue their work for the main thread, where all of AppKit runs. In the other direction the main thread
// puts Input records in a queue (postInput), and the core takes them out (takeInput). See Input in core.h.
//
// Window numbers: h is the window handle of Windows. 0 is the desktop, so wins[@0] is the classic Mac window,
// and a W31Win with h = 0 as well.
// Coordinates: Windows counts from the top left corner of its screen, AppKit from the bottom left corner of
// the main screen. toMac converts; offX and offY are where the corner of the Windows screen is on the Mac.
// One dot of Windows is one point of the Mac.
//
// Three ways to run:
//   normal     through shell.mm, as the app does
//   headless   SCRIPT=file: no windows at all, the commands of hostScript; pictures come from compose()
//   hidden     HIDDEN=1 and SCRIPT=file: real windows outside the screen, the commands of liveScript
// Other variables: MUTE=1, LIMIT=seconds, SHOTS=folder for pictures, SIZE=1024x768, SEAMLESS=1, VERBOSE=1.

#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#import <ImageIO/ImageIO.h>
#include "../leave.h"
#include "../setup.h"
#include "../shell.h"
#include "user.h"
#include "../audio.h"
#include <condition_variable>
#include <mutex>
#include <thread>
#include <fstream>
#include <sstream>

// From misc.cpp: vkOfChar and scanOfVk translate keys. From user.cpp: compose draws the whole Windows screen
// into one picture, dumpTree lists all windows.
bool headless = false;
int vkOfChar(int ch);
int scanOfVk(int vk);
void compose(vector<u32> &o);
void dumpTree(Wnd *w, int depth);

// ---- Input to the core

// mu guards the queue inq, poke and runTxt; cvIn wakes the core when it sleeps in waitInput.
// poke     wake up although there is no input
// runTxt   the program to start, for the input InRun
static std::mutex mu;
static std::condition_variable cvIn;
static std::deque<Input> inq;
static bool poke;
static string runTxt;
static bool mute, hidden;

// Where the top left corner of the Windows screen is, in AppKit's coordinates.
static int offX, offY;
static NSScreen *scr;

void postInput(Input i) {
    std::lock_guard<std::mutex> g(mu);
    inq.push_back(i);
    cvIn.notify_one();
}

bool takeInput(Input &i) {
    std::lock_guard<std::mutex> g(mu);
    if (inq.empty()) return false;
    i = inq.front();
    inq.pop_front();
    return true;
}

// The text that belongs to the InRun just taken.
string takeRunText() {
    std::lock_guard<std::mutex> g(mu);
    return runTxt;
}

// Starts a program from the Mac side. s is a command line, such as NOTEPAD.EXE.
static void runProgram(const string &s) {
    {
        std::lock_guard<std::mutex> g(mu);
        runTxt = s;
    }
    postInput({InRun, 0, 0, 0, 0, msNow()});
}

// Makes waitInput return, from any thread.
void wakeInput() {
    std::lock_guard<std::mutex> g(mu);
    poke = true;
    cvIn.notify_one();
}

// Sleeps until there is input, but at most ms milliseconds. The core calls it when no program has work to do.
// That is also the moment for the next command of a test script. When the script is over, so is the program.
void waitInput(int ms) {
    if (headless && ms > 0) {
        if (!hostScript()) {
            audioEnd();
            fflush(nullptr);
            _exit(0);
        }
    }
    std::unique_lock<std::mutex> l(mu);
    if (inq.empty() && !poke && ms > 0)
        cvIn.wait_for(l, std::chrono::milliseconds(headless ? std::min(ms, 10) : ms));
    poke = false;
}

// Writes a picture of w x h pixels, 0x00RRGGBB each, as a PNG file.
void savePng(const string &f, const vector<u32> &px, int w, int h) {
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef x = CGBitmapContextCreate(
        (void *)px.data(), w, h, 8, w * 4, cs, kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
    CGImageRef i = CGBitmapContextCreateImage(x);
    CGImageDestinationRef d = CGImageDestinationCreateWithURL(
        (__bridge CFURLRef)[NSURL fileURLWithPath:@(f.c_str())], CFSTR("public.png"), 1, nullptr);
    if (d) {
        CGImageDestinationAddImage(d, i, nullptr);
        CGImageDestinationFinalize(d);
        CFRelease(d);
    }
    CGImageRelease(i);
    CGContextRelease(x);
    CGColorSpaceRelease(cs);
}

// ---- Keys and windows

// The character of Windows' code page 1252 for a Unicode character, 0 if there is none. Only 80h to 9Fh
// differ from Unicode.
static int cp1252(unichar u) {
    static const char16_t hi[] = u"€\u0081‚ƒ„…†‡ˆ‰Š‹Œ\u008dŽ\u008f\u0090‘’“”•–—˜™š›œ\u009džŸ";
    if (u < 128 || (u >= 160 && u < 256)) return u;
    for (int i = 0; i < 32; i++)
        if (hi[i] == u) return 128 + i;
    return 0;
}

// Mac key code (the index) -> virtual key of Windows, VK_... Letters are corrected in `key` for the user's
// keyboard layout. 0: no key.
static const u8 macVk[128] = {'A', 'S', 'D', 'F', 'H', 'G', 'Z', 'X', 'C', 'V', 0xe2, 'B', 'Q', 'W', 'E', 'R',
    'Y', 'T', '1', '2', '3', '4', '6', '5', 0xbb, '9', '7', 0xbd, '8', '0', 0xdd, 'O', 'U', 0xdb, 'I', 'P',
    13, 'L', 'J', 0xde, 'K', 0xba, 0xdc, 0xbc, 0xbf, 'N', 'M', 0xbe, 9, 0x20, 0xc0, 8, 0, 27, 0, 0, 0x10,
    0x14, 0x12, 0x11, 0x10, 0x12, 0x11, 0, 0, 0x6e, 0, 0x6a, 0, 0x6b, 0, 0x90, 0, 0, 0, 0x6f, 13, 0, 0x6d, 0,
    0, 0, 0x60, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0, 0x68, 0x69, 0, 0, 0, 0x74, 0x75, 0x76, 0x72,
    0x77, 0x78, 0, 0x7a, 0, 0, 0, 0, 0, 0x79, 0, 0x7b, 0, 0, 0x2d, 0x24, 0x21, 0x2e, 0x73, 0x23, 0x71, 0x22,
    0x70, 0x25, 0x27, 0x28, 0x26, 0};

// cursorNow   the pointer that Windows wants
// wins        our Mac windows by handle; see the top of this file
// ourKey      we are making a window the key window ourselves, so do not report that as a click by the user
static NSCursor *cursorNow;
static NSMutableDictionary<NSNumber *, NSWindow *> *wins;
static bool ourKey, seamless;

// The size of the classic desktop.
static int deskW, deskH;

// Moving a window with the mouse. The Mac moves it directly in the mouse event, without waiting for the core.
// dragH    the window, 0: none            dragX, dragY   where the mouse holds it
// dragged  it has been moved this way     dragL, dragT   its left and top edge now
static u16 dragH;
static int dragX, dragY, dragL, dragT;
static bool dragged;
static void moveDragged(int x, int y);

// For the test command "glide": the times at which the picture changed during a drag.
static bool gliding;
static vector<double> frames;

static void frameShown() {
    if (gliding) frames.push_back(CACurrentMediaTime());
}

// A rectangle of the Windows screen in AppKit's coordinates.
static NSRect toMac(Rc r) {
    return NSMakeRect(offX + r.l, offY - r.b, r.w(), r.h());
}

@interface W31View : NSView
@end

// One of our Mac windows. px, pw: its picture and the width of it. shaped: parts are transparent (icons).
@interface W31Win : NSWindow {
@public
    u16 h;
    std::shared_ptr<vector<u32>> px;
    int pw;
    bool shaped;
}
@end
@implementation W31Win

- (BOOL)canBecomeKeyWindow {
    return YES;
}

- (BOOL)canBecomeMainWindow {
    return YES;
}

// macOS would push a window back below the menu bar. Windows decides where its windows are, and those of the
// tests are outside the screen.
- (NSRect)constrainFrameRect:(NSRect)r toScreen:(NSScreen *)s {
    return h || hidden ? r : [super constrainFrameRect:r toScreen:s];
}

// The user clicked on the window or chose it in another way: the core makes it the active one.
- (void)becomeKeyWindow {
    [super becomeKeyWindow];
    if (!ourKey && h) postInput({InActivate, h, 0, 0, 0, msNow()});
}

// Closing from the Mac's side. The core gets the request and decides.
- (void)performClose:(id)s {
    if (!h) {
        postInput({InQuit, 0, 0, 0, 0, msNow()});
        return;
    }
    postInput({InClose, h, 0, 0, 0, msNow()});
}

@end

// The contents of every window, in both ways of showing. down: number of mouse buttons that are pressed.
@implementation W31View {
    int down;
}

- (BOOL)acceptsFirstMouse:(NSEvent *)e {
    return YES;
}

- (BOOL)acceptsFirstResponder {
    return YES;
}

- (BOOL)isFlipped {
    return YES;
}

// Tracking also while the app is not in front, because the pointer over our windows is Windows' pointer.
- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    for (NSTrackingArea *t in self.trackingAreas.copy) [self removeTrackingArea:t];
    [self addTrackingArea:[[NSTrackingArea alloc]
                              initWithRect:NSZeroRect
                                   options:NSTrackingMouseMoved | NSTrackingMouseEnteredAndExited |
                                           NSTrackingCursorUpdate | NSTrackingActiveAlways |
                                           NSTrackingInVisibleRect
                                     owner:self
                                  userInfo:nil]];
}

- (void)cursorUpdate:(NSEvent *)e {
    [cursorNow ?: NSCursor.arrowCursor set];
}

// Position on the classic desktop. Clamped, since a drag may leave the window.
- (NSPoint)onDesk:(NSEvent *)e {
    NSPoint p = [self convertPoint:e.locationInWindow fromView:nil];
    return NSMakePoint(std::clamp<int>(floor(p.x), 0, deskW - 1), std::clamp<int>(floor(p.y), 0, deskH - 1));
}

// Sends a mouse event. k: InMove, InDown or InUp. b: 0 left, 1 right.
- (void)mouse:(NSEvent *)e kind:(int)k button:(int)b {
    // Classic: the core finds out which window is hit.
    if (!((W31Win *)self.window)->h) {
        NSPoint p = [self onDesk:e];
        if (dragH && down && k == InMove) moveDragged(p.x, p.y);
        if (k == InDown) down++;
        if (k == InUp && down) down--;
        postInput({k, 0, (int)p.x, (int)p.y, b, msNow()});
        return;
    }
    // Seamless: the Mac knows the window. While a button is down the event goes without one (0), because then
    // the window that holds the mouse gets it, wherever the pointer is.
    NSPoint p = hidden ? [self.window convertPointToScreen:e.locationInWindow] : NSEvent.mouseLocation;
    int x = floor(p.x - offX), y = floor(offY - p.y);
    W31Win *w = (W31Win *)self.window;
    if (dragH && down && k == InMove) moveDragged(x, y);
    if (k == InDown) down++;
    if (k == InUp && down) down--;
    postInput({k, (u16)(k == InDown || (k == InMove && !down) ? w->h : 0), x, y, b, msNow()});
}

- (void)mouseMoved:(NSEvent *)e {
    [self mouse:e kind:InMove button:0];
}

- (void)mouseDragged:(NSEvent *)e {
    [self mouse:e kind:InMove button:0];
}

- (void)rightMouseDragged:(NSEvent *)e {
    [self mouse:e kind:InMove button:0];
}

// Control and a click is a right click, as usual on the Mac. Its "up" follows at once, because the later
// mouseUp belongs to the left button.
- (void)mouseDown:(NSEvent *)e {
    bool r = e.modifierFlags & NSEventModifierFlagControl;
    [self mouse:e kind:InDown button:r];
    if (r) [self mouse:e kind:InUp button:1];
}

- (void)mouseUp:(NSEvent *)e {
    if (down) [self mouse:e kind:InUp button:0];
}

- (void)rightMouseDown:(NSEvent *)e {
    [self mouse:e kind:InDown button:1];
}

- (void)rightMouseUp:(NSEvent *)e {
    [self mouse:e kind:InUp button:1];
}

// Windows 3.1 has no wheel; user.cpp turns it into scrolling. Small steps of a trackpad add up in `rest`
// until they make a line, 16 points each.
- (void)scrollWheel:(NSEvent *)e {
    static double rest;
    rest += e.hasPreciseScrollingDeltas ? e.scrollingDeltaY / 16 : e.scrollingDeltaY;
    int n = (int)rest;
    if (!n) return;
    rest -= n;
    if (!((W31Win *)self.window)->h) {
        NSPoint q = [self onDesk:e];
        postInput({InWheel, 0, (int)q.x, (int)q.y, n, msNow()});
        return;
    }
    NSPoint p = NSEvent.mouseLocation;
    postInput(
        {InWheel, ((W31Win *)self.window)->h, (int)floor(p.x - offX), (int)floor(offY - p.y), n, msNow()});
}

// Sends a key event. The record InKey has x: scan code, y: character, a: virtual key, + 100h for down.
- (void)key:(NSEvent *)e down:(bool)d {
    int vk = e.keyCode < 128 ? macVk[e.keyCode] : 0;
    // Letters come from the keyboard layout and not from the place of the key, so Z is Z on a German
    // keyboard.
    NSString *plain = e.charactersIgnoringModifiers, *s = e.characters;
    if (plain.length) {
        unichar u = [plain.uppercaseString characterAtIndex:0];
        if (u >= 'A' && u <= 'Z') vk = u;
    }
    if (!vk) return;
    bool cmd = e.modifierFlags & NSEventModifierFlagCommand;
    int ch = 0;
    // The character that this key types. With Alt it is the one without Alt, since the Mac would give a
    // special character. Function keys and the arrows have private characters, which are none for Windows.
    if (d) {
        if (altDown) s = plain;
        if (s.length) ch = cp1252([s characterAtIndex:0]);
        if (vk == 13) ch = 13;
        if (vk == 8) ch = 8;
        if (ch == 127 || (e.modifierFlags & NSEventModifierFlagFunction && ch < 32)) ch = 0;
    }
    int sc = scanOfVk(vk);
    u32 t = msNow();
    // Command works as Ctrl: down and up of both keys at once, because the Mac does not report the "up" of a
    // key while Command is held. 11h is VK_CONTROL, 29 its scan code.
    if (cmd) {
        if (!d) return;
        postInput({InKey, 0, 29, 0, 0x111, t});
        postInput({InKey, 0, sc, ch, vk | 0x100, t});
        postInput({InKey, 0, sc, 0, vk, t});
        postInput({InKey, 0, 29, 0, 0x11, t});
        return;
    }
    postInput({InKey, 0, sc, ch, vk | (d ? 0x100 : 0), t});
}

// The left Option key is down.
static bool altDown;

- (void)keyDown:(NSEvent *)e {
    [self key:e down:true];
}

- (void)keyUp:(NSEvent *)e {
    [self key:e down:false];
}

// These Command shortcuts go to Windows as Ctrl+C and so on. Others, such as Command+Q, are for the menus.
- (BOOL)performKeyEquivalent:(NSEvent *)e {
    if (e.type == NSEventTypeKeyDown && (e.modifierFlags & NSEventModifierFlagCommand) &&
        e.charactersIgnoringModifiers.length &&
        strchr("cvxzansfpo", [e.charactersIgnoringModifiers characterAtIndex:0] & 127)) {
        [self key:e down:true];
        return YES;
    }
    return [super performKeyEquivalent:e];
}

// Shift, Control and Option. The left Option key (58) is Alt; the right one types the special characters of
// the Mac keyboard and is not reported.
- (void)flagsChanged:(NSEvent *)e {
    int k = e.keyCode, vk = k < 128 ? macVk[k] : 0;
    NSEventModifierFlags f = e.modifierFlags;
    bool d;
    if (vk == 0x10)
        d = f & NSEventModifierFlagShift;
    else if (vk == 0x11)
        d = f & NSEventModifierFlagControl;
    else if (k == 58) {
        d = f & NSEventModifierFlagOption;
        altDown = d;
    } else
        return;
    postInput({InKey, 0, scanOfVk(vk), 0, vk | (d ? 0x100 : 0), msNow()});
}

@end

// An image that shares its memory with px and keeps it alive. The highest byte of each pixel becomes the
// opacity; in a shaped picture the color FF00FEh is transparent. pw: width.
static CGImageRef image(std::shared_ptr<vector<u32>> px, int pw, bool shaped) {
    int n = px->size();
    auto *keep = new std::shared_ptr<vector<u32>>(px);
    vector<u32> &v = **keep;
    for (u32 &p : v) p = shaped && p == 0xff00fe ? 0 : p | 0xff000000;
    CGDataProviderRef d = CGDataProviderCreateWithData(keep, v.data(), n * 4,
        [](void *k, const void *, size_t) { delete (std::shared_ptr<vector<u32>> *)k; });
    static CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGImageRef i = CGImageCreate(pw, n / pw, 8, 32, pw * 4, cs,
        kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little, d, nullptr, false,
        kCGRenderingIntentDefault);
    CGDataProviderRelease(d);
    return i;
}

// ---- Seamless: a Mac window for each window

// Makes or updates the Mac window for h. r: its place on the Windows screen, px: a new picture or null if
// only the place or title changes, top: always in front of others.
void hostWindow(u16 h, Rc r, const string &title, std::shared_ptr<vector<u32>> px, bool top, bool shaped) {
    if (headless) return;
    NSString *t = [[NSString alloc] initWithBytes:title.data()
                                           length:title.size()
                                         encoding:NSWindowsCP1252StringEncoding]
                      ?: @"";
    dispatch_async(dispatch_get_main_queue(), ^{
        W31Win *w = (W31Win *)wins[@(h)];
        bool fresh = !w;
        if (!w) {
            w = [[W31Win alloc] initWithContentRect:toMac(r)
                                          styleMask:NSWindowStyleMaskBorderless
                                            backing:NSBackingStoreBuffered
                                              defer:NO];
            w.releasedWhenClosed = NO;
            w->h = h;
            W31View *v = [W31View new];
            v.wantsLayer = YES;
            v.layerContentsRedrawPolicy = NSViewLayerContentsRedrawNever;
            w.contentView = v;
            // No smoothing, and a picture that is too small for a moment is not stretched.
            v.layer.magnificationFilter = kCAFilterNearest;
            v.layer.contentsGravity = kCAGravityTopLeft;
            w.animationBehavior = NSWindowAnimationBehaviorNone;
            w.collectionBehavior = NSWindowCollectionBehaviorFullScreenNone;
            [w makeFirstResponder:v];
            wins[@(h)] = w;
        }
        NSRect f = toMac(r);
        // While the mouse moves it, its place on the Mac is newer than r.
        if (dragged && h == dragH) f.origin = w.frame.origin;
        if (!NSEqualRects(f, w.frame)) [w setFrame:f display:NO];
        if (![w.title isEqual:t]) w.title = t;
        w.level = top ? NSFloatingWindowLevel : NSNormalWindowLevel;
        if (px && r.w() > 0) {
            w->px = px;
            w->pw = r.w();
            w->shaped = shaped;
            w.opaque = !shaped;
            w.backgroundColor = shaped ? NSColor.clearColor : NSColor.blackColor;
            w.hasShadow = !shaped;
            CGImageRef i = image(px, r.w(), shaped);
            [CATransaction begin];
            [CATransaction setDisableActions:YES];
            // One dot is one point. On a Retina display it covers four pixels.
            w.contentView.layer.contentsScale = 1;
            w.contentView.layer.contents = (__bridge id)i;
            [CATransaction commit];
            CGImageRelease(i);
        }
        if (fresh) {
            if (hidden)
                [w orderBack:nil];
            else
                [w orderFront:nil];
        }
    });
}

// ---- Classic: one Mac window with the desktop

// theApp    the delegate of the window
// layers    the windows on the desktop by handle
// scenePend showScene is queued already
//
// The others hold the newest scene from the core and are guarded by sceneMu: sceneW has all windows from
// front to back, scenePx the pictures that have changed, sceneBg a new wallpaper, sceneWd and sceneHt the
// size.
static id theApp;
static NSMutableDictionary<NSNumber *, CALayer *> *layers;
static std::mutex sceneMu;
static vector<SceneWin> sceneW;
static std::map<u16, std::shared_ptr<vector<u32>>> scenePx;
static std::shared_ptr<vector<u32>> sceneBg;
static int sceneWd, sceneHt;
static bool scenePend;

// The position of a layer for x, y counted from the top, whichever way the layer itself counts. h: height.
static CGPoint place(CALayer *root, int x, int y, int h) {
    return root.contentsAreFlipped ? CGPointMake(x, y) : CGPointMake(x, root.bounds.size.height - y - h);
}

// Moves the window of the current drag, straight from the mouse event. x, y: the mouse on the desktop.
static void moveDragged(int x, int y) {
    dragL = x - dragX;
    dragT = y - dragY;
    dragged = true;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    if (NSWindow *w = wins[@(dragH)])
        [w setFrameOrigin:NSMakePoint(offX + dragL, offY - dragT - w.frame.size.height)];
    else if (CALayer *l = layers[@(dragH)])
        l.position = place(l.superlayer, dragL, dragT, l.bounds.size.height);
    [CATransaction commit];
    frameShown();
}

// The core starts a drag of window h, or ends it with h = 0. dx, dy: the mouse within the window.
void hostDrag(u16 h, int dx, int dy) {
    if (headless) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        dragH = h;
        dragX = dx;
        dragY = dy;
        dragged = false;
    });
}

// kept: where the user left the window, see Place in shell.h. moving: it is on its way to or from full
// screen.
static Place kept;
static bool moving;

// Remembers the window for the next start. In full screen and seamless the last normal frame stays.
static void keep(NSWindow *w) {
    if (hidden || moving) return;
    kept.seamless = seamless;
    kept.full = !seamless && w && (w.styleMask & NSWindowStyleMaskFullScreen);
    if (w && !kept.full && !seamless) kept.frame = w.frame;
    shellKeep(kept);
}

// Shows the newest scene; runs on the main thread. Scenes that came faster than they could be shown are
// skipped, but none of their pictures is lost, because scenePx collects them.
static void showScene() {
    vector<SceneWin> v;
    std::map<u16, std::shared_ptr<vector<u32>>> px;
    std::shared_ptr<vector<u32>> bg;
    int sw, sh;
    {
        std::lock_guard<std::mutex> g(sceneMu);
        scenePend = false;
        v = sceneW;
        px.swap(scenePx);
        bg.swap(sceneBg);
        sw = sceneWd;
        sh = sceneHt;
    }
    // The Mac window, made with the first scene.
    W31Win *w = (W31Win *)wins[@0];
    bool fresh = !w;
    if (!w) {
        w = [[W31Win alloc] initWithContentRect:NSMakeRect(0, 0, deskW, deskH)
                                      styleMask:NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                                                NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable
                                        backing:NSBackingStoreBuffered
                                          defer:NO];
        w.releasedWhenClosed = NO;
        w->h = 0;
        w.title = @"One31";
        w.contentMinSize = NSMakeSize(640, 480);
        w.backgroundColor = NSColor.blackColor;
        W31View *v = [W31View new];
        v.wantsLayer = YES;
        v.layerContentsRedrawPolicy = NSViewLayerContentsRedrawNever;
        w.contentView = v;
        v.layer.magnificationFilter = kCAFilterNearest;
        v.layer.contentsGravity = kCAGravityTopLeft;
        w.collectionBehavior = NSWindowCollectionBehaviorFullScreenPrimary;
        [w makeFirstResponder:v];
        if (hidden)
            [w setFrameOrigin:NSMakePoint(offX, offY - w.frame.size.height)];
        else if (kept.frame.size.width)
            [w setFrame:kept.frame display:NO];
        else
            [w center];
        w.delegate = theApp;
        wins[@0] = w;
    }
    // All changes in one transaction and without the animations that layers have by default.
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    CALayer *root = w.contentView.layer;
    root.masksToBounds = YES;
    if (!layers) layers = [NSMutableDictionary new];
    if (bg) {
        w->px = bg;
        w->pw = sw;
        CGImageRef i = image(w->px, sw, false);
        root.contentsScale = 1;
        root.contents = (__bridge id)i;
        CGImageRelease(i);
    }
    // The windows, front to back: z gets smaller. `gone` ends up with the layers that have no window any
    // more.
    NSMutableSet *gone = [NSMutableSet setWithArray:layers.allKeys];
    int z = (int)v.size();
    for (auto &q : v) {
        NSNumber *k = @(q.h);
        [gone removeObject:k];
        CALayer *l = layers[k];
        auto p = px.find(q.h);
        if (!l) {
            l = [CALayer layer];
            l.anchorPoint = CGPointMake(0, 0);
            l.magnificationFilter = kCAFilterNearest;
            l.contentsScale = 1;
            layers[k] = l;
            [root addSublayer:l];
        }
        if (p != px.end() && p->second) {
            int h = p->second->size() / q.w;
            CGImageRef i = image(p->second, q.w, q.icon);
            l.bounds = CGRectMake(0, 0, q.w, h);
            l.opaque = !q.icon;
            l.contents = (__bridge id)i;
            CGImageRelease(i);
        }
        l.zPosition = z--;
        // The window under the mouse is moved by moveDragged.
        if (q.h != dragH || !dragged) l.position = place(root, q.l, q.t, l.bounds.size.height);
    }
    for (NSNumber *k in gone) {
        [layers[k] removeFromSuperlayer];
        [layers removeObjectForKey:k];
    }
    [CATransaction commit];
    frameShown();
    if (fresh) {
        if (hidden)
            [w orderBack:nil];
        else {
            [w makeKeyAndOrderFront:nil];
            if (kept.full && !(w.styleMask & NSWindowStyleMaskFullScreen)) {
                moving = true;
                [w toggleFullScreen:nil];
            }
        }
    }
}

// Takes a new scene from the core. px in v is null for a window whose picture has not changed; bg likewise.
void hostScene(vector<SceneWin> v, std::shared_ptr<vector<u32>> bg, int w, int h) {
    if (headless) return;
    std::lock_guard<std::mutex> g(sceneMu);
    for (auto &q : v)
        if (q.px) scenePx[q.h] = std::move(q.px);
    sceneW = std::move(v);
    if (bg) sceneBg = bg;
    sceneWd = w;
    sceneHt = h;
    if (scenePend) return;
    scenePend = true;
    dispatch_async(dispatch_get_main_queue(), ^{ showScene(); });
}

// What a Mac window shows, drawn into memory. For the command "shot" of liveScript.
static std::shared_ptr<vector<u32>> snap(W31Win *w) {
    CALayer *r = w.contentView.layer;
    int W = r.bounds.size.width, H = r.bounds.size.height;
    auto p = std::make_shared<vector<u32>>((size_t)W * H);
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef x = CGBitmapContextCreate(
        p->data(), W, H, 8, W * 4, cs, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
    if (r.contentsAreFlipped) {
        CGContextTranslateCTM(x, 0, H);
        CGContextScaleCTM(x, 1, -1);
    }
    [r renderInContext:x];
    CGContextRelease(x);
    CGColorSpaceRelease(cs);
    return p;
}

// Window h is gone. 0: the whole classic desktop, when the core changes to seamless.
void hostGone(u16 h) {
    if (headless) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        NSWindow *w = wins[@(h)];
        if (!h) [layers removeAllObjects];
        [wins removeObjectForKey:@(h)];
        [w orderOut:nil];
    });
}

// Puts the seamless windows in the order o, front to back, and makes `act` the active one. Without our app in
// front, only their order among each other changes.
void hostOrder(const vector<u16> &o, u16 act) {
    if (headless) return;
    vector<u16> v = o;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (hidden) return;
        NSWindow *prev = nil;
        for (u16 h : v) {
            NSWindow *w = wins[@(h)];
            if (!w) continue;
            if (!prev) {
                if (NSApp.isActive) [w orderFront:nil];
            } else if (w.level == prev.level)
                [w orderWindow:NSWindowBelow relativeTo:prev.windowNumber];
            prev = w;
        }
        NSWindow *k = wins[@(act)];
        if (k && NSApp.isActive && !k.isKeyWindow) {
            ourKey = true;
            [k makeKeyWindow];
            ourKey = false;
        }
    });
}

// ---- Pointer, clipboard and sound

// A new pointer: 32 x 32 pixels with opacity in the highest byte, and the point that clicks.
void hostCursor(std::shared_ptr<vector<u32>> px, int hx, int hy) {
    if (headless) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        NSBitmapImageRep *r = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:nullptr
                                                                      pixelsWide:32
                                                                      pixelsHigh:32
                                                                   bitsPerSample:8
                                                                 samplesPerPixel:4
                                                                        hasAlpha:YES
                                                                        isPlanar:NO
                                                                  colorSpaceName:NSDeviceRGBColorSpace
                                                                     bytesPerRow:128
                                                                    bitsPerPixel:32];
        u8 *d = r.bitmapData;
        for (int i = 0; i < 1024; i++) {
            u32 p = (*px)[i];
            d[i * 4] = p >> 16;
            d[i * 4 + 1] = p >> 8;
            d[i * 4 + 2] = p;
            d[i * 4 + 3] = p >> 24;
        }
        NSImage *im = [[NSImage alloc] initWithSize:NSMakeSize(32, 32)];
        [im addRepresentation:r];
        cursorNow = [[NSCursor alloc] initWithImage:im hotSpot:NSMakePoint(hx, hy)];
        // macOS asks for the pointer only when the mouse enters a window, so set it now if it is over one.
        if (NSApp.isActive)
            for (NSWindow *w in wins.allValues)
                if (NSPointInRect(NSEvent.mouseLocation, w.frame)) {
                    [cursorNow set];
                    break;
                }
    });
}

void hostBeep() {
    if (headless || mute) return;
    dispatch_async(dispatch_get_main_queue(), ^{ NSBeep(); });
}

// clipSeen: the state of the Mac's clipboard that Windows knows already. The other two are not used.
static string privClip;
static bool privNew;
static NSInteger clipSeen = -1;

// Windows has new text in its clipboard: give it to the Mac, with LF instead of CR LF.
void hostSetText(const string &s) {
    if (headless || hidden) return;
    string t;
    for (size_t i = 0; i < s.size(); i++)
        if (s[i] != '\r') t += s[i];
    NSString *n = [[NSString alloc] initWithBytes:t.data()
                                           length:t.size()
                                         encoding:NSWindowsCP1252StringEncoding];
    if (!n) return;
    NSPasteboard *p = NSPasteboard.generalPasteboard;
    [p clearContents];
    [p setString:n forType:NSPasteboardTypeString];
    clipSeen = p.changeCount;
}

// Text that is new in the Mac's clipboard since the last call. False if there is none.
bool hostText(string &s) {
    if (headless || hidden) return false;
    NSPasteboard *p = NSPasteboard.generalPasteboard;
    if (p.changeCount == clipSeen) return false;
    clipSeen = p.changeCount;
    NSString *n = [p stringForType:NSPasteboardTypeString];
    if (!n) return false;
    NSData *d = [n dataUsingEncoding:NSWindowsCP1252StringEncoding allowLossyConversion:YES];
    s.assign((const char *)d.bytes, d.length);
    return true;
}

// Moves the mouse pointer. CGWarpMouseCursorPosition counts from the top left corner of the main screen.
void hostWarp(int x, int y) {
    if (headless || hidden) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        if (!NSApp.isActive) return;
        if (NSWindow *d = wins[@0]) {
            NSPoint q = [d convertPointToScreen:[d.contentView convertPoint:NSMakePoint(x, y) toView:nil]];
            CGWarpMouseCursorPosition(CGPointMake(q.x, NSMaxY(NSScreen.screens[0].frame) - q.y));
            return;
        }
        CGWarpMouseCursorPosition(CGPointMake(offX + x, NSMaxY(NSScreen.screens[0].frame) - offY + y));
    });
}

// Plays a WAV file; an empty name stops it.
void hostPlay(const string &f) {
    if (headless || mute) return;
    string g = f;
    dispatch_async(dispatch_get_main_queue(), ^{
        static NSSound *s;
        [s stop];
        s = g.empty() ? nil : [[NSSound alloc] initWithContentsOfFile:@(g.c_str()) byReference:YES];
        [s play];
    });
}

// ---- Test scripts without windows: one command a line, the next one when the programs wait for input
//
//   wait 500             milliseconds            text Hello      types it
//   move, click, rclick, dblclick, down, up      with a place, see `place`
//   key alt+f4 enter     presses keys            hold ctrl, release ctrl
//   shot a.png           saves the screen        windows         lists all windows
//   run NOTEPAD.EXE      starts a program        leave           asks Windows to exit
//   quit                 ends the test           # ...           a comment

// at: the next line. resume: not before this time. lastX, lastY: the mouse.
static vector<string> script;
static size_t at;
static u32 resume;
static string shots = ".";
static int lastX, lastY;

static void sKey(int vk, int ch, bool d) {
    postInput({InKey, 0, scanOfVk(vk), d ? ch : 0, vk | (d ? 0x100 : 0), msNow()});
}

// The virtual key for a name: "f4" is 6Fh + 4, a single letter or digit is itself. 0 if unknown.
static int vkName(string s) {
    static const std::map<string, int> n = {{"enter", 13}, {"esc", 27}, {"tab", 9}, {"space", 32},
        {"back", 8}, {"left", 0x25}, {"up", 0x26}, {"right", 0x27}, {"down", 0x28}, {"home", 0x24},
        {"end", 0x23}, {"pgup", 0x21}, {"pgdn", 0x22}, {"ins", 0x2d}, {"del", 0x2e}, {"alt", 0x12},
        {"ctrl", 0x11}, {"shift", 0x10}};
    auto i = n.find(s);
    if (i != n.end()) return i->second;
    if (s.size() > 1 && s[0] == 'f') return 0x6f + atoi(s.c_str() + 1);
    return s.size() == 1 ? vkOfChar(s[0]) & 255 : 0;
}

int charOfVk(int vk, bool sh);

// Presses a key with its modifiers, for example "ctrl+shift+f4". Keys without a character send 0.
static void sPress(string s) {
    vector<int> mods;
    size_t p;
    while ((p = s.find('+')) != string::npos && p + 1 < s.size()) {
        mods.push_back(vkName(s.substr(0, p)));
        s = s.substr(p + 1);
    }
    bool sh = false;
    for (int m : mods) {
        sKey(m, 0, true);
        sh |= m == 0x10;
    }
    int vk = vkName(s);
    sKey(vk, vk >= 0x21 && vk <= 0x2e ? 0 : vk >= 0x70 && vk < 0x88 ? 0 : charOfVk(vk, sh), true);
    sKey(vk, 0, false);
    for (size_t i = mods.size(); i--;) sKey(mods[i], 0, false);
}

static void sMouse(int k, int b = 0) {
    postInput({k, 0, lastX, lastY, b, msNow()});
}

// The visible control in w with this text, not counting the & of its shortcut.
static Wnd *byText(Wnd *w, const string &t) {
    for (Wnd *k : w->kids)
        if (k->vis()) {
            string s = k->text;
            s.erase(std::remove(s.begin(), s.end(), '&'), s.end());
            if (s == t && k->child()) return k;
            if (Wnd *r = byText(k, t)) return r;
        }
    return nullptr;
}

// Reads a place into lastX, lastY: "x y" on the screen, "x y in" within the active window, or the text of a
// control in quotes, which means its middle.
static void place(std::istringstream &s) {
    string q;
    std::getline(s, q);
    size_t a0 = q.find('"');
    if (a0 != string::npos) {
        string t = q.substr(a0 + 1, q.rfind('"') - a0 - 1);
        if (Wnd *w = byText(active ? active : desk, t)) {
            lastX = (w->wr.l + w->wr.r) / 2;
            lastY = (w->wr.t + w->wr.b) / 2;
        } else
            fprintf(stderr, "script: no control \"%s\"\n", t.c_str());
        return;
    }
    std::istringstream z(q);
    string in;
    z >> lastX >> lastY >> in;
    if (in == "in" && active) {
        lastX += active->wr.l;
        lastY += active->wr.t;
    }
}

// Runs the next command if its time has come. False: the script is over.
bool hostScript() {
    if ((s32)(msNow() - resume) < 0) return true;
    // Wait until the core has taken the input of the last command.
    {
        std::lock_guard<std::mutex> g(mu);
        if (!inq.empty()) return true;
    }
    if (at >= script.size()) return false;
    string l = script[at++];
    std::istringstream s(l);
    string op;
    s >> op;
    // 60 ms after each command, unless the command says otherwise.
    resume = msNow() + 60;
    if (op.empty() || op[0] == '#') {
        resume = msNow();
        return true;
    }
    if (getenv("VERBOSE")) fprintf(stderr, "> %s\n", l.c_str());
    if (op == "wait") {
        int n = 100;
        s >> n;
        resume = msNow() + n;
    } else if (op == "move") {
        place(s);
        sMouse(InMove);
    } else if (op == "click" || op == "rclick" || op == "dblclick") {
        place(s);
        int b = op == "rclick";
        sMouse(InMove);
        for (int i = 0; i < (op == "dblclick" ? 2 : 1); i++) {
            sMouse(InDown, b);
            sMouse(InUp, b);
        }
    } else if (op == "down" || op == "up") {
        place(s);
        sMouse(InMove);
        sMouse(op == "down" ? InDown : InUp);
    } else if (op == "key") {
        string k;
        while (s >> k) sPress(k);
    } else if (op == "hold" || op == "release") {
        string k;
        s >> k;
        sKey(vkName(k), 0, op == "hold");
    } else if (op == "text") {
        string t = l.substr(5);
        for (char ch : t) {
            int v = vkOfChar((u8)ch);
            if (v < 0) continue;
            if (v & 0x100) sKey(0x10, 0, true);
            sKey(v & 255, (u8)ch, true);
            sKey(v & 255, 0, false);
            if (v & 0x100) sKey(0x10, 0, false);
        }
    } else if (op == "shot") {
        string f;
        s >> f;
        vector<u32> o;
        compose(o);
        int cut = 0;
        if (s >> cut) {}
        savePng(shots + "/" + f, o, scrW, scrH);
        resume = msNow();
    } else if (op == "run") {
        string r;
        std::getline(s, r);
        runProgram(r.substr(r.find_first_not_of(' ')));
    } else if (op == "windows") {
        dumpTree(desk, 0);
        resume = msNow();
    } else if (op == "quit")
        return false;
    // As if the Mac asked Windows to exit; see leave.h.
    else if (op == "leave")
        leaveState = 1;
    else
        fprintf(stderr, "script: %s?\n", op.c_str());
    return true;
}

// ---- The application

// Windows has ended with code r. Called on the core's thread and does not return.
void hostEnd(int r) {
    fflush(nullptr);
    if (headless || hidden) _exit(r);
    dispatch_async(dispatch_get_main_queue(), ^{ shellEnded(); });
    for (;;) pause();
}

// root: C: as a Mac path. prog: the first program.
@interface W31App : NSObject <NSApplicationDelegate, NSWindowDelegate> {
@public
    string root, prog;
}
@end
@implementation W31App

// An entry of the menu Programs. representedObject is the file name.
- (void)start:(NSMenuItem *)i {
    runProgram([i.representedObject UTF8String]);
}

- (void)runAsk:(id)s {
    NSAlert *a = [NSAlert new];
    a.messageText = @"Run a Windows program";
    a.informativeText = @"Its name in the Windows folder, or the full path such as C:\\GAMES\\GAME.EXE.";
    NSTextField *t = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 260, 24)];
    a.accessoryView = t;
    [a addButtonWithTitle:@"Run"];
    [a addButtonWithTitle:@"Cancel"];
    a.window.initialFirstResponder = t;
    if ([a runModal] == NSAlertFirstButtonReturn && t.stringValue.length)
        runProgram(t.stringValue.UTF8String);
}

// Tells the core how to show its windows and how large the screen is. The core then changes over by itself.
- (void)postMode {
    if (seamless) {
        NSRect v = NSScreen.mainScreen.visibleFrame;
        postInput({InMode, 1, (int)v.size.width, (int)v.size.height, 0, msNow()});
    } else
        postInput({InMode, 0, deskW, deskH, 0, msNow()});
}

// View > Seamless Windows. Full screen ends first; windowDidExitFullScreen then goes on.
- (void)toggleSeamless:(id)s {
    seamless = !seamless;
    NSWindow *w = wins[@0];
    if (seamless && w && (w.styleMask & NSWindowStyleMaskFullScreen)) {
        [w toggleFullScreen:nil];
        return;
    }
    keep(w);
    [self postMode];
}

- (void)windowWillEnterFullScreen:(NSNotification *)n {
    moving = true;
}

- (void)windowDidEnterFullScreen:(NSNotification *)n {
    moving = false;
    keep(n.object);
    [self sized:n.object];
}

- (void)windowDidFailToEnterFullScreen:(NSWindow *)w {
    moving = false;
    [self sized:w];
}

- (void)windowWillExitFullScreen:(NSNotification *)n {
    moving = true;
}

- (void)windowDidExitFullScreen:(NSNotification *)n {
    moving = false;
    keep(n.object);
    [self sized:n.object];
}

- (void)windowDidMove:(NSNotification *)n {
    if (wins[@0] == n.object) keep(n.object);
}

- (BOOL)validateMenuItem:(NSMenuItem *)i {
    if (i.action == @selector(toggleSeamless:))
        i.state = seamless ? NSControlStateValueOn : NSControlStateValueOff;
    return YES;
}

// The Mac window has a new size: the desktop of Windows gets the same.
- (void)sized:(NSWindow *)w {
    NSSize z = w.contentView.frame.size;
    int W0 = z.width, H0 = z.height;
    if (wins[@0] == w && !seamless && W0 == deskW && H0 == deskH) return;
    if (!(w.styleMask & NSWindowStyleMaskFullScreen) || !seamless) {
        deskW = W0;
        deskH = H0;
    }
    [self postMode];
}

// While the user drags the edge the desktop waits; windowDidEndLiveResize then does it once.
- (void)windowDidResize:(NSNotification *)n {
    NSWindow *w = n.object;
    if (wins[@0] == w) keep(w);
    if (!w.inLiveResize && !seamless && wins[@0] == w) [self sized:w];
}

- (void)windowDidEndLiveResize:(NSNotification *)n {
    [self sized:n.object];
}

- (BOOL)windowShouldClose:(NSWindow *)w {
    shellLeave();
    return NO;
}

// Closes everything without our helper: each program gets a request to close.
- (bool)force {
    postInput({InQuit, 0, 0, 0, 0, msNow()});
    return true;
}

- (void)applicationDidResignActive:(NSNotification *)n {
    postInput({InDeactivate, 0, 0, 0, 0, msNow()});
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)a {
    shellLeave();
    return NSTerminateCancel;
}

// The menu Programs, also in the Dock. An empty name is a line between groups.
- (NSMenu *)programs {
    NSMenu *p = [[NSMenu alloc] initWithTitle:@"Programs"];
    static const char *const list[][2] = {{"Program Manager", "PROGMAN.EXE"}, {"File Manager", "WINFILE.EXE"},
        {"Control Panel", "CONTROL.EXE"}, {"", ""}, {"Notepad", "NOTEPAD.EXE"}, {"Write", "WRITE.EXE"},
        {"Paintbrush", "PBRUSH.EXE"}, {"Calculator", "CALC.EXE"}, {"Clock", "CLOCK.EXE"},
        {"Cardfile", "CARDFILE.EXE"}, {"Calendar", "CALENDAR.EXE"}, {"Character Map", "CHARMAP.EXE"},
        {"", ""}, {"Minesweeper", "WINMINE.EXE"}, {"Solitaire", "SOL.EXE"}};
    for (auto &l : list) {
        if (!*l[0]) {
            [p addItem:NSMenuItem.separatorItem];
            continue;
        }
        NSMenuItem *i = [p addItemWithTitle:@(l[0]) action:@selector(start:) keyEquivalent:@""];
        i.target = self;
        i.representedObject = @(l[1]);
    }
    [p addItem:NSMenuItem.separatorItem];
    [p addItemWithTitle:@"Run…" action:@selector(runAsk:) keyEquivalent:@"r"].target = self;
    return p;
}

- (NSMenu *)applicationDockMenu:(NSApplication *)a {
    return [self programs];
}

// Tests with HIDDEN use the drive of the command line as it is; the app sets Windows up first if needed.
- (void)applicationDidFinishLaunching:(NSNotification *)n {
    if (hidden)
        [self begin];
    else
        shellReady(^(const string &d) {
            self->root = d;
            [self begin];
        });
}

// Makes the menus, decides on the size of the desktop and starts the core on its own thread.
- (void)begin {
    wins = [NSMutableDictionary new];
    NSMenu *bar = [NSMenu new];
    NSMenuItem *i;
    shellMenus(bar, ^{ return [self force]; });
    i = [bar addItemWithTitle:@"Programs" action:nil keyEquivalent:@""];
    i.submenu = [self programs];
    i = [bar addItemWithTitle:@"View" action:nil keyEquivalent:@""];
    NSMenu *vm = [[NSMenu alloc] initWithTitle:@"View"];
    i.submenu = vm;
    [vm addItemWithTitle:@"Seamless Windows" action:@selector(toggleSeamless:) keyEquivalent:@""].target =
        self;
    NSApp.mainMenu = bar;
    // Without an earlier window: up to 1600 x 1200, with 32 points left for the title bar.
    NSRect v = NSScreen.mainScreen.visibleFrame;
    deskW = std::min<int>(1600, v.size.width);
    deskH = std::min<int>(1200, v.size.height - 32);
    if (const char *z = getenv("SIZE")) sscanf(z, "%dx%d", &deskW, &deskH);
    // As the user left it: the whole screen, or the size of the old window without its title bar.
    else if (kept = shellPlace(); kept.full) {
        deskW = NSScreen.mainScreen.frame.size.width;
        deskH = NSScreen.mainScreen.frame.size.height;
    } else if (kept.frame.size.width) {
        NSSize c = [NSWindow contentRectForFrameRect:kept.frame styleMask:NSWindowStyleMaskTitled].size;
        deskW = c.width;
        deskH = c.height;
    }
    seamless = getenv("SEAMLESS") || kept.seamless;
    classic = !seamless;
    scrW = seamless ? v.size.width : deskW;
    scrH = seamless ? v.size.height : deskH;
    theApp = self;
    offX = v.origin.x;
    offY = NSMaxY(v);
    // Far to the right of all screens.
    if (hidden) offX += 20000;
    if (!hidden) [NSApp activate];
    string r = root, p = prog;
    std::thread([r, p] { hostEnd(coreMain(r, p)); }).detach();
    if (hidden) [self liveScript];
}

// Drags in window w from a to b within ms milliseconds, with 120 mouse events a second, and prints how often
// the picture changed and the longest wait between two pictures.
- (void)glide:(NSWindow *)w from:(NSPoint)a to:(NSPoint)b ms:(int)ms {
    NSPoint o = w.frame.origin;
    // The window may move during the drag, but the positions are meant for the place where it started.
    auto ev = [w, o](NSEventType ty, double X, double Y) {
        X += o.x - w.frame.origin.x;
        Y -= o.y - w.frame.origin.y;
        [w sendEvent:[NSEvent mouseEventWithType:ty
                                        location:NSMakePoint(X + .5, w.contentView.frame.size.height - Y - .5)
                                   modifierFlags:0
                                       timestamp:NSProcessInfo.processInfo.systemUptime
                                    windowNumber:w.windowNumber
                                         context:nil
                                     eventNumber:0
                                      clickCount:1
                                        pressure:1]];
    };
    double t0 = CACurrentMediaTime();
    __block int n = 0;
    frames.clear();
    gliding = true;
    ev(NSEventTypeLeftMouseDown, a.x, a.y);
    [NSTimer
        scheduledTimerWithTimeInterval:1 / 120.
                               repeats:YES
                                 block:^(NSTimer *t) {
                                     double f = std::min(1., (CACurrentMediaTime() - t0) * 1000 / ms);
                                     ev(NSEventTypeLeftMouseDragged, a.x + (b.x - a.x) * f,
                                         a.y + (b.y - a.y) * f);
                                     n++;
                                     if (f < 1) return;
                                     [t invalidate];
                                     gliding = false;
                                     ev(NSEventTypeLeftMouseUp, b.x, b.y);
                                     double gap = 0, last = t0;
                                     int late = 0;
                                     // 1/45 of a second is 22 ms.
                                     for (double x : frames) {
                                         gap = std::max(gap, x - last);
                                         late += x - last > 1 / 45.;
                                         last = x;
                                     }
                                     fprintf(stderr,
                                         "glide: %d mouse events, %zu pictures in %d ms, longest wait %.0f ms, %d waits over 22 ms\n",
                                         n, frames.size(), ms, gap * 1000, late);
                                 }];
}

// The commands of a test with HIDDEN=1, one every 0.4 seconds. They take the same way as real events, on
// windows outside the screen. The title may be only the start of the real one; "One31" is the classic
// desktop.
//
//   click x y title, dblclick x y title          x, y within the Mac window, from its top left corner
//   drag x y x2 y2 title, glide x y x2 y2 ms title
//   text Hello      shot a.png title             run NOTEPAD.EXE
//   list            all Mac windows              seamless        on or off
//   size 800 600    of the classic window        quit
- (void)liveScript {
    __block size_t k = 0;
    [NSTimer
        scheduledTimerWithTimeInterval:0.4
                               repeats:YES
                                 block:^(NSTimer *t) {
                                     if (k >= script.size()) {
                                         fflush(nullptr);
                                         _exit(0);
                                     }
                                     std::istringstream s(script[k++]);
                                     string op;
                                     int x = 0, y = 0;
                                     s >> op;
                                     NSWindow *w = nil;
                                     // Sets w to the Mac window with the title in the rest of the line.
                                     // wantTitle has no use.
                                     auto find = [&](int wantTitle) {
                                         string q;
                                         std::getline(s, q);
                                         q = q.size() ? q.substr(1) : q;
                                         for (NSWindow *z in wins.allValues)
                                             if ([z.title hasPrefix:@(q.c_str())]) w = z;
                                         (void)wantTitle;
                                     };
                                     if (op == "click" || op == "drag" || op == "dblclick") {
                                         int x2 = 0, y2 = 0;
                                         s >> x >> y;
                                         if (op == "drag") s >> x2 >> y2;
                                         find(0);
                                         if (!w) {
                                             fprintf(
                                                 stderr, "no Mac window for: %s\n", script[k - 1].c_str());
                                             return;
                                         }
                                         auto ev = [&](NSEventType ty, int X, int Y) {
                                             [w sendEvent:[NSEvent
                                                              mouseEventWithType:ty
                                                                        location:NSMakePoint(X + .5,
                                                                                     w.contentView.frame.size
                                                                                             .height -
                                                                                         Y - .5)
                                                                   modifierFlags:0
                                                                       timestamp:NSProcessInfo.processInfo
                                                                                     .systemUptime
                                                                    windowNumber:w.windowNumber
                                                                         context:nil
                                                                     eventNumber:0
                                                                      clickCount:1
                                                                        pressure:1]];
                                         };
                                         ev(NSEventTypeLeftMouseDown, x, y);
                                         if (op == "drag") {
                                             ev(NSEventTypeLeftMouseDragged, x2, y2);
                                             x = x2;
                                             y = y2;
                                         }
                                         ev(NSEventTypeLeftMouseUp, x, y);
                                         if (op == "dblclick") {
                                             ev(NSEventTypeLeftMouseDown, x, y);
                                             ev(NSEventTypeLeftMouseUp, x, y);
                                         }
                                     } else if (op == "glide") {
                                         int x2 = 0, y2 = 0, ms = 0;
                                         s >> x >> y >> x2 >> y2 >> ms;
                                         find(0);
                                         if (w)
                                             [self glide:w
                                                    from:NSMakePoint(x, y)
                                                      to:NSMakePoint(x2, y2)
                                                      ms:ms];
                                     } else if (op == "text") {
                                         string q;
                                         std::getline(s, q);
                                         q = q.substr(1);
                                         // Any of our windows will do: keys go to the active program. kc is
                                         // the Mac key code that types ch.
                                         for (char ch : q) {
                                             int vk = vkOfChar((u8)ch) & 255, kc = 0;
                                             for (int j = 0; j < 128; j++)
                                                 if (macVk[j] == vk) {
                                                     kc = j;
                                                     break;
                                                 }
                                             NSString *cs = [NSString stringWithFormat:@"%c", ch];
                                             for (NSWindow *z in wins.allValues) {
                                                 for (NSEventType ty : {NSEventTypeKeyDown, NSEventTypeKeyUp})
                                                     [z.contentView
                                                         tryToPerform:ty == NSEventTypeKeyDown
                                                                          ? @selector(keyDown:)
                                                                          : @selector(keyUp:)
                                                                 with:[NSEvent keyEventWithType:ty
                                                                                             location:
                                                                                                 NSZeroPoint
                                                                                        modifierFlags:0
                                                                                            timestamp:0
                                                                                         windowNumber:
                                                                                             z.windowNumber
                                                                                              context:nil
                                                                                           characters:cs
                                                                          charactersIgnoringModifiers:cs
                                                                                            isARepeat:NO
                                                                                              keyCode:kc]];
                                                 break;
                                             }
                                         }
                                     } else if (op == "shot") {
                                         string f;
                                         s >> f;
                                         find(0);
                                         if (!w) {
                                             fprintf(
                                                 stderr, "no Mac window for: %s\n", script[k - 1].c_str());
                                             return;
                                         }
                                         W31Win *z = (W31Win *)w;
                                         auto p = snap(z);
                                         int W = z.contentView.layer.bounds.size.width;
                                         savePng(shots + "/" + f, *p, W, (int)p->size() / W);
                                     } else if (op == "list")
                                         for (NSNumber *h in wins) {
                                             NSWindow *z = wins[h];
                                             fprintf(stderr, "Mac window %04x \"%s\" %.0f,%.0f %.0fx%.0f\n",
                                                 h.intValue, z.title.UTF8String, z.frame.origin.x - offX,
                                                 offY - NSMaxY(z.frame), z.frame.size.width,
                                                 z.frame.size.height);
                                         }
                                     else if (op == "seamless")
                                         [self toggleSeamless:nil];
                                     else if (op == "size") {
                                         int a = 0, b = 0;
                                         s >> a >> b;
                                         [wins[@0] setContentSize:NSMakeSize(a, b)];
                                     } else if (op == "quit")
                                         postInput({InQuit, 0, 0, 0, 0, msNow()});
                                     else if (op == "run") {
                                         string f;
                                         s >> f;
                                         runProgram(f);
                                     }
                                 }];
}

@end

int main(int n, char **v) {
    @autoreleasepool {
        setvbuf(stderr, nullptr, _IOLBF, 4096);
        mute = getenv("MUTE");
        hidden = getenv("HIDDEN");
        if (const char *d = getenv("SHOTS")) shots = d;
        if (const char *f = getenv("SCRIPT")) {
            std::ifstream in(f);
            string l;
            while (std::getline(in, l)) script.push_back(l);
            headless = !hidden;
        }
        // one31core [drive] [program]. A test starts no program by itself, the app starts Program Manager.
        string root = n > 1 && v[1][0] != '-' ? v[1] : "drive_c", prog = n > 2 && v[2][0] != '-' ? v[2]
                                                                         : headless || hidden    ? ""
                                                                                              : "PROGMAN.EXE";
        // LIMIT: ends a test that hangs, with code 9.
        if (const char *l = getenv("LIMIT")) {
            int s = atoi(l);
            std::thread([s] {
                sleep(s);
                fprintf(stderr, "time is up at script line %zu\n", at);
                audioEnd();
                fflush(nullptr);
                _exit(9);
            }).detach();
        }
        if (headless || hidden) prepareDrive(root);
        // Headless: no AppKit at all, only the core.
        if (headless) {
            if (const char *z = getenv("SIZE")) sscanf(z, "%dx%d", &scrW, &scrH);
            int r = 0;
            std::thread t([&] {
                r = coreMain(root, prog);
                fflush(nullptr);
                _exit(r);
            });
            t.join();
            return r;
        }
        if (!hidden) shellBegin(n, v, Mode::One);
        NSApplication *a = NSApplication.sharedApplication;
        static W31App *d;
        d = [W31App new];
        d->root = root;
        d->prog = prog;
        a.delegate = d;
        // Prohibited: a test must not appear in the Dock or take the focus.
        [a setActivationPolicy:hidden ? NSApplicationActivationPolicyProhibited
                                      : NSApplicationActivationPolicyRegular];
        [a run];
    }
    return 0;
}
