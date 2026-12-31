#ifndef WSAP_UI_ICON_RASTER_H
#define WSAP_UI_ICON_RASTER_H

#include <stddef.h>
#include <stdint.h>
#include <wui_tk/color.h>

/* Writes a locale-independent paint accepted by both SVG renderers. */
size_t wsap_svg_format_color(char out[32], wui_tk_color color);

/* Fits the SVG into a square of 1 to 4096 device pixels per side, preserving
 * its aspect ratio. Returns centered, top-down premultiplied 0xAARRGGBB pixels
 * or NULL on failure. The caller releases the buffer with free(). */
uint32_t *wsap_icon_rasterize_svg(const uint8_t *svg, size_t len, uint32_t size_px);

#if defined(__APPLE__) && !defined(WSAP_HAS_RSVG)
#include <stdbool.h>
struct wsap_image;

/* Decodes an SVG at its intrinsic dimensions into the viewer's straight RGBA. */
bool wsap_appkit_svg_preview(const uint8_t *svg, size_t len, struct wsap_image *out);
#endif

#endif
