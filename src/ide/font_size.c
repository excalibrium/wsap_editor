#include "ide/font_size.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

wsap_font_size wsap_font_size_parse(const char *text, int maximum, wsap_font_unit unit)
{
    wsap_font_size result = { .unit = unit };
    if (!text) return result;
    const char *start = text;
    while (isspace((unsigned char)*text)) ++text;
    if (!isdigit((unsigned char)*text)) return result;
    double value = 0;
    while (isdigit((unsigned char)*text)) {
        if (value <= maximum) value = value * 10 + (*text - '0');
        ++text;
    }
    if (*text == '.' || *text == ',') {
        ++text;
        double place = 0.1;
        while (isdigit((unsigned char)*text)) {
            value += (*text++ - '0') * place;
            place *= 0.1;
        }
    }
    size_t length = (size_t)(text - start);
    while (isspace((unsigned char)*text)) ++text;
    if (*text) {
        if (tolower((unsigned char)text[0]) != 'p') return result;
        switch (tolower((unsigned char)text[1])) {
        case 'x': unit = WSAP_FONT_PX; break;
        case 't': unit = WSAP_FONT_PT; break;
        default: return result;
        }
        text += 2;
        while (isspace((unsigned char)*text)) ++text;
        if (*text) return result;
        result.unit = unit;
        result.number_length = length;
    }
    double logical = wsap_font_to_px(value, unit);
    if (logical >= WSAP_MIN_FONT_SIZE && logical <= maximum) result.px = (float)logical;
    return result;
}

void wsap_font_size_format(char *text, size_t capacity, float px, wsap_font_unit unit, bool suffix)
{
    if (!text || !capacity) return;
    snprintf(text, capacity, "%.7g%s%s", wsap_font_from_px(px, unit), suffix ? " " : "",
             suffix ? wsap_font_unit_name(unit) : "");
    char *separator = strchr(text, ',');
    if (separator) *separator = '.';
}
