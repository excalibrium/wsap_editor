#ifndef WSAP_IDE_FONT_SIZE_H
#define WSAP_IDE_FONT_SIZE_H

#include <stdbool.h>
#include <stddef.h>

/* Smallest supported font size in logical pixels for every font role. */
#define WSAP_MIN_FONT_SIZE 8
/* Largest supported UI font size in logical pixels. */
#define WSAP_MAX_UI_FONT_SIZE 36
/* Largest supported buffer or terminal font size in logical pixels. */
#define WSAP_MAX_TEXT_FONT_SIZE 48

/* Editing and display unit. Settings and layout retain unscaled logical pixels. */
typedef enum wsap_font_unit {
    WSAP_FONT_PX = 0,
    WSAP_FONT_PT,
} wsap_font_unit;

/* Returns the static suffix for a font size. */
static inline const char *wsap_font_unit_name(wsap_font_unit unit)
{
    return unit == WSAP_FONT_PT ? "pt" : "px";
}

/* Converts logical pixels to the requested unit at 96 logical pixels per inch. */
static inline double wsap_font_from_px(double px, wsap_font_unit unit)
{
    return unit == WSAP_FONT_PT ? px * (72.0 / 96.0) : px;
}

/* Converts a size or zoom delta to logical pixels before display scaling. */
static inline double wsap_font_to_px(double value, wsap_font_unit unit)
{
    return unit == WSAP_FONT_PT ? value * (96.0 / 72.0) : value;
}

/* Parsed size. The logical pixel size is zero for invalid input. An explicit
 * suffix on a decimal sets the unit and the byte length of the number even
 * when the value is out of range. Without a suffix, number_length is zero. */
typedef struct wsap_font_size {
    float px;
    wsap_font_unit unit;
    size_t number_length;
} wsap_font_size;

/* Parses a decimal size with an optional px or pt suffix. A bare number
 * uses unit. A null string or malformed input leaves the unit unchanged. */
wsap_font_size wsap_font_size_parse(const char *text, int maximum, wsap_font_unit unit);

/* Writes a decimal value in unit, appending the unit if suffix is true.
 * A 32-byte buffer suffices for every supported size. */
void wsap_font_size_format(char *text, size_t capacity, float px, wsap_font_unit unit, bool suffix);

#endif
