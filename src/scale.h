// Draws the screen of Windows at any size: every dot gets the same size, and only a seam of one Mac pixel between dots is blended.
#pragma once
#import <CoreGraphics/CoreGraphics.h>
#import <Metal/Metal.h>
#import <IOSurface/IOSurface.h>
@interface Scaler : NSObject
@property(readonly) id<MTLDevice> device;
@property(readonly) id<MTLCommandQueue> queue;
- (id<MTLTexture>)textureOf:(IOSurfaceRef)s;
- (void)draw:(id<MTLTexture>)picture
          to:(id<MTLTexture>)target
    commands:(id<MTLCommandBuffer>)c; // in the middle, with black around it
- (CGImageRef)copyImage:(id<MTLTexture>)picture width:(int)w height:(int)h; // for tests
@end

struct Fit {
    int x, y, w, h;
};

Fit fitIn(int sw, int sh, int w, int h); // the largest picture with the same proportions, in whole Mac pixels
