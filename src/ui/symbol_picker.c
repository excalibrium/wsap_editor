#include "ui/symbol_picker.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wui_tk/widget_text.h>

#include "editor/document.h"
#include "editor/file.h"
#include "editor/syntax.h"
#include "editor/text.h"
#include "ide/symbol_index.h"

static wui_tk_text_spec symbol_font(const wsap_ide *ide, float size)
{
    const char *family = ide->settings.buffer_font_family;
    return (wui_tk_text_spec){
        .family = family && *family ? family : "monospace",
        .role = WUI_TK_FONT_MONO, .weight = 400, .size = size,
    };
}

static float location_size(float size)
{
    return fmaxf(9, roundf(size * 0.85f));
}

float wsap_symbol_row_height(const wsap_ide *ide)
{
    float size = ide->settings.buffer_font_size;
    return 8 + ceilf(size * 1.55f) + ceilf(location_size(size) * 1.6f);
}

static const char *declaration(const wsap_picker_entry *e)
{
    switch (e->symbol_kind) {
    case WSAP_SYM_FUNCTION:
    case WSAP_SYM_METHOD:
        switch (e->symbol_lang) {
        case WSAP_LANG_PYTHON: return "def ";
        case WSAP_LANG_RUST:
        case WSAP_LANG_ZIG: return "fn ";
        case WSAP_LANG_GO: return "func ";
        case WSAP_LANG_JS:
        case WSAP_LANG_TS: return e->symbol_kind == WSAP_SYM_METHOD ? "" : "function ";
        case WSAP_LANG_LUA: return "function ";
        default: return "";
        }
    case WSAP_SYM_CLASS: return "class ";
    case WSAP_SYM_STRUCT: return "struct ";
    case WSAP_SYM_ENUM: return "enum ";
    case WSAP_SYM_INTERFACE: return e->symbol_lang == WSAP_LANG_RUST ? "trait " : "interface ";
    case WSAP_SYM_TYPE: return e->symbol_lang == WSAP_LANG_C ? "typedef " : "type ";
    case WSAP_SYM_MODULE: return e->symbol_lang == WSAP_LANG_RUST ? "mod " : "namespace ";
    default: return "";
    }
}

static wui_tk_color symbol_color(const wsap_theme *th, uint8_t kind)
{
    switch (kind) {
    case WSAP_SYM_CLASS: case WSAP_SYM_TYPE: case WSAP_SYM_STRUCT:
    case WSAP_SYM_ENUM: case WSAP_SYM_INTERFACE: case WSAP_SYM_MODULE:
        return th->tok[WSAP_TOK_TYPE];
    case WSAP_SYM_FUNCTION: case WSAP_SYM_METHOD: return th->tok[WSAP_TOK_FUNCTION];
    case WSAP_SYM_CONSTANT: return th->tok[WSAP_TOK_CONSTANT];
    default: return th->fg;
    }
}

static float width(const wui_tk_widget *w, wui_tk_text_spec font, const char *s, size_t n)
{
    return n ? wui_tk_widget_measure_text(w, font, wui_tk_str_from(s, n)).x : 0;
}

static void draw(wui_tk_canvas *canvas, wui_tk_text_spec font, wui_tk_color color,
                 float x, float y, float h, wui_tk_str text)
{
    if (!text.len || x >= canvas->bounds.width) return;
    wui_tk_canvas_text(canvas, (wui_tk_rect2f){x, y, canvas->bounds.width - x, h},
                       text, color, font);
}

/* Keep the filename and line visible when the full path does not fit. */
static void draw_location(const wui_tk_widget *w, wui_tk_canvas *canvas,
                          const wsap_picker_entry *e, wui_tk_text_spec font,
                          wui_tk_rect2f box, wui_tk_color color)
{
    char suffix[16];
    snprintf(suffix, sizeof(suffix), ":%u", e->line);
    float avail = box.width - width(w, font, suffix, strlen(suffix));
    const char *path = e->detail;
    size_t n = strlen(path);
    float x = box.x;
    if (width(w, font, path, n) > avail) {
        float dots = width(w, font, "…", strlen("…"));
        draw(canvas, font, color, x, box.y, box.height, WUI_TK_LIT("…"));
        x += dots;
        size_t low = 0, high = n;
        while (low < high) {
            size_t mid = low + (high - low) / 2;
            size_t start = mid;
            while (start < n && (path[start] & 0xc0) == 0x80) start++;
            if (width(w, font, path + start, n - start) <= avail - dots) high = mid;
            else low = mid + 1;
        }
        while (low < n && (path[low] & 0xc0) == 0x80) low++;
        path += low;
        n -= low;
    }
    draw(canvas, font, color, x, box.y, box.height, wui_tk_str_from(path, n));
    x += width(w, font, path, n);
    draw(canvas, font, wui_tk_color_scale_alpha(color, 0.46f), x, box.y, box.height,
         wui_tk_str_from(suffix, strlen(suffix)));
}

