// scaletest in.ppm WIDTH HEIGHT out.png : a picture of the screen scaled as the window does it. Without a file: checks that all dots get the same size.
#import <Cocoa/Cocoa.h>
#import "../src/scale.h"
#include <array>
#include <cmath>
#include <vector>
typedef unsigned char u8;
static id<MTLTexture> tex(Scaler *s, const std::vector<unsigned> &px, int w, int h) { MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm width:w height:h mipmapped:NO]; id<MTLTexture> t = [s.device newTextureWithDescriptor:d]; [t replaceRegion:MTLRegionMake2D(0, 0, w, h) mipmapLevel:0 withBytes:px.data() bytesPerRow:w * 4]; return t; }
int main(int n, char **v) { @autoreleasepool { Scaler *s = [Scaler new]; if (!s) return 1;
    if (n > 4) { FILE *f = fopen(v[1], "rb"); int w, h; if (!f || fscanf(f, "P6 %d %d 255", &w, &h) != 2) return 1; fgetc(f); std::vector<unsigned> p(w * h); for (unsigned &x : p) { int r = fgetc(f), g = fgetc(f), b = fgetc(f); x = r << 16 | g << 8 | b | 0xff000000; }
        CGImageRef i = [s copyImage:tex(s, p, w, h) width:atoi(v[2]) height:atoi(v[3])]; [[[[NSBitmapImageRep alloc] initWithCGImage:i] representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:@(v[4]) atomically:YES]; return 0; }
    int bad = 0; for (auto [w, h, W, H] : {std::array{1024, 768, 1024, 768}, {1024, 768, 2048, 1536}, {1024, 768, 1920, 1440}, {1024, 768, 5120, 1440}, {640, 480, 1512, 982}, {800, 600, 1100, 825}, {5120, 1440, 5120, 1440}}) {
        std::vector<unsigned> p(w * h); for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) p[y * w + x] = (x + y) & 1 ? 0xffffffff : 0xff000000; // a chessboard of single dots
        CGImageRef i = [s copyImage:tex(s, p, w, h) width:W height:H]; NSBitmapImageRep *b = [[NSBitmapImageRep alloc] initWithCGImage:i]; Fit f = fitIn(w, h, W, H); const u8 *q = b.bitmapData + (f.y + 0) * b.bytesPerRow; int step = (int)b.bitsPerPixel / 8, g = b.bitmapFormat & NSBitmapFormatAlphaFirst ? 1 : 0; double k = (double)f.w / w, worst = 0; long same = 0;
        for (int x = 2; x < w - 2; x++) { double sum = 0; int a = (int)floor((x - .5) * k), z = (int)ceil((x + 1.5) * k); for (int m = a; m < z; m++) { double c = q[(f.x + m) * step + g] / 255.; if (!(x & 1)) c = 1 - c; double lo = fmax(m, (x - .5) * k), hi = fmin(m + 1, (x + 1.5) * k); sum += c * (hi - lo); } worst = fmax(worst, fabs(sum - k)); } // the light of one dot and half of its neighbours
        if (k == 1) for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) same += (b.bitmapData[(f.y + y) * b.bytesPerRow + (f.x + x) * step + g] > 127) == ((x + y) & 1); bool ok = worst < .2 && (k != 1 || same == (long)w * h); bad += !ok;
        printf("%dx%d in %dx%d: %.3f times, picture %dx%d, dot size off by at most %.2f Mac pixels%s %s\n", w, h, W, H, k, f.w, f.h, worst, k == 1 ? ", every dot unchanged" : "", ok ? "good" : "BAD"); CGImageRelease(i); }
    return bad; } }
