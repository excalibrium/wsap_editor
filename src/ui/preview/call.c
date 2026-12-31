#define _POSIX_C_SOURCE 200809L

#include "ui/preview/call.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wui_tk/unicode.h>

#include "editor/document.h"
#include "editor/file.h"
#include "editor/text.h"
#include "ide/symbol_index.h"

struct wsap_call_preview {
    wui_tk_widget *row; /* only the UI thread accesses the row */
    uint64_t due;
    uint32_t line;
    atomic_uint refs;
    bool started;
    char snippet[1280];
    char path[];
};

static void preview_release(struct wsap_call_preview *p)
{
    if (atomic_fetch_sub(&p->refs, 1u) == 1u) free(p);
}

void wsap_call_preview_cancel(wsap_ide *ide, wui_tk_widget *row)
{
    if (!ide) return;
    struct wsap_call_preview *p = ide->call_preview;
    if (!p || (row && p->row != row)) return;
    ide->call_preview = NULL;
    preview_release(p);
}

void wsap_call_preview_start(wsap_ide *ide, wui_tk_widget *row,
                             const char *path, uint32_t line_0)
{
    if (!ide) return;
    wsap_call_preview_cancel(ide, NULL);
    if (!row || !path || !*path) return;
    size_t len = strlen(path) + 1;
    struct wsap_call_preview *p = calloc(1, sizeof(*p) + len);
    if (!p) return;
    p->row = row;
    p->line = line_0;
    memcpy(p->path, path, len);
    atomic_init(&p->refs, 1u);
    ide->call_preview = p;
}

static void preview_lines(struct wsap_call_preview *p, const struct editor_text *text)
{
    uint32_t lines = editor_text_line_count(text);
    if (p->line >= lines) return;
    size_t used = 0;
    uint32_t first = p->line ? p->line - 1u : 0u;
    uint32_t last = p->line < lines - 1u ? p->line + 1u : p->line;
    for (uint32_t i = first; i <= last; ++i) {
        struct editor_line line;
        if (!editor_text_line(text, i, &line)) break;
        char buf[384];
        size_t len = (size_t)editor_text_copy(text, line.start,
                        line.length < sizeof(buf) ? line.length : sizeof(buf), buf);
        if (!len && i != p->line) continue;
        size_t n = 0;
        wui_tk_str s = { buf, len };
        for (int col = 0; n < len && col < 80; ++col) {
            size_t end = wui_tk_utf8_next_grapheme(s, n);
            if (end <= n || end > len || (end == len && len < line.length)) break;
            if ((unsigned char)buf[n] < 32) buf[n] = ' ';
            n = end;
        }
        int written = snprintf(p->snippet + used, sizeof(p->snippet) - used,
            "\n%s %u   %.*s%s", i == p->line ? "›" : " ", i + 1, (int)n, buf,
            n < line.length ? "…" : "");
        if (written < 0 || (size_t)written >= sizeof(p->snippet) - used) break;
        used += (size_t)written;
    }
}

static void *preview_worker(void *data)
{
    struct wsap_call_preview *p = data;
    struct editor_file_state state;
    if (editor_file_state_get(p->path, &state) && state.size <= WSAP_SYM_MAX_SCAN_BYTES &&
        atomic_load(&p->refs) > 1u) {
        struct editor_document *doc = editor_document_create();
        if (doc && editor_document_open(doc, p->path))
            preview_lines(p, editor_document_text(doc));
        editor_document_destroy(doc);
    }
    preview_release(p);
    return NULL;
}

bool wsap_call_preview_poll(wsap_ide *ide, uint64_t now_ms)
{
    if (!ide) return false;
    struct wsap_call_preview *p = ide->call_preview;
    if (!p) return false;
    /* Debounce pointer travel over a long list before doing any file I/O. */
    if (!p->due) p->due = now_ms + 90;
    if (now_ms < p->due || atomic_load(&p->refs) > 1u) return false;
    const struct editor_document *doc = p->started ? NULL : wsap_ide_find_open_document(ide, p->path);
    if (doc) {
        preview_lines(p, editor_document_text(doc));
    } else if (!p->started) {
        pthread_t thread;
        p->started = true;
        atomic_fetch_add(&p->refs, 1u);
        if (!pthread_create(&thread, NULL, preview_worker, p)) {
            pthread_detach(thread);
            return false;
        }
        preview_release(p);
    }
    const char *title = wui_tk_widget_tooltip(p->row);
    bool updated = title && p->snippet[0];
    if (updated) {
        size_t n = strlen(title) + strlen(p->snippet) + 1;
        char *tip = malloc(n);
        if (tip) {
            snprintf(tip, n, "%s%s", title, p->snippet);
            wui_tk_widget_set_tooltip(p->row, tip);
            free(tip);
        }
    }
    wsap_call_preview_cancel(ide, NULL);
    return updated;
}