void wsap_symbol_row_paint(const wsap_ide *ide, const wui_tk_widget *widget,
                           wui_tk_canvas *canvas, wui_tk_rect2f row, size_t index,
                           bool hovered, const uint32_t *matches, size_t count)
{
    const wsap_theme *th = ide->theme ? ide->theme : wsap_theme_at(0);
    const wsap_picker_entry *e = &ide->picker_items[index];
    float opacity = wui_tk_css_effective_opacity(&widget->style);
    bool selected = index == ide->picker_selected;
    if (selected || hovered) {
        wui_tk_canvas_rounded_rect(canvas, row, 4.0f,
            wui_tk_color_opacity(selected ? th->active : th->hover, opacity));
    }
    row.x += 6;
    row.width -= 12;
    if (row.width <= 0 || !wui_tk_canvas_push_clip(canvas, row)) return;
    float fs = ide->settings.buffer_font_size;
    wui_tk_text_spec font = symbol_font(ide, fs);
    float h = ceilf(fs * 1.55f);
    float y = row.y + 4;
    const char *prefix = declaration(e);
    draw(canvas, font, wui_tk_color_opacity(th->tok[WSAP_TOK_KEYWORD], opacity),
         row.x, y, h, wui_tk_str_from(prefix, strlen(prefix)));
    float x = row.x + width(widget, font, prefix, strlen(prefix));

    /* Draw highlights behind a single shaped name so spacing and syntax colors
     * stay stable as the query changes. */
    const char *name = e->label;
    size_t len = strlen(name);
    for (size_t i = 0; i < count && matches[i] < len;) {
        size_t first = matches[i++], end = first + 1;
        while (first && (name[first] & 0xc0) == 0x80) first--;
        while (end < len && (name[end] & 0xc0) == 0x80) end++;
        while (i < count && matches[i] <= end && matches[i] < len) {
            end = matches[i++] + 1;
            while (end < len && (name[end] & 0xc0) == 0x80) end++;
        }
        float x0 = width(widget, font, name, first);
        float x1 = width(widget, font, name, end);
        wui_tk_color bg = wui_tk_color_lerp(th->tok[WSAP_TOK_KEYWORD], th->fg, 0.32f);
        wui_tk_canvas_rect(canvas, (wui_tk_rect2f){x + x0, y, x1 - x0, h},
                           wui_tk_color_opacity(bg, 0.34f * opacity));
    }
    draw(canvas, font, wui_tk_color_opacity(symbol_color(th, e->symbol_kind), opacity),
         x, y, h, wui_tk_str_from(name, len));
    font.size = location_size(fs);
    draw_location(widget, canvas, e, font,
                  (wui_tk_rect2f){row.x, y + h, row.width, row.height - h - 8},
                  wui_tk_color_opacity(th->fg, opacity));
    wui_tk_canvas_pop_clip(canvas);
}

/* Copy just the context we render. No references to tabs or search results
 * survive a refresh, and painting never opens files or parses documents. */
enum { PREVIEW_LINES = 64, PREVIEW_LINE_BYTES = 512 };

typedef struct symbol_preview {
    wui_tk_widget widget;
    wsap_ide *ide;
    struct editor_document *disk;
    struct wsap_syntax *syntax;
    uint32_t first, count, target;
    uint32_t offsets[PREVIEW_LINES + 1];
    char source[PREVIEW_LINES * (PREVIEW_LINE_BYTES + 1) + 1];
    float scroll;
} symbol_preview;

