#include "ui/docking/docking.h"
#include "ui/panels.h"

#include <limits.h>
#include <math.h>
#include <wui_tk/custom.h>
#include <yasl/yasl.h>

#ifdef __APPLE__
void wsap_macos_tool_window(yasl_surface *surface, bool place, int x, int y);
void wsap_macos_raise_window(yasl_surface *surface);
void wsap_macos_order_tool(yasl_surface *surface, yasl_surface *workspace, bool behind_modal);
bool wsap_macos_drag_window(yasl_surface *surface, double x, double y);
void wsap_macos_finish_drag(yasl_surface *surface);
#endif

wui_tk_yasl_window *wsap_widget_window(const wsap_ide *ide, const wui_tk_widget *widget)
{
    wui_tk_surface *surface = wui_tk_widget_surface(widget);
    if (!surface || surface == wui_tk_yasl_ui_surface(ide->window)) return ide->window;
    for (int i = 0; i < WSAP_PANEL_COUNT; i++) {
        wui_tk_yasl_window *w = ide->floating[i].window;
        if (w && wui_tk_yasl_ui_surface(w) == surface) return w;
    }
    return ide->window;
}

/* Convert through logical desktop coordinates so each window can have a
 * different scale. Never treat an unknown floating origin as the editor. */
static bool translate(wui_tk_yasl_window *from, wui_tk_yasl_window *to,
                      wui_tk_vec2i pos, wui_tk_vec2i *out)
{
    if (!from || !to) return false;
    wui_tk_yasl_logical_point local = wui_tk_yasl_window_logical(from, pos);
    int left, top;
    double x, y;
    if (yasl_surface_client_to_screen(wui_tk_yasl_window_surface(from), local.x, local.y,
                                      &x, &y) ||
        yasl_surface_get_position(wui_tk_yasl_window_surface(to), &left, &top)) return false;
    double scale = wui_tk_yasl_window_scale(to);
    if (!isfinite(x) || !isfinite(y) || !isfinite(scale) || scale <= 0.0) return false;
    double tx = (x - left) * scale;
    double ty = (y - top) * scale;
    if (!isfinite(tx) || !isfinite(ty) ||
        tx < (double)INT_MIN || tx > (double)INT_MAX ||
        ty < (double)INT_MIN || ty > (double)INT_MAX) return false;
    *out = (wui_tk_vec2i){ (int)lround(tx), (int)lround(ty) };
    return true;
}

wui_tk_vec2i wsap_dock_main_point(const wsap_ide *ide, const wui_tk_widget *source,
                                   wui_tk_vec2i pos)
{
    wui_tk_yasl_window *from = wsap_widget_window(ide, source);
    if (from != ide->window && !translate(from, ide->window, pos, &pos)) {
        /* On compositors with no global coordinates, dragging to an unknown
         * position leaves a tool floating. The pin still restores its group. */
        pos.x -= 100000;
    }
    return pos;
}

bool wsap_dock_local_point(const wsap_ide *ide, int dock, wui_tk_vec2i pos, wui_tk_vec2i *local)
{
    *local = pos;
    if (!wsap_is_float(dock)) return true;
    return translate(ide->window, ide->floating[dock - WSAP_DOCK_COUNT].window, pos, local);
}

void wsap_dock_raise(wsap_ide *ide, int dock)
{
#ifdef __APPLE__
    wui_tk_yasl_window *w = wsap_is_float(dock) ? ide->floating[dock - WSAP_DOCK_COUNT].window
                                               : ide->window;
    if (w) wsap_macos_raise_window(wui_tk_yasl_window_surface(w));
#else
    (void)ide;
    (void)dock;
#endif
}

static void release_float(wui_tk_yasl_window *window)
{
    wsap_ide *ide = wui_tk_yasl_ui_content(window);
    if (!ide) return;
    if (ide->release_window) ide->release_window(ide, window);
    for (int i = 0; i < WSAP_PANEL_COUNT; i++) {
        wsap_floating_dock *f = &ide->floating[i];
        if (f->window != window) continue;
        wsap_dock_anim_destroy(f->anim_host);
        f->anim_host = NULL;
        f->window = NULL;
        /* On shutdown the IDE tears down live terminal children before their
         * parents. On a regular close the tools have already moved away. */
        if (!ide->dock_panel_count[WSAP_DOCK_COUNT + i]) {
            wui_tk_widget_destroy(f->root);
            *f = (wsap_floating_dock){0};
        }
        break;
    }
}

