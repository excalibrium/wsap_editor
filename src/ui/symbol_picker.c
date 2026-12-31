#define _POSIX_C_SOURCE 200809L

#include "ui/symbol_picker.h"
#include "ui/scrollbar.h"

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

wui_tk_text_spec wsap_picker_font(const wsap_ide *ide)
{
    float size = ide->settings.buffer_font_size;
    return symbol_font(ide, size > 0 ? size : WSAP_DEFAULT_BUFFER_FONT_SIZE);
}

static float sample_size(const wsap_ide *ide)
{
    switch (ide->modal_kind) {
    case WSAP_MODAL_UI_FONT: return ide->settings.ui_font_size;
    case WSAP_MODAL_BUFFER_FONT: return ide->settings.buffer_font_size;
    case WSAP_MODAL_TERMINAL_FONT: return ide->settings.terminal_font_size;
    default: return 0;
    }
}

float wsap_picker_row_height(const wsap_ide *ide)
{
    float size = wsap_picker_font(ide).size;
    if (ide->modal_kind == WSAP_MODAL_LANGUAGES || wsap_modal_lists_files(ide->modal_kind))
        return fmaxf(26, ceilf(size * 1.35f) + 6);
    float detail = fmaxf(location_size(size), sample_size(ide));
    return 8 + ceilf(size * 1.55f) + ceilf(detail * 1.6f);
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

/* One shaped run per line keeps spacing and syntax colors stable while the
 * query changes. Adjacent matches share a background, even for UTF-8 names. */
static void draw_matched(const wui_tk_widget *widget, wui_tk_canvas *canvas,
                         wui_tk_text_spec font, wui_tk_rect2f box,
                         wui_tk_color fg, wui_tk_color bg, const char *text, size_t len,
                         size_t start, const uint32_t *matches, size_t count)
{
    for (size_t i = 0; i < count && matches[i] < len;) {
        size_t first = matches[i++], end = first + 1;
        if (first < start) continue;
        while (first > start && (text[first] & 0xc0) == 0x80) first--;
        while (end < len && (text[end] & 0xc0) == 0x80) end++;
        while (i < count && matches[i] <= end && matches[i] < len) {
            end = matches[i++] + 1;
            while (end < len && (text[end] & 0xc0) == 0x80) end++;
        }
        float x0 = width(widget, font, text + start, first - start);
        float x1 = width(widget, font, text + start, end - start);
        wui_tk_canvas_rect(canvas, (wui_tk_rect2f){box.x + x0, box.y, x1 - x0, box.height}, bg);
    }
    draw(canvas, font, fg, box.x, box.y, box.height, wui_tk_str_from(text + start, len - start));
}

/* Elide the start of long paths, keeping the filename and line number visible.
 * If the query matches a parent directory, keep that match in view instead. */
static size_t path_start(const wui_tk_widget *widget, wui_tk_canvas *canvas,
                         wui_tk_text_spec font, wui_tk_color color, wui_tk_rect2f *box,
                         const char *path, size_t n, const uint32_t *matches, size_t count)
{
    float avail = box->width;
    if (width(widget, font, path, n) <= avail) return 0;
    float dots = width(widget, font, "…", strlen("…"));
    avail -= dots;
    size_t low = 0, high = n;
    while (low < high) {
        size_t mid = low + (high - low) / 2;
        size_t start = mid;
        while (start < n && (path[start] & 0xc0) == 0x80) start++;
        if (width(widget, font, path + start, n - start) <= avail) high = mid;
        else low = mid + 1;
    }
    while (low < n && (path[low] & 0xc0) == 0x80) low++;
    if (count && matches[0] < low) {
        low = matches[0];
        while (low && (path[low] & 0xc0) == 0x80) low--;
    }
    if (low) {
        draw(canvas, font, color, box->x, box->y, box->height, WUI_TK_LIT("…"));
        box->x += dots;
    }
    return low;
}

static wui_tk_color muted_color(const wsap_theme *th, float opacity)
{
    return wui_tk_color_opacity(wui_tk_color_lerp(th->fg_muted, th->fg, 0.38f), opacity);
}

static wui_tk_color match_color(const wsap_theme *th, float opacity)
{
    return wui_tk_color_opacity(wui_tk_color_lerp(th->tok[WSAP_TOK_KEYWORD], th->fg, 0.32f), 0.34f * opacity);
}

void wsap_picker_file_text(const wsap_ide *ide, const wui_tk_widget *widget,
                           wui_tk_canvas *canvas, wui_tk_rect2f box, const char *label,
                           const char *path, size_t name, const uint32_t *matches, size_t count)
{
    const wsap_theme *th = ide->theme ? ide->theme : wsap_theme_at(0);
    float opacity = wui_tk_css_effective_opacity(&widget->style);
    wui_tk_color match = match_color(th, opacity);
    wui_tk_text_spec font = wsap_picker_font(ide);
    size_t label_len = strlen(label), in_folder = 0, in_name = 0;
    uint32_t shifted[64];
    while (in_folder < count && matches[in_folder] < name) in_folder++;
    for (size_t i = in_folder; i < count && in_name < 64; ++i)
        shifted[in_name++] = matches[i] - (uint32_t)name;
    wui_tk_rect2f row = {box.x, box.y + 2, box.width, box.height - 4};
    draw_matched(widget, canvas, font, row, wui_tk_color_opacity(th->fg, opacity), match,
                 label, label_len, 0, shifted, in_name);

    float used = width(widget, font, label, label_len) + 10;
    row.x += used;
    row.width -= used;
    if (!name || row.width < 40) return;
    font.size = location_size(font.size);
    wui_tk_color muted = muted_color(th, opacity);
    size_t start = path_start(widget, canvas, font, muted, &row, path, name, matches, in_folder);
    draw_matched(widget, canvas, font, row, muted, match, path, name, start, matches, in_folder);
}

void wsap_picker_row_text(const wsap_ide *ide, const wui_tk_widget *widget,
                          wui_tk_canvas *canvas, wui_tk_rect2f box,
                          const wsap_picker_entry *e, bool detail_match,
                          const uint32_t *matches, size_t count)
{
    const wsap_theme *th = ide->theme ? ide->theme : wsap_theme_at(0);
    float opacity = wui_tk_css_effective_opacity(&widget->style);
    wui_tk_color fg = wui_tk_color_opacity(th->fg, opacity);
    wui_tk_color muted = muted_color(th, opacity), match = match_color(th, opacity);
    wui_tk_text_spec font = wsap_picker_font(ide);
    bool project = ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS;
    bool symbol = project || ide->modal_kind == WSAP_MODAL_OUTLINE;
    bool compact = ide->modal_kind == WSAP_MODAL_LANGUAGES;
    bool has_detail = e->detail && *e->detail && (project || strcmp(e->label, e->detail));
    float sample = sample_size(ide);
    if (sample && e->index == 0) {
        wui_tk_canvas_rounded_rect(canvas, (wui_tk_rect2f){box.x, box.y + box.height / 2 - 3, 6, 6},
                                   3, wui_tk_color_opacity(th->accent, opacity));
        box.x += 12;
        box.width -= 12;
    }
    wui_tk_rect2f title = box;
    if (!compact && (sample || has_detail)) {
        title.y += 4;
        title.height = ceilf(font.size * 1.55f);
    }
    if (project) {
        const char *prefix = declaration(e);
        draw(canvas, font, wui_tk_color_opacity(th->tok[WSAP_TOK_KEYWORD], opacity),
             title.x, title.y, title.height, wui_tk_str_from(prefix, strlen(prefix)));
        title.x += width(widget, font, prefix, strlen(prefix));
    }
    size_t name_count = detail_match ? 0 : count;
    size_t name_start = ide->modal_kind == WSAP_MODAL_REFERENCES
        ? path_start(widget, canvas, font, fg, &title, e->label, strlen(e->label),
                     matches, name_count) : 0;
    draw_matched(widget, canvas, font, title,
                 symbol ? wui_tk_color_opacity(symbol_color(th, e->symbol_kind), opacity) : fg,
                 match, e->label, strlen(e->label), name_start, matches, name_count);

    wui_tk_rect2f detail = box;
    if (compact) {
        detail.x += width(widget, font, e->label, strlen(e->label)) + 12;
    } else {
        detail.y = title.y + title.height;
        detail.height -= title.height + 8;
    }
    if (sample) {
        /* Resolve only visible samples, keeping family names readable even for icon fonts. */
        font.family = e->payload;
        font.size = sample;
        bool ui = ide->modal_kind == WSAP_MODAL_UI_FONT;
        if (ui) font.role = WUI_TK_FONT_REGULAR;
        draw(canvas, font, fg, detail.x, detail.y, detail.height,
             ui ? WUI_TK_LIT("The quick brown fox  012345") : WUI_TK_LIT("0O  1Il  {} []  =>  fn(x)"));
        return;
    }
    if (!has_detail) return;
    font.size = location_size(font.size);
    if (!detail_match) count = 0;
    char suffix[16] = "";
    if (project) {
        snprintf(suffix, sizeof(suffix), ":%u", e->line);
        detail.width -= width(widget, font, suffix, strlen(suffix));
    }
    wui_tk_color color = project ? fg : muted;
    size_t start = 0;
    size_t len = strlen(e->detail);
    if (project || ide->modal_kind == WSAP_MODAL_TAB_SWITCHER || ide->modal_kind == WSAP_MODAL_RECENT_PROJECTS)
        start = path_start(widget, canvas, font, color, &detail, e->detail, len, matches, count);
    draw_matched(widget, canvas, font, detail, color, match, e->detail, len, start, matches, count);
    if (project) {
        detail.x += width(widget, font, e->detail + start, strlen(e->detail + start));
        draw(canvas, font, wui_tk_color_scale_alpha(fg, 0.46f), detail.x, detail.y, detail.height,
             wui_tk_str_from(suffix, strlen(suffix)));
    }
}

/* Copy just the context we render. No references to tabs or search results
 * survive a refresh, and painting never opens files or parses documents. */
enum { PREVIEW_LINES = 64, PREVIEW_LINE_BYTES = 512 };

typedef struct symbol_preview {
    wui_tk_widget widget;
    wsap_ide *ide;
    struct editor_document *disk;
    struct wsap_syntax *syntax;
    bool has_result;
    /* Source of the lines below, which stay while the same place is shown. */
    char *path;
    const struct editor_text *text;
    uint64_t revision;
    uint32_t line, tab_size;
    uint32_t first, count, target;
    uint32_t offsets[PREVIEW_LINES + 1];
    char source[PREVIEW_LINES * (PREVIEW_LINE_BYTES + 1) + 1];
    float scroll;
    wsap_scrollbar scrollbar;
} symbol_preview;

static const struct editor_text *preview_text(symbol_preview *p, const char *path, uint64_t *revision)
{
    const wsap_editor_view *ev = *path ? NULL : wsap_ide_active_editor(p->ide);
    const struct editor_document *doc = *path ? wsap_ide_find_open_document(p->ide, path)
                                              : ev ? ev->doc : NULL;
    if (doc) {
        *revision = editor_document_revision(doc);
        return editor_document_text(doc);
    }
    if (!*path) return NULL;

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

void wsap_symbol_preview_update(wui_tk_widget *widget, const wsap_picker_entry *entry)
{
    if (!widget) return;
    symbol_preview *p = WUI_TK_CONTAINER_OF(widget, symbol_preview, widget);
    const wsap_ide *ide = p->ide;
    uint32_t line = entry && entry->line ? entry->line : 1;
    unsigned tab = ide->settings.tab_size ? ide->settings.tab_size : 4;
    uint64_t revision = 0;
    const struct editor_text *text = entry && entry->payload
        ? preview_text(p, entry->payload, &revision) : NULL;
    if (text && p->count && p->text == text && p->revision == revision && p->line == line &&
        p->tab_size == tab && p->path && !strcmp(p->path, entry->payload)) return;
    free(p->path);
    p->path = text ? strdup(entry->payload) : NULL;
    p->text = text;
    p->revision = revision;
    p->line = line;
    p->tab_size = tab;
    wsap_scrollbar_reset(&p->scrollbar, widget);
    p->count = 0;
    p->scroll = 0;
    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    p->has_result = entry != NULL;
    if (!text) return;
    /* A typed line number can lie past the end of the file. */
    uint32_t lines = editor_text_line_count(text);
    if (line > lines && wsap_modal_lists_files(ide->modal_kind)) line = lines;
    if (!line || line > lines) return;
    p->target = line - 1;
    p->first = p->target > PREVIEW_LINES / 2 ? p->target - PREVIEW_LINES / 2 : 0;
    uint32_t used = 0;
    while (p->count < PREVIEW_LINES) {
        struct editor_line li;
        if (!editor_text_line(text, p->first + p->count, &li)) break;
        char buf[PREVIEW_LINE_BYTES + 1];
        size_t n = li.length < sizeof(buf) ? (size_t)li.length : sizeof(buf);
        n = (size_t)editor_text_copy(text, li.start, n, buf);
        if (memchr(buf, 0, n)) {
            p->count = 0;
            return;
        }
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
    enum wsap_lang lang = entry->symbol_lang;
    if (wsap_modal_lists_files(ide->modal_kind) || ide->modal_kind == WSAP_MODAL_REFERENCES)
        lang = wsap_lang_detect(entry->payload, p->source);
    if (!p->syntax) p->syntax = wsap_syntax_create(lang);
    if (p->syntax) {
        wsap_syntax_set_lang(p->syntax, lang);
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

static void preview_layout(wui_tk_widget *widget, wui_tk_rect2f bounds)
{
    symbol_preview *p = WUI_TK_CONTAINER_OF(widget, symbol_preview, widget);
    float offset = preview_offset(p, bounds.height, p->scroll);
    if (bounds.height > 0) p->scroll = offset - preview_offset(p, bounds.height, 0);
    wsap_scrollbar_layout_vertical(&p->scrollbar, widget, bounds,
                                   p->count * preview_line_height(p), offset);
}

static bool preview_event(wui_tk_widget *widget, const wui_tk_custom_event *event)
{
    symbol_preview *p = WUI_TK_CONTAINER_OF(widget, symbol_preview, widget);
    if (!event->raw) return false;
    float h = wui_tk_custom_bounds(widget).height;
    double offset = preview_offset(p, h, p->scroll);
    if (wsap_scrollbar_event(&p->scrollbar, widget, event->raw, &offset)) {
        p->scroll = (float)(offset - preview_offset(p, h, 0));
        return true;
    }
    if (event->raw->kind != WUI_TK_EVENT_POINTER ||
        event->raw->data.pointer.kind != WUI_TK_POINTER_SCROLL) return false;
    float step = preview_line_height(p) * (event->raw->data.pointer.notches ? 3 : 1);
    float dy = wui_tk_scroll_delta(event, wui_tk_vec2f_splat(step)).y;
    p->scroll = preview_offset(p, h, p->scroll + dy) - preview_offset(p, h, 0);
    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    return true;
}

static void preview_paint(const wui_tk_widget *widget, wui_tk_canvas *canvas)
{
    symbol_preview *p = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget, symbol_preview, widget);
    const wsap_theme *th = p->ide->theme ? p->ide->theme : wsap_theme_at(0);
    wui_tk_text_spec font = symbol_font(p->ide, location_size(p->ide->settings.buffer_font_size));
    float h = preview_line_height(p);
    float opacity = wui_tk_css_effective_opacity(&widget->style);
    wui_tk_rect2f box = canvas->bounds;
    if (!wui_tk_canvas_push_clip(canvas, box)) return;
    wui_tk_canvas_rect(canvas, box, wui_tk_color_opacity(th->bg, opacity));
    if (!p->count && p->has_result) {
        draw(canvas, font, wui_tk_color_opacity(th->fg_muted, opacity),
             10, 8, h, WUI_TK_LIT("Preview unavailable"));
    }
    char number[16];
    snprintf(number, sizeof(number), "%u", p->first + p->count);
    float gutter = 10 + width(widget, font, number, strlen(number));
    float offset = preview_offset(p, box.height, p->scroll);
    float y = -roundf(offset);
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
            if (t == n || tokens[t].start >= len) break;
            end = tokens[t].len > len - tokens[t].start ? len : tokens[t].start + tokens[t].len;
            if (end <= pos) continue;
            size_t kind = tokens[t].kind < sizeof(th->tok) / sizeof(th->tok[0])
                ? tokens[t].kind : WSAP_TOK_DEFAULT;
            draw(canvas, font, wui_tk_color_opacity(th->tok[kind], opacity),
                 x, y, h, wui_tk_str_from(line + pos, end - pos));
            x += width(widget, font, line + pos, end - pos);
            pos = end;
        }
    }
    wsap_scrollbar_vertical(&p->scrollbar, canvas, th, box, p->count * h, offset);
    wui_tk_canvas_pop_clip(canvas);
}

static void preview_destroy(wui_tk_widget *widget)
{
    symbol_preview *p = WUI_TK_CONTAINER_OF(widget, symbol_preview, widget);
    editor_document_destroy(p->disk);
    wsap_syntax_destroy(p->syntax);
    free(p->path);
}

static const wui_tk_widget_ops PREVIEW_OPS = {
    .name = "wsap_symbol_preview",
    .layout = preview_layout,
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
