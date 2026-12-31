#import <AppKit/AppKit.h>

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wui_tk/css.h>

#include "ide/viewers.h"
#include "ui/icons/raster.h"

/* Match a paint attribute or a CSS declaration directly before the value.
 * Fragment IDs in href, url(#...) and selectors must stay untouched. */
static bool svg_paint_value(const uint8_t *svg, size_t pos)
{
    while (pos && isspace(svg[pos - 1])) --pos;
    if (!pos) return false;
    if (svg[pos - 1] == '"' || svg[pos - 1] == '\'') {
        --pos;
        while (pos && isspace(svg[pos - 1])) --pos;
        if (!pos || svg[pos - 1] != '=') return false;
    } else if (svg[pos - 1] != ':') {
        return false;
    }
    --pos;
    while (pos && isspace(svg[pos - 1])) --pos;
    size_t end = pos;
    while (pos && (isalpha(svg[pos - 1]) || svg[pos - 1] == '-')) --pos;
    static const char *const names[] = {
        "fill", "stroke", "color", "stop-color", "flood-color", "lighting-color"
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i)
        if (end - pos == strlen(names[i]) &&
            !strncasecmp((const char *)svg + pos, names[i], end - pos)) return true;
    return false;
}

/* AppKit ignores the alpha in an rgba() gradient stop. Fold it into the
 * stop's own opacity, preserving any existing multiplier and quote style. */
static NSData *appkit_gradient_data(NSData *data)
{
    if (!memmem(data.bytes, data.length, "stop-color", 10) ||
        !memmem(data.bytes, data.length, "rgba(", 5)) return data;
    NSMutableString *xml = [[[NSMutableString alloc] initWithData:data
        encoding:NSUTF8StringEncoding] autorelease];
    if (!xml) return data;
    NSRegularExpression *stops = [NSRegularExpression regularExpressionWithPattern:
        @"<stop\\b[^<>]*?\\bstop-color\\s*(=\\s*['\"]|:)\\s*(rgba\\([^<>)]{1,64}\\))[^<>]*>"
        options:0 error:NULL];
    NSRegularExpression *opacity = [NSRegularExpression regularExpressionWithPattern:
        @"\\bstop-opacity\\s*(?:=\\s*['\"]|:)\\s*([0-9.]+%?)" options:0 error:NULL];
    NSArray *matches = [stops matchesInString:xml options:0 range:NSMakeRange(0, xml.length)];
    for (NSTextCheckingResult *stop in matches.reverseObjectEnumerator) {
        NSRange value = [stop rangeAtIndex:2];
        NSString *paint = [xml substringWithRange:value];
        wui_tk_color color;
        const char *css = paint.UTF8String;
        if (!css || !wui_tk_css_parse_color(wui_tk_str_from(css, strlen(css)), &color)) continue;
        /* CSS treats integer alpha 1 as opaque. The toolkit also accepts
         * byte-valued integers, so only convert zero or decimal fractions. */
        if (color.a == 255 || (color.a && !strchr(css, '.'))) continue;
        NSString *rgb = [NSString stringWithFormat:@"#%02x%02x%02x", color.r, color.g, color.b];
        double a = color.a / 255.0;
        NSTextCheckingResult *existing = [opacity firstMatchInString:xml options:0 range:stop.range];
        if (existing) {
            NSRange number = [existing rangeAtIndex:1];
            NSString *factor = [xml substringWithRange:number];
            a *= fmin(1, factor.doubleValue / ([factor hasSuffix:@"%"] ? 100 : 1));
            NSString *product = [NSString stringWithFormat:@"%.6f", a];
            /* Replace the later range first so the earlier one stays valid. */
            if (number.location > value.location) [xml replaceCharactersInRange:number withString:product];
            [xml replaceCharactersInRange:value withString:rgb];
            if (number.location < value.location) [xml replaceCharactersInRange:number withString:product];
        } else {
            unichar sep = [xml characterAtIndex:NSMaxRange([stop rangeAtIndex:1]) - 1];
            NSString *replacement = sep == ':'
                ? [NSString stringWithFormat:@"%@;stop-opacity:%.6f", rgb, a]
                : [NSString stringWithFormat:@"%@%C stop-opacity=%C%.6f", rgb, sep, sep, a];
            [xml replaceCharactersInRange:value withString:replacement];
        }
    }
    return [xml dataUsingEncoding:NSUTF8StringEncoding];
}

