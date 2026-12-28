#import <AppKit/AppKit.h>

#include <math.h>
#include <stdlib.h>

#include "ui/icon_raster.h"

uint32_t *wsap_icon_rasterize_svg(const uint8_t *svg, size_t len, uint32_t size_px)
{
    if (!svg || !len || !size_px || size_px > 4096u) return NULL;

    @autoreleasepool {
        NSData *data = [NSData dataWithBytes:svg length:len];
        Class svg_class = [NSImageRep imageRepClassForType:@"public.svg-image"];
        if (!svg_class || [NSImageRep imageRepClassForData:data] != svg_class) return NULL;

        NSImage *image = [[[NSImage alloc] initWithData:data] autorelease];
        NSImageRep *rep = image.representations.firstObject;
        if (!rep) return NULL;
        NSSize size = rep.size;
        if (!isfinite(size.width) || !isfinite(size.height) ||
            size.width <= 0 || size.height <= 0) return NULL;

        CGFloat longest = MAX(size.width, size.height);
        CGFloat w = (size.width / longest) * size_px;
        CGFloat h = (size.height / longest) * size_px;
        NSRect rect = NSMakeRect((size_px - w) / 2, (size_px - h) / 2, w, h);

        uint32_t *pixels = calloc((size_t)size_px * size_px, sizeof(*pixels));
        if (!pixels) return NULL;
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        if (!space) {
            free(pixels);
            return NULL;
        }
        CGContextRef bitmap = CGBitmapContextCreate(
            pixels, size_px, size_px, 8, size_px * sizeof(*pixels), space,
            kCGBitmapByteOrder32Host | kCGImageAlphaPremultipliedFirst);
        CGColorSpaceRelease(space);
        NSGraphicsContext *context = bitmap
            ? [NSGraphicsContext graphicsContextWithCGContext:bitmap flipped:NO] : nil;

        /* Draw the vector representation at the requested physical resolution,
         * independent of the backing scale of the current window. */
        BOOL drawn = NO;
        if (context) {
            [NSGraphicsContext saveGraphicsState];
            [NSGraphicsContext setCurrentContext:context];
            drawn = [rep drawInRect:rect];
            [NSGraphicsContext restoreGraphicsState];
        }
        if (bitmap) CGContextRelease(bitmap);
        if (!drawn) {
            free(pixels);
            return NULL;
        }
        return pixels;
    }
}