static bool mount_float(wsap_ide *ide, int slot, wsap_dock_panel_id panel, bool at_pointer)
{
    wsap_floating_dock *f = &ide->floating[slot - WSAP_DOCK_COUNT];
    if (f->root || f->window) return false;
    const char *title = wsap_dock_panel_title(panel);
    f->root = wui_tk_column_new(NULL);
    if (!f->root) return false;
    wui_tk_widget_set_class(f->root, "ide-root");
    wsap_dock_bind_root(ide, f->root);
#ifdef __APPLE__
    wui_tk_widget *caption = wui_tk_row_new(f->root);
    if (!caption) goto fail;
    wui_tk_widget_set_class(caption, "ide-tool-caption");
    wsap_dock_bind_handle(ide, caption, slot);
    f->title = wui_tk_label_new(caption, title);
    wui_tk_widget_set_pointer_transparent(wui_tk_label_widget(f->title), true);
#endif
    f->body = wui_tk_column_new(f->root);
    if (!f->body) goto fail;
    wui_tk_widget_set_class(f->body, "ide-pane-content");
    if (ide->headless) return true;
    if (!ide->host) goto fail;
    wui_tk_yasl_open_spec spec = {
        .title = title, .size = f->size, .windowed = true,
#ifdef __APPLE__
        .titlebar_overlay = true,
#endif
    };
    f->window = ide->open_window ? ide->open_window(ide, &spec)
                                  : wui_tk_yasl_window_open(ide->host, &spec);
    if (!f->window) goto fail;
    if (!wui_tk_yasl_ui_mount(f->window, &(wui_tk_yasl_ui_spec){
        .name = "wsap_editor_tool", .root = f->root, .content = ide,
        .destroy = release_float,
        .ui_font_size = ide->host->config ? ide->host->config->font_size : 0,
    })) {
        wui_tk_yasl_window_close(f->window);
        if (ide->release_window) ide->release_window(ide, f->window);
        goto fail;
    }
    f->inactive = !(yasl_surface_get_info(wui_tk_yasl_window_surface(f->window)).state & YASL_STATE_ACTIVATED);
    f->anim_host = wsap_dock_anim_create(ide, slot);
    if (f->anim_host)
        wui_tk_surface_add_overlay(wui_tk_yasl_ui_surface(f->window), f->anim_host);
    wui_tk_surface_set_default_focus(wui_tk_yasl_ui_surface(f->window), f->root);
    uint32_t clear = wui_tk_color_to_argb32(ide->theme->bg) | 0xff000000u;
    wui_tk_yasl_ui_set_style(f->window, ide->has_css_sheet ? &ide->css_sheet : NULL, NULL, clear);
#ifdef __APPLE__
    wui_tk_yasl_window_set_titlebar_style(f->window, WUI_TK_YASL_TITLEBAR_BUTTONS);
    wsap_macos_tool_window(wui_tk_yasl_window_surface(f->window),
                           f->has_position, f->position.x, f->position.y);
#endif
    if (at_pointer && !f->has_position) {
        wui_tk_yasl_window_place_under_pointer(f->window, (wui_tk_yasl_logical_point){ 100, 14 });
    }
    wui_tk_yasl_window_redraw(f->window);
    return true;
fail:
    wui_tk_widget_destroy(f->root);
    f->root = f->body = NULL;
    f->title = NULL;
    f->window = NULL;
    return false;
}

static void close_empty_float(wsap_floating_dock *f)
{
    if (f->window) {
        wui_tk_yasl_window_close(f->window);
    } else if (f->root) {
        wui_tk_widget_destroy(f->root);
        *f = (wsap_floating_dock){0};
    }
}

