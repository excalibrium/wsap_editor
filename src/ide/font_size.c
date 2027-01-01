#include "ide/font_size.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

bool wsap_font_size_parse(const char *text, int maximum, wsap_font_unit *unit, float *px)
{
    if (!text || !unit || !px) return false;
    while (isspace((unsigned char)*text)) ++text;
    if (!isdigit((unsigned char)*text)) return false;
    double value = 0;
    while (isdigit((unsigned char)*text)) {
        value = value * 10 + (*text++ - '0');
        if (value > maximum) return false;
    }
    if (*text == '.' || *text == ',') {
        ++text;
        double place = 0.1;
        while (isdigit((unsigned char)*text)) {
            value += (*text++ - '0') * place;
            place *= 0.1;
        }
    }
    while (isspace((unsigned char)*text)) ++text;
    wsap_font_unit parsed = *unit;
    if (tolower((unsigned char)text[0]) == 'p') {
        switch (tolower((unsigned char)text[1])) {
        case 'x': parsed = WSAP_FONT_PX; break;
        case 't': parsed = WSAP_FONT_PT; break;
        default: return false;
        }
        text += 2;
    }
    while (isspace((unsigned char)*text)) ++text;
    double logical = wsap_font_to_px(value, parsed);
    if (*text || logical < WSAP_MIN_FONT_SIZE || logical > maximum) return false;
    *px = (float)logical;
    *unit = parsed;
    return true;
}

void wsap_font_size_format(char *text, size_t capacity, float px, wsap_font_unit unit, bool suffix)
{
    if (!text || !capacity) return;
    snprintf(text, capacity, "%.7g%s%s", wsap_font_from_px(px, unit), suffix ? " " : "",
             suffix ? wsap_font_unit_name(unit) : "");
    char *separator = strchr(text, ',');
    if (separator) *separator = '.';
}