static const struct editor_text *preview_text(symbol_preview *p, const char *path)
{
    const wsap_pane *pane = p->ide->active_pane;
    wsap_editor_view *ev = wsap_ide_active_editor(p->ide);
    if (!*path) return ev ? editor_document_text(ev->doc) : NULL;
    for (size_t i = 0; pane && i < pane->tab_count; i++) {
        wsap_tab *tab = pane->tabs[i];
        if (tab->editor && tab->path && !strcmp(tab->path, path))
            return editor_document_text(tab->editor->doc);
    }

    if (!p->disk) p->disk = editor_document_create();
    if (!p->disk) return NULL;
    const char *current = editor_document_path(p->disk);
    if (!current || strcmp(current, path)) {
        struct editor_file_state state;
        if (!editor_file_state_get(path, &state) || !state.present ||
            state.size > WSAP_SYM_MAX_SCAN_BYTES || !editor_document_open(p->disk, path))
            return NULL;
    }
    return editor_document_text(p->disk);
}

void wsap_symbol_preview_update(wui_tk_widget *widget)
{
    if (!widget) return;
    symbol_preview *p = WUI_TK_CONTAINER_OF(widget, symbol_preview, widget);
    const wsap_ide *ide = p->ide;
    p->count = 0;
    p->scroll = 0;
    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    if (ide->picker_selected >= ide->picker_count) return;
    const wsap_picker_entry *e = &ide->picker_items[ide->picker_selected];
    const struct editor_text *text = preview_text(p, e->payload);
    if (!text || !e->line || e->line > editor_text_line_count(text)) return;
    p->target = e->line - 1;
    p->first = p->target > PREVIEW_LINES / 2 ? p->target - PREVIEW_LINES / 2 : 0;
    uint32_t used = 0;
    unsigned tab = ide->settings.tab_size ? ide->settings.tab_size : 4;
    while (p->count < PREVIEW_LINES) {
        struct editor_line li;
        if (!editor_text_line(text, p->first + p->count, &li)) break;
        char buf[PREVIEW_LINE_BYTES + 1];
        size_t n = li.length < sizeof(buf) ? (size_t)li.length : sizeof(buf);
        n = (size_t)editor_text_copy(text, li.start, n, buf);
        uint32_t start = used;
        size_t i = 0;
        while (i < n && used - start < PREVIEW_LINE_BYTES) {
            if (buf[i] == '\t') {
                do {
                    p->source[used++] = ' ';
                } while ((used - start) % tab && used - start < PREVIEW_LINE_BYTES);
            } else {
                p->source[used++] = buf[i];
            }
            i++;
        }
        /* The extra input byte identifies a split UTF-8 sequence. */
        while (i < n && i && (buf[i] & 0xc0) == 0x80) {
            i--;
            used--;
        }
        p->source[used++] = '\n';
        p->offsets[++p->count] = used;
    }
    p->source[used] = 0;
    if (!p->syntax) p->syntax = wsap_syntax_create(e->symbol_lang);
    if (p->syntax) {
        wsap_syntax_set_lang(p->syntax, e->symbol_lang);
        wsap_syntax_parse(p->syntax, p->source, used);
    }
}

static float preview_line_height(const symbol_preview *p)
{
    return ceilf(location_size(p->ide->settings.buffer_font_size) * 1.6f);
}

static float preview_offset(const symbol_preview *p, float height, float delta)
{
    float h = preview_line_height(p);
    float max = fmaxf(0, p->count * h - height);
    float center = ((float)(p->target - p->first) + 0.5f) * h - height / 2;
    return wui_tk_clamp_f(wui_tk_clamp_f(center, 0, max) + delta, 0, max);
}

static bool preview_event(wui_tk_widget *widget, const wui_tk_custom_event *event)
{
    symbol_preview *p = WUI_TK_CONTAINER_OF(widget, symbol_preview, widget);
    if (!event->raw || event->raw->kind != WUI_TK_EVENT_POINTER ||
        event->raw->data.pointer.kind != WUI_TK_POINTER_SCROLL) return false;
    float h = wui_tk_custom_bounds(widget).height;
    float step = preview_line_height(p) * (event->raw->data.pointer.notches ? 3 : 1);
    float dy = wui_tk_scroll_delta(event, wui_tk_vec2f_splat(step)).y;
    p->scroll = preview_offset(p, h, p->scroll + dy) - preview_offset(p, h, 0);
    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    return true;
}