/* AppKit needs rgba() for #RGBA and #RRGGBBAA. Copy spans only if needed. */
static NSData *appkit_svg_data(const uint8_t *svg, size_t len)
{
    NSMutableData *result = nil;
    size_t start = 0;
    for (size_t i = 0; i < len; ++i) {
        if (svg[i] != '#') continue;
        size_t end = i + 1;
        while (end < len && isxdigit(svg[end])) ++end;
        if ((end - i != 5 && end - i != 9) || !svg_paint_value(svg, i)) continue;
        wui_tk_color color;
        if (!wui_tk_css_parse_color(wui_tk_str_from((const char *)svg + i, end - i), &color))
            continue;
        if (!result) result = [NSMutableData dataWithCapacity:len];
        [result appendBytes:svg + start length:i - start];
        char css[32];
        size_t n = wsap_svg_format_color(css, color);
        [result appendBytes:css length:n];
        start = end;
        i = end - 1;
    }
    if (!result) return appkit_gradient_data([NSData dataWithBytes:svg length:len]);
    [result appendBytes:svg + start length:len - start];
    return appkit_gradient_data(result);
}

/* Icons use a square target. Previews retain the SVG's intrinsic aspect and
 * dimensions. Both render from bytes without providing a base URL. */
static uint32_t *rasterize_svg(const uint8_t *svg, size_t len, uint32_t size_px,
                               struct wsap_image *preview)
{
    if (!svg || !len || (!size_px && !preview) || size_px > 4096u) return NULL;

    @autoreleasepool {
        NSData *data = appkit_svg_data(svg, len);
        Class svg_class = [NSImageRep imageRepClassForType:@"public.svg-image"];
        if (!svg_class || [NSImageRep imageRepClassForData:data] != svg_class) return NULL;

        NSImage *image = [[[NSImage alloc] initWithData:data] autorelease];
        NSImageRep *rep = image.representations.firstObject;
        if (!rep) return NULL;
        NSSize size = rep.size;
        if (!isfinite(size.width) || !isfinite(size.height) ||
            size.width <= 0 || size.height <= 0) return NULL;

        uint32_t width = size_px, height = size_px;
        NSRect rect;
        if (preview) {
            if (size.width > 4096 || size.height > 4096) return NULL;
            width = (uint32_t)ceil(size.width);
            height = (uint32_t)ceil(size.height);
            rect = NSMakeRect(0, 0, width, height);
        } else {
            CGFloat longest = MAX(size.width, size.height);
            CGFloat w = (size.width / longest) * size_px;
            CGFloat h = (size.height / longest) * size_px;
            rect = NSMakeRect((size_px - w) / 2, (size_px - h) / 2, w, h);
        }

        uint32_t *pixels = calloc((size_t)width * height, sizeof(*pixels));
        if (!pixels) return NULL;
        CGColorSpaceRef space = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        if (!space) {
            free(pixels);
            return NULL;
        }
        CGContextRef bitmap = CGBitmapContextCreate(
            pixels, width, height, 8, width * sizeof(*pixels), space,
            preview ? kCGBitmapByteOrder32Big | kCGImageAlphaPremultipliedLast
                    : kCGBitmapByteOrder32Host | kCGImageAlphaPremultipliedFirst);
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
        if (preview) {
            uint8_t *rgba = (uint8_t *)pixels;
            for (size_t i = 0; i < (size_t)width * height * 4; i += 4) {
                unsigned a = rgba[i + 3];
                if (a == 0 || a == 255) continue;
                for (size_t c = 0; c < 3; c++) {
                    unsigned v = (rgba[i + c] * 255u + a / 2u) / a;
                    rgba[i + c] = (uint8_t)(v > 255u ? 255u : v);
                }
            }
            *preview = (struct wsap_image){ .width = width, .height = height, .rgba = rgba };
        }
        return pixels;
    }
}

uint32_t *wsap_icon_rasterize_svg(const uint8_t *svg, size_t len, uint32_t size_px)
{
    return rasterize_svg(svg, len, size_px, NULL);
}

bool wsap_appkit_svg_preview(const uint8_t *svg, size_t len, struct wsap_image *out)
{
    return out && rasterize_svg(svg, len, 0, out) != NULL;
}
