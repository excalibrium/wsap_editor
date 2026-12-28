#ifndef WSAP_UI_ICON_RASTER_H
#define WSAP_UI_ICON_RASTER_H

#include <stddef.h>
#include <stdint.h>

/* Fits the SVG into a square of 1 to 4096 device pixels per side, preserving
 * its aspect ratio. Returns centered, top-down premultiplied 0xAARRGGBB pixels
 * or NULL on failure. The caller releases the buffer with free(). */
uint32_t *wsap_icon_rasterize_svg(const uint8_t *svg, size_t len, uint32_t size_px);

#endif
