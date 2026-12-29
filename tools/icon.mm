// icon FILE.png : draws the app's icon, 1024 x 1024: an old monitor with a desktop
#import <Cocoa/Cocoa.h>
static void box(double x, double y, double w, double h, double r, unsigned c) { [[NSColor colorWithSRGBRed:(c >> 16) / 255. green:(c >> 8 & 255) / 255. blue:(c & 255) / 255. alpha:1] setFill]; [[NSBezierPath bezierPathWithRoundedRect:NSMakeRect(x, y, w, h) xRadius:r yRadius:r] fill]; }
int main(int n, char **v) { @autoreleasepool {
    NSBitmapImageRep *b = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:nullptr pixelsWide:1024 pixelsHigh:1024 bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
    NSGraphicsContext.currentContext = [NSGraphicsContext graphicsContextWithBitmapImageRep:b];
    box(100, 100, 824, 824, 185, 0x1f5f6b); box(362, 210, 300, 60, 16, 0x9a9a92); box(452, 250, 120, 70, 0, 0x7d7d76); box(212, 300, 600, 490, 44, 0xd6d3c7); box(262, 370, 500, 372, 18, 0x101418); box(276, 384, 472, 344, 8, 0x2a8c8c);
    box(316, 440, 250, 210, 0, 0x202020); box(322, 446, 238, 198, 0, 0xf4f4f4); box(322, 606, 238, 38, 0, 0x203a8f); box(440, 410, 250, 170, 0, 0x202020); box(446, 416, 238, 158, 0, 0xf4f4f4); box(446, 536, 238, 38, 0, 0x8a8a8a); for (int i = 0; i < 3; i++) box(476 + i * 66, 456, 40, 40, 4, i == 0 ? 0xd9843b : i == 1 ? 0x4c9f58 : 0x7a5bb0); box(730, 326, 36, 14, 4, 0x5fc46d);
    [[b representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:@(v[1]) atomically:YES]; } return n < 2; }
