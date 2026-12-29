// scale.mm: draws the screen of Windows at any size with Metal. What it is for: see scale.h.
//
// One rectangle with the picture as its texture; the work is done by the small shader program below, which is
// compiled at the start.

#import "scale.h"
#import <Foundation/Foundation.h>
#include <algorithm>
#include <cmath>

Fit fitIn(int sw, int sh, int w, int h) {
    double k = std::min((double)w / sw, (double)h / sh);
    int pw = std::clamp((int)lround(sw * k), 1, std::max(w, 1)),
        ph = std::clamp((int)lround(sh * k), 1, std::max(h, 1));
    return {(w - pw) / 2, (h - ph) / 2, pw, ph};
}

// The shader program.
//
// `corner` makes the four corners of the rectangle from the numbers 0 to 3. The viewport puts it in place.
//
// `dots` gives the color of one Mac pixel. In it
//   size    size of the picture in dots
//   p       where the pixel is in the picture, in dots: 12.25 is a quarter into dot 12
//   scale   Mac pixels per dot, and k the same but never below 1
//   f       place inside the dot, from -.5 to .5, 0 is the middle
//   flat    half the width of the part of a dot that shows its own color alone
// Inside the flat part it reads the exact middle of the dot, where the linear filter returns one dot's color.
// Only outside, over the last half Mac pixel at each edge, does the reading point move toward the neighbor,
// so the filter mixes the two. At scale 1 every pixel is one dot, unchanged.
//
// This text goes to the compiler of Metal as it is.
static const char *const code = R"(#include <metal_stdlib>
using namespace metal; struct V { float4 at [[position]]; float2 uv; };
vertex V corner(uint i [[vertex_id]]) { float2 p(i & 1, i >> 1); return {float4(p.x * 2 - 1, 1 - p.y * 2, 0, 1), p}; }
fragment float4 dots(V v [[stage_in]], texture2d<float> t [[texture(0)]], constant float2 &scale [[buffer(0)]]) {
    constexpr sampler s(filter::linear, address::clamp_to_edge); float2 size(t.get_width(), t.get_height()), p = v.uv * size, k = max(scale, 1.0);
    float2 f = fract(p) - .5, flat = .5 - .5 / k; // the part of a dot that shows its own colour alone
    return float4(t.sample(s, (floor(p) + (f - clamp(f, -flat, flat)) * k + .5) / size).rgb, 1); })";
@implementation Scaler {
    id<MTLRenderPipelineState> pipe;
}

- (instancetype)init {
    self = [super init];
    _device = MTLCreateSystemDefaultDevice();
    _queue = [_device newCommandQueue];
    NSError *e;
    id<MTLLibrary> l = [_device newLibraryWithSource:@(code) options:nil error:&e];
    MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new];
    d.vertexFunction = [l newFunctionWithName:@"corner"];
    d.fragmentFunction = [l newFunctionWithName:@"dots"];
    d.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    pipe = l ? [_device newRenderPipelineStateWithDescriptor:d error:&e] : nil;
    if (!pipe) {
        fprintf(stderr, "scaling: %s\n", e.localizedDescription.UTF8String);
        return nil;
    }
    return self;
}

- (MTLTextureDescriptor *)size:(int)w by:(int)h {
    MTLTextureDescriptor *d =
        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                           width:w
                                                          height:h
                                                       mipmapped:NO];
    d.storageMode = MTLStorageModeShared;
    return d;
}

- (id<MTLTexture>)textureOf:(IOSurfaceRef)s {
    return [_device newTextureWithDescriptor:[self size:(int)IOSurfaceGetWidth(s)
                                                     by:(int)IOSurfaceGetHeight(s)]
                                   iosurface:s
                                       plane:0];
}

// The parameters are picture, target and commands; see scale.h.
- (void)draw:(id<MTLTexture>)p to:(id<MTLTexture>)t commands:(id<MTLCommandBuffer>)c {
    MTLRenderPassDescriptor *d = [MTLRenderPassDescriptor new];
    d.colorAttachments[0].texture = t;
    d.colorAttachments[0].loadAction = MTLLoadActionClear;
    d.colorAttachments[0].clearColor = MTLClearColorMake(0, 0, 0, 1);
    d.colorAttachments[0].storeAction = MTLStoreActionStore;
    Fit f = fitIn((int)p.width, (int)p.height, (int)t.width, (int)t.height);
    // Mac pixels per dot, across and down. They differ slightly because the size is rounded to whole pixels.
    float k[2] = {(float)f.w / p.width, (float)f.h / p.height};
    id<MTLRenderCommandEncoder> e = [c renderCommandEncoderWithDescriptor:d];
    [e setRenderPipelineState:pipe];
    [e setViewport:(MTLViewport){(double)f.x, (double)f.y, (double)f.w, (double)f.h, 0, 1}];
    [e setFragmentTexture:p atIndex:0];
    [e setFragmentBytes:k length:sizeof k atIndex:0];
    // Four corners as a strip of two triangles.
    [e drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];
    [e endEncoding];
}

- (CGImageRef)copyImage:(id<MTLTexture>)p width:(int)w height:(int)h {
    MTLTextureDescriptor *d = [self size:w by:h];
    d.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> t = [_device newTextureWithDescriptor:d];
    id<MTLCommandBuffer> c = [_queue commandBuffer];
    [self draw:p to:t commands:c];
    [c commit];
    [c waitUntilCompleted];
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    // Metal's BGRA is a 32 bit number with blue lowest, the format given here.
    CGContextRef x = CGBitmapContextCreate(
        nullptr, w, h, 8, w * 4, cs, kCGImageAlphaNoneSkipFirst | (CGBitmapInfo)kCGBitmapByteOrder32Little);
    [t getBytes:CGBitmapContextGetData(x)
        bytesPerRow:w * 4
         fromRegion:MTLRegionMake2D(0, 0, w, h)
        mipmapLevel:0];
    CGImageRef r = CGBitmapContextCreateImage(x);
    CGContextRelease(x);
    CGColorSpaceRelease(cs);
    return r;
}

@end
