#include "editor/position.h"
#include "editor/utf8.h"

#include <stdlib.h>

/* Each invalid byte consumes one unit so the scan always advances. */
static uint32_t decode_column(const char *bytes, size_t length, size_t *width)
{
    uint32_t code;
    *width = editor_utf8_decode(bytes, length, &code);
    if (*width) return code;
    *width = 1;
    return 0xFFFD;
}

static uint32_t code_point_units(uint32_t code_point, enum editor_column column)
{
    if (column == EDITOR_COLUMN_UTF16 && code_point > 0xFFFF)
        return 2;
    return 1;
}

uint64_t editor_column_units(const char *bytes, uint64_t length,
                             enum editor_column column)
{
    uint64_t index = 0;
    uint64_t units = 0;
    if (!bytes || length == 0)
        return 0;
    if (column == EDITOR_COLUMN_UTF8)
        return length;
    while (index < length) {
        uint64_t rem = length - index;
        size_t chunk = rem > SIZE_MAX ? SIZE_MAX : (size_t)rem;
        if ((unsigned char)bytes[index] < 128) {
            size_t n = editor_ascii_prefix(bytes + index, chunk);
            index += n;
            units += n;
            if (index == length) break;
            rem = length - index;
            chunk = rem > SIZE_MAX ? SIZE_MAX : (size_t)rem;
        }
        size_t width;
        uint32_t code_point = decode_column(bytes + index, chunk, &width);
        units += code_point_units(code_point, column);
        index += width;
    }
    return units;
}

bool editor_text_position(const struct editor_text *text, uint64_t offset,
                          enum editor_column column,
                          struct editor_position *position)
{
    if (!text || !position)
        return false;
    if (column != EDITOR_COLUMN_UTF8 && column != EDITOR_COLUMN_UTF16 &&
        column != EDITOR_COLUMN_UTF32)
        return false;
    uint32_t line;
    uint64_t byte_column;
    if (!editor_text_locate(text, offset, &line, &byte_column))
        return false;
    if (byte_column > UINT32_MAX)
        return false;
    if (column == EDITOR_COLUMN_UTF8) {
        position->line = line;
        position->character = (uint32_t)byte_column;
        return true;
    }
    struct editor_line span;
    if (!editor_text_line(text, line, &span))
        return false;
    if (byte_column > span.length)
        return false;
    if (byte_column < span.length) {
        uint8_t next = 0;
        editor_text_copy(text, span.start + byte_column, 1, (char *)&next);
        if ((next & 0xC0) == 0x80)
            return false;
    }
    char local[256], *heap;
    const char *bytes = editor_text_read(text, span.start, byte_column,
                                         local, sizeof(local), &heap);
    if (!bytes)
        return false;
    uint64_t units = editor_column_units(bytes, byte_column, column);
    free(heap);
    if (units > UINT32_MAX)
        return false;
    position->line = line;
    position->character = (uint32_t)units;
    return true;
}

bool editor_text_offset_at(const struct editor_text *text,
                           struct editor_position position,
                           enum editor_column column, uint64_t *offset)
{
    if (!text || !offset)
        return false;
    if (column != EDITOR_COLUMN_UTF8 && column != EDITOR_COLUMN_UTF16 &&
        column != EDITOR_COLUMN_UTF32)
        return false;
    struct editor_line line;
    if (!editor_text_line(text, position.line, &line))
        return false;
    if (column == EDITOR_COLUMN_UTF8) {
        if (position.character > line.length)
            return false;
        *offset = line.start + position.character;
        return true;
    }
    if (position.character > line.length)
        return false;
    /* A UTF-8 code point occupies at most four bytes and contributes at
     * least one unit. No later bytes can affect this position. */
    uint64_t need = (uint64_t)position.character * 4;
    if (need > line.length)
        need = line.length;
    char local[256], *heap;
    const char *bytes = editor_text_read(text, line.start, need, local, sizeof(local), &heap);
    if (!bytes)
        return false;
    uint64_t index = 0;
    uint32_t remaining = position.character;
    while (remaining && index < need) {
        if ((unsigned char)bytes[index] < 128) {
            size_t limit = remaining < need - index ? remaining : (size_t)(need - index);
            size_t n = editor_ascii_prefix(bytes + index, limit);
            index += n;
            remaining -= (uint32_t)n;
            if (!remaining || index == need) break;
        }
        size_t width;
        uint32_t code_point = decode_column(bytes + index, (size_t)(need - index), &width);
        uint32_t count = code_point_units(code_point, column);
        if (count > remaining)
            break;
        remaining -= count;
        index += width;
    }
    free(heap);
    if (remaining)
        return false;
    *offset = line.start + index;
    return true;
}