static void redock(wsap_ide *ide, int slot, wsap_dock_panel_id panel, bool group)
{
    wsap_floating_dock *f = &ide->floating[slot - WSAP_DOCK_COUNT];
    int dst = f->home >= 0 && f->home < WSAP_DOCK_COUNT ? f->home : WSAP_DOCK_LEFT;
    if (group) panel = ide->dock_active_panel[slot];
    wsap_dock_transfer(ide, panel, group, dst, f->home_index);
    if (ide->headless && !ide->dock_panel_count[slot]) close_empty_float(f);
}

bool wsap_ide_restore_float(wsap_ide *ide, int slot)
{
    if (!ide || !wsap_is_float(slot)) return false;
    wsap_floating_dock *f = &ide->floating[slot - WSAP_DOCK_COUNT];
    if (!ide->dock_panel_count[slot]) {
        close_empty_float(f);
        return false;
    }
    if (f->root && (ide->headless || (f->window && !wui_tk_yasl_window_closed(f->window)))) {
        f->close_requested = false;
        if (f->window) {
            yasl_surface *surface = wui_tk_yasl_window_surface(f->window);
            yasl_surface_request_size(surface, f->size.x, f->size.y);
#ifdef __APPLE__
            wsap_macos_tool_window(surface, f->has_position, f->position.x, f->position.y);
#endif
        }
        return true;
    }
    if (!mount_float(ide, slot, ide->dock_active_panel[slot], false)) {
        redock(ide, slot, ide->dock_active_panel[slot], true);
        return false;
    }
    return true;
}

static bool detach(wsap_ide *ide, int src, wsap_dock_panel_id panel, bool group,
                   const wui_tk_vec2i *pos)
{
    if (wsap_is_float(src) && (group || ide->dock_panel_count[src] == 1u)) {
        wsap_floating_dock *f = &ide->floating[src - WSAP_DOCK_COUNT];
        if (f->window && !f->moving && ide->dnd) {
            wui_tk_vec2f grab = ide->dnd->payload.grab;
            wui_tk_yasl_window_place_under_pointer(f->window,
                                                   (wui_tk_yasl_logical_point){ grab.x, grab.y });
        }
        return true;
    }
    for (int i = 0; i < WSAP_PANEL_COUNT; i++) {
        int slot = i + WSAP_DOCK_COUNT;
        wsap_floating_dock *f = &ide->floating[i];
        if (f->root || ide->dock_panel_count[slot]) continue;
        f->home = wsap_is_float(src) ? ide->floating[src - WSAP_DOCK_COUNT].home : src;
        f->home_index = wsap_is_float(src) ? ide->floating[src - WSAP_DOCK_COUNT].home_index : 0u;
        if (group) panel = ide->dock_active_panel[src];
        else for (size_t j = 0; j < ide->dock_panel_count[src]; j++) {
            if (ide->dock_panels[src][j] == panel) {
                f->home_index += j;
                break;
            }
        }
        wui_tk_widget *body = wsap_dock_body_for(ide, src);
        float scale = body ? wui_tk_widget_scale(body) : 1.0f;
        if (!isfinite(scale) || scale <= 0.0f) scale = 1.0f;
        wui_tk_rect2i bounds = body ? wui_tk_widget_bounds(body) : (wui_tk_rect2i){0};
        f->size = (wui_tk_vec2i){
            (int)fminf(960, fmaxf(340, bounds.width / scale)),
            (int)fminf(760, fmaxf(260, bounds.height / scale)),
        };
#ifdef __APPLE__
        if (ide->window && pos) {
            wui_tk_yasl_logical_point p = wui_tk_yasl_window_logical(ide->window, *pos);
            double x, y;
            if (!yasl_surface_client_to_screen(wui_tk_yasl_window_surface(ide->window),
                                                p.x, p.y, &x, &y)) {
                f->has_position = true;
                f->position = (wui_tk_vec2i){ (int)x - 100, (int)y - 14 };
            }
        }
#endif
        if (!mount_float(ide, slot, panel, pos != NULL)) {
            *f = (wsap_floating_dock){0};
            wsap_ide_show_toast(ide, "Could not open a tool window", NULL);
            return false;
        }
        wsap_dock_transfer(ide, panel, group, slot, 0);
        return true;
    }
    return false;
}

