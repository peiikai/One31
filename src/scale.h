// scale.h: draws the screen of Windows at any size, with Metal.
//
// Every dot of the Windows screen gets the same size, also at factors like 1.37, and only the seam of one Mac
// pixel between two dots is blended. So the picture is sharp and even. Used by app.mm; One31 Core draws with
// Core Animation instead. tools/scaletest.mm measures the result.

#pragma once
#import <CoreGraphics/CoreGraphics.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurface.h>

// device, queue: for the caller's own commands and layer. `init` returns nil if Metal cannot be used.
@interface Scaler : NSObject
@property(readonly) id<MTLDevice> device;
@property(readonly) id<MTLCommandQueue> queue;

// A texture that shares its memory with the surface: what is written there is drawn next.
- (id<MTLTexture>)textureOf:(IOSurfaceRef)s;

// Adds the drawing of `picture` to c: as large as possible, in the middle, with black around it.
- (void)draw:(id<MTLTexture>)picture to:(id<MTLTexture>)target commands:(id<MTLCommandBuffer>)c;

// The same into a new image of w x h pixels, for tests. The caller releases it.
- (CGImageRef)copyImage:(id<MTLTexture>)picture width:(int)w height:(int)h;
@end

// A rectangle in Mac pixels, from the top left corner.
struct Fit {
    int x, y, w, h;
};

// Where a picture of sw x sh goes in an area of w x h: the largest one with the same proportions, in the
// middle, in whole Mac pixels.
Fit fitIn(int sw, int sh, int w, int h);
