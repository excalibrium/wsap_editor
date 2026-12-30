#ifndef WSAP_IDE_SVG_H
#define WSAP_IDE_SVG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Renders SVG into a caller-owned buffer released with free(). Zero dimensions
 * request intrinsic size. Icons use premultiplied ARGB and previews use RGBA. */
uint8_t *wsap_svg_render(const uint8_t *data, size_t len, uint32_t *width,
                         uint32_t *height, uint32_t limit, bool icon);

#ifdef __cplusplus
}
#endif
#endif