bool wsap_ide_toggle_float(wsap_ide *ide, wsap_dock_panel_id panel, bool whole_group)
{
    int src = wsap_ide_dock_of_panel(ide, panel);
    if (src < 0) return false;
    if (!wsap_is_float(src)) return detach(ide, src, panel, whole_group, NULL);
    redock(ide, src, panel, whole_group);
    return true;
}

void wsap_dock_float_at(wsap_ide *ide, const wsap_dnd_payload *payload, wui_tk_vec2i pos)
{
    int src = wsap_ide_dock_of_panel(ide, payload->dock_panel_id);
    if (src >= 0) detach(ide, src, payload->dock_panel_id, payload->whole_group, &pos);
}

void wsap_ide_close_float(wsap_ide *ide, wui_tk_yasl_window *window)
{
    if (!ide || !window) return;
    for (int i = 0; i < WSAP_PANEL_COUNT; i++) {
        if (ide->floating[i].window == window) ide->floating[i].close_requested = true;
    }
}

void wsap_ide_service_floats(wsap_ide *ide)
{
    if (!ide) return;
    for (int i = 0; i < WSAP_PANEL_COUNT; i++) {
        wsap_floating_dock *f = &ide->floating[i];
        int slot = WSAP_DOCK_COUNT + i;
        if (!f->root) continue;
        if (f->close_requested && ide->dock_panel_count[slot]) {
            f->close_requested = false;
            redock(ide, slot, ide->dock_active_panel[slot], true);
        }
        if (!ide->dock_panel_count[slot]) {
            close_empty_float(f);
            continue;
        }
        if (!f->window) continue;
        yasl_surface *surface = wui_tk_yasl_window_surface(f->window);
        const wsap_dnd_target *target = wsap_dnd_active_target(ide->dnd);
        bool targeted = target && target->kind == WSAP_DND_TARGET_DOCK_HEADER &&
                        target->dst_dock == slot;
        if (targeted != f->targeted) {
            f->targeted = targeted;
            if (f->body && f->body->first_child) {
                wui_tk_widget_set_class(f->body->first_child,
                                        targeted ? "ide-dock-header tool-strip drop-target"
                                                 : "ide-dock-header tool-strip");
            }
            wui_tk_yasl_window_redraw(f->window);
        }
#ifdef __APPLE__
        /* The workspace owns the command palette and confirmation dialogs. */
        bool behind_modal = ide->modal_kind != WSAP_MODAL_NONE;
        if (ide->window && behind_modal != f->behind_modal) {
            wsap_macos_order_tool(surface, wui_tk_yasl_window_surface(ide->window), behind_modal);
            f->behind_modal = behind_modal;
        }
        const wsap_dnd_payload *drag = wsap_dnd_active_payload(ide->dnd);
        if (drag && wsap_dnd_is_active(ide->dnd) && drag->kind == WSAP_DND_DOCK_PANEL &&
            drag->src_dock == slot && (drag->whole_group || ide->dock_panel_count[slot] == 1)) {
            if (wsap_macos_drag_window(surface, drag->grab.x, drag->grab.y)) f->moving = true;
            continue;
        }
        if (f->moving) {
            f->moving = false;
            if (ide->dnd && ide->dnd->phase == WSAP_DND_PHASE_SETTLING_CANCEL)
                wsap_macos_tool_window(surface, f->has_position, f->position.x, f->position.y);
            else wsap_macos_finish_drag(surface);
        }
#endif
        struct yasl_surface_info info = yasl_surface_get_info(surface);
        if (!info.width || !info.height ||
            (info.state & (YASL_STATE_FULLSCREEN | YASL_STATE_MAXIMIZED | YASL_STATE_MINIMIZED)))
            continue;
        wui_tk_vec2i pos = f->position, size = { info.width, info.height };
        bool placed = !yasl_surface_get_position(surface, &pos.x, &pos.y);
        if (!wui_tk_vec2i_eq(f->size, size) ||
            (placed && (!f->has_position || !wui_tk_vec2i_eq(f->position, pos)))) {
            f->size = size;
            if (placed) {
                f->position = pos;
                f->has_position = true;
            }
            wsap_ide_mark_session_dirty(ide);
        }
    }
}