static void preview_paint(const wui_tk_widget *widget, wui_tk_canvas *canvas)
{
    const symbol_preview *p = WUI_TK_CONTAINER_OF(widget, const symbol_preview, widget);
    const wsap_theme *th = p->ide->theme ? p->ide->theme : wsap_theme_at(0);
    wui_tk_text_spec font = symbol_font(p->ide, location_size(p->ide->settings.buffer_font_size));
    float h = preview_line_height(p);
    float opacity = wui_tk_css_effective_opacity(&widget->style);
    wui_tk_rect2f box = canvas->bounds;
    if (!wui_tk_canvas_push_clip(canvas, box)) return;
    wui_tk_canvas_rect(canvas, box, wui_tk_color_opacity(th->bg, opacity));
    if (!p->count && p->ide->picker_count) {
        draw(canvas, font, wui_tk_color_opacity(th->fg_muted, opacity),
             10, 8, h, WUI_TK_LIT("Preview unavailable"));
    }
    char number[16];
    snprintf(number, sizeof(number), "%u", p->first + p->count);
    float gutter = 10 + width(widget, font, number, strlen(number));
    float y = -roundf(preview_offset(p, box.height, p->scroll));
    for (uint32_t i = 0; i < p->count && y < box.height; i++, y += h) {
        if (y + h <= 0) continue;
        bool target = p->first + i == p->target;
        if (target) {
            wui_tk_canvas_rect(canvas, (wui_tk_rect2f){0, y, box.width, h},
                               wui_tk_color_opacity(th->line_active, opacity));
            wui_tk_canvas_rect(canvas, (wui_tk_rect2f){0, y, 2, h},
                               wui_tk_color_opacity(th->accent, opacity));
        }
        snprintf(number, sizeof(number), "%u", p->first + i + 1);
        draw(canvas, font, wui_tk_color_opacity(target ? th->gutter_active_fg : th->gutter_fg, opacity),
             gutter - width(widget, font, number, strlen(number)), y, h,
             wui_tk_str_from(number, strlen(number)));
        uint32_t start = p->offsets[i], len = p->offsets[i + 1] - start - 1;
        const char *line = p->source + start;
        struct wsap_tok tokens[128];
        size_t n = wsap_syntax_tokens_for_line(p->syntax, i, start, len, line, tokens, 128);
        float x = gutter + 12;
        uint32_t pos = 0;
        for (size_t t = 0; t <= n && pos < len && x < box.width; t++) {
            uint32_t end = t < n ? tokens[t].start : len;
            if (end > pos) {
                draw(canvas, font, wui_tk_color_opacity(th->fg, opacity), x, y, h,
                     wui_tk_str_from(line + pos, end - pos));
                x += width(widget, font, line + pos, end - pos);
                pos = end;
            }
            if (t == n) break;
            end = tokens[t].start + tokens[t].len;
            if (end <= pos) continue;
            draw(canvas, font, wui_tk_color_opacity(th->tok[tokens[t].kind], opacity),
                 x, y, h, wui_tk_str_from(line + pos, end - pos));
            x += width(widget, font, line + pos, end - pos);
            pos = end;
        }
    }
    wui_tk_canvas_pop_clip(canvas);
}

static void preview_destroy(wui_tk_widget *widget)
{
    symbol_preview *p = WUI_TK_CONTAINER_OF(widget, symbol_preview, widget);
    editor_document_destroy(p->disk);
    wsap_syntax_destroy(p->syntax);
}

static const wui_tk_widget_ops PREVIEW_OPS = {
    .name = "wsap_symbol_preview",
    .paint = preview_paint,
    .event = preview_event,
    .destroy = preview_destroy,
};

wui_tk_widget *wsap_symbol_preview_new(wui_tk_widget *parent, wsap_ide *ide)
{
    symbol_preview *p = calloc(1, sizeof(*p));
    if (!p) return NULL;
    p->ide = ide;
    wui_tk_widget_init(&p->widget, &PREVIEW_OPS, p);
    p->widget.impl.owns_storage = true;
    wui_tk_widget_set_class(&p->widget, "ide-pane-col");
    wui_tk_widget_set_hidden(&p->widget, true);
    if (!wui_tk_widget_add_child(parent, &p->widget)) {
        wui_tk_widget_destroy(&p->widget);
        return NULL;
    }
    return &p->widget;
}
