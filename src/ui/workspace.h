#ifndef WSAP_UI_WORKSPACE_H
#define WSAP_UI_WORKSPACE_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <wui_tk/anim.h>
#include <wui_tk/css.h>
#include <wui_tk/font.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/view.h>
#include <wui_tk/widgets.h>

#include "editor/file.h"
#include "ide/actions.h"
#include "ide/dap.h"
#include "ide/git.h"
#include "ide/icon_pack.h"
#include "ide/keymap.h"
#include "ide/lsp.h"
#include "ide/project.h"
#include "ide/search.h"
#include "ide/settings.h"
#include "ide/symbol_index.h"
#include "ide/tasks.h"
#include "terminal/terminal.h"
#include "ui/editor_view.h"
#include "ui/icons.h"
#include "ui/terminal_view.h"
#include "ui/theme.h"
#include "ui/viewer_widgets.h"

/* Tab content discriminant hosted inside a workspace pane. */
typedef enum wsap_item_kind {
    /* Session files reserve 0 for the former Welcome tab. */
    WSAP_ITEM_EDITOR = 1,
    WSAP_ITEM_TERMINAL,
    WSAP_ITEM_MARKDOWN,
    WSAP_ITEM_IMAGE,
    WSAP_ITEM_SVG,
    WSAP_ITEM_TABLE,
    WSAP_ITEM_NOTEBOOK,
    WSAP_ITEM_DIFF,
    WSAP_ITEM_SETTINGS,
    WSAP_ITEM_KEYMAP,
    WSAP_ITEM_GIT_GRAPH,
    WSAP_ITEM_DIAGNOSTICS,
} wsap_item_kind;

/* Active panel shown in the left sidebar dock. */
typedef enum wsap_left_panel {
    WSAP_LEFT_PROJECT = 0,
    WSAP_LEFT_SEARCH,
    WSAP_LEFT_GIT,
    WSAP_LEFT_OUTLINE,
    WSAP_LEFT_WORKSPACES,
} wsap_left_panel;

/* Active panel shown in the right sidebar dock. */
typedef enum wsap_right_panel {
    WSAP_RIGHT_DIAGNOSTICS = 0,
    WSAP_RIGHT_CALL_HIERARCHY,
} wsap_right_panel;

/* Active panel shown in the bottom dock. */
typedef enum wsap_bottom_panel {
    WSAP_BOTTOM_TERMINAL = 0,
    WSAP_BOTTOM_DEBUG,
    WSAP_BOTTOM_CONSOLE,
    WSAP_BOTTOM_PROBLEMS,
} wsap_bottom_panel;

/* Fixed edge slots precede the slots reserved for floating groups. */
typedef enum wsap_dock_slot {
    WSAP_DOCK_LEFT = 0,
    WSAP_DOCK_RIGHT = 1,
    WSAP_DOCK_BOTTOM = 2,
    WSAP_DOCK_TOP = 3,
    WSAP_DOCK_COUNT = 4,
} wsap_dock_slot;

/* Panel IDs stay stable when tools move between groups. */
typedef enum wsap_dock_panel_id {
    WSAP_PANEL_FILES = 0,
    WSAP_PANEL_SEARCH,
    WSAP_PANEL_GIT,
    WSAP_PANEL_OUTLINE,
    WSAP_PANEL_ROOTS,
    WSAP_PANEL_PROBLEMS,
    WSAP_PANEL_TERMINAL,
    WSAP_PANEL_DEBUG,
    WSAP_PANEL_CONSOLE,
    WSAP_PANEL_DIAGNOSTICS,
    WSAP_PANEL_CALL_HIERARCHY,
    WSAP_PANEL_COUNT,
} wsap_dock_panel_id;

#define WSAP_DOCK_PANEL_MAX WSAP_PANEL_COUNT
/* One potential floating group per tool. Dock IDs stay stable during a drag. */
#define WSAP_DOCK_CAP (WSAP_DOCK_COUNT + WSAP_PANEL_COUNT)

typedef struct wsap_floating_dock {
    int home;
    size_t home_index;
    wui_tk_vec2i size, position; /* Logical desktop units. */
    bool has_position;
    wui_tk_widget *root, *body, *anim_host;
    wui_tk_yasl_window *window;
    bool close_requested;
    bool inactive;
    bool moving, targeted;
    bool behind_modal;
    wui_tk_label *title;
} wsap_floating_dock;

/* Active fuzzy picker/modal mode. */
typedef enum wsap_modal_kind {
    WSAP_MODAL_NONE = 0,
    WSAP_MODAL_COMMAND_PALETTE,
    WSAP_MODAL_FILE_FINDER,
    WSAP_MODAL_PROJECT_SYMBOLS,
    WSAP_MODAL_OUTLINE,
    WSAP_MODAL_TAB_SWITCHER,
    WSAP_MODAL_RECENT_PROJECTS,
    WSAP_MODAL_BRANCHES,
    WSAP_MODAL_STASHES,
    WSAP_MODAL_WORKTREES,
    WSAP_MODAL_THEMES,
    WSAP_MODAL_WEB_THEMES,
    WSAP_MODAL_UI_FONT,
    WSAP_MODAL_BUFFER_FONT,
    WSAP_MODAL_TERMINAL_FONT,
    WSAP_MODAL_LANGUAGES,
    WSAP_MODAL_PYTHON_VENVS,
    WSAP_MODAL_ICON_PACKS,
    WSAP_MODAL_ENCODINGS,
    WSAP_MODAL_PROFILES,
    WSAP_MODAL_TASKS,
    WSAP_MODAL_LSP_COMMANDS,
    WSAP_MODAL_DEBUG_SESSIONS,
    WSAP_MODAL_DEBUG_THREADS,
    WSAP_MODAL_GO_TO_LINE,
    WSAP_MODAL_PROMPT,
    WSAP_MODAL_NEW_PROCESS,
    WSAP_MODAL_KEYSTROKE,
    WSAP_MODAL_DIAGNOSTICS,
    WSAP_MODAL_REFERENCES,
} wsap_modal_kind;

/* Split orientation for internal pane tree nodes. */
typedef enum wsap_split_dir {
    WSAP_SPLIT_NONE = 0,
    WSAP_SPLIT_HORIZONTAL,
    WSAP_SPLIT_VERTICAL,
} wsap_split_dir;

/* Focusable high-level IDE part for context evaluation and navigation. */
typedef enum wsap_focus_part {
    WSAP_FOCUS_EDITOR = 0,
    WSAP_FOCUS_TERMINAL,
    WSAP_FOCUS_PROJECT_PANEL,
    WSAP_FOCUS_SEARCH_PANEL,
    WSAP_FOCUS_GIT_PANEL,
    WSAP_FOCUS_OUTLINE_PANEL,
    WSAP_FOCUS_DEBUG_PANEL,
    WSAP_FOCUS_VARIABLES,
    WSAP_FOCUS_DIAGNOSTICS,
    WSAP_FOCUS_CALL_HIERARCHY,
    WSAP_FOCUS_SETTINGS,
    WSAP_FOCUS_KEYMAP,
    WSAP_FOCUS_MODAL,
    WSAP_FOCUS_BUFFER_SEARCH,
    WSAP_FOCUS_GIT_GRAPH,
    WSAP_FOCUS_MARKDOWN,
    WSAP_FOCUS_IMAGE,
    WSAP_FOCUS_TABLE,
    WSAP_FOCUS_NOTEBOOK,
} wsap_focus_part;

/* History entry used by pane::GoBack and pane::GoForward. */
typedef struct wsap_nav_entry {
    char *path;
    uint32_t line;
    uint32_t col;
} wsap_nav_entry;

/* Closed tab record for pane::ReopenClosedItem. */
typedef struct wsap_closed_tab {
    char *path;
    wsap_item_kind kind;
} wsap_closed_tab;

/* One open tab item inside a workspace pane. */
typedef struct wsap_tab {
    wsap_item_kind kind;
    char *title;
    char *path;
    char *untitled_root; /* Project folder associated with a new buffer until its first save. */
    char commit_hash[41]; /* Full object ID for a commit view. Empty for other tabs. */
    bool pinned;
    wsap_editor_view *editor;
    struct wsap_blame_job *blame_cache;
    struct wsap_term *term;
    wsap_terminal_view *term_view;
    wsap_md_view *md_view;
    wsap_img_view *img_view;
    wsap_table_view *table_view;
    wsap_notebook_view *nb_view;
    wsap_git_graph_view *graph_view;
    wui_tk_widget *custom_root;
    wui_tk_widget *dirty_dot;
    bool shown_dirty;
    bool disk_conflict;
    wsap_lsp_folding_range_info *lsp_folds;
    size_t lsp_fold_count;
    uint64_t lsp_folds_rev;
} wsap_tab;

/* Leaf pane owning an ordered array of tabs and its UI containers. */
typedef struct wsap_pane {
    wsap_tab **tabs;
    size_t tab_count;
    size_t tab_cap;
    size_t active_index;
    bool buffer_search_open;
    bool buffer_replace_open;
    wui_tk_widget *root;
    wui_tk_widget *tabbar;
    float tabbar_scroll_remainder;
    wui_tk_widget *search_bar;
    wui_tk_input *search_input;
    wui_tk_widget *replace_row;
    wui_tk_input *replace_input;
    wui_tk_label *search_count_lbl;
    wui_tk_button *search_replace_toggle_btn;
    wui_tk_button *search_case_btn;
    wui_tk_button *search_word_btn;
    wui_tk_button *search_regex_btn;
    wui_tk_widget *content_host;
} wsap_pane;

/* Binary split tree node holding either a leaf pane or two child subtrees. */
typedef struct wsap_pane_node {
    wsap_split_dir dir;
    float ratio;
    wsap_pane *pane;
    struct wsap_pane_node *first;
    struct wsap_pane_node *second;
    struct wsap_pane_node *parent;
} wsap_pane_node;

/* One entry in a fuzzy picker modal. */
typedef struct wsap_picker_entry {
    char *label;
    char *detail;
    char *payload;
    int score;
    int index;
    /* Symbol and reference rows store one-based coordinates separately from the file path. */
    uint32_t line, col;
    uint8_t symbol_kind, symbol_lang;
    bool pinned; /* Tab switcher marker, separate from the searchable title. */
} wsap_picker_entry;

/* Pending text-prompt action callback kind. */
typedef enum wsap_prompt_kind {
    WSAP_PROMPT_NONE = 0,
    WSAP_PROMPT_SAVE_AS,
    WSAP_PROMPT_NEW_FILE,
    WSAP_PROMPT_NEW_DIR,
    WSAP_PROMPT_RENAME_FILE,
    WSAP_PROMPT_GIT_COMMIT,
    WSAP_PROMPT_ADD_WATCH,
    WSAP_PROMPT_EDIT_VAR,
    WSAP_PROMPT_ADD_TOOLCHAIN,
    WSAP_PROMPT_RENAME_SYMBOL,
    WSAP_PROMPT_OPEN_FOLDER,
    WSAP_PROMPT_BRANCH_CREATE,
    WSAP_PROMPT_WORKTREE_ADD,
    WSAP_PROMPT_KEYBINDING_FILTER,
    WSAP_PROMPT_OPEN_FILE,
    WSAP_PROMPT_PYTHON_VENV,
    WSAP_PROMPT_INSTALL_ICON_PACK,
} wsap_prompt_kind;

/* Integrated terminal session hosted inside the bottom dock. */
typedef struct wsap_dock_terminal {
    struct wsap_term *term;
    wsap_terminal_view *view;
    char title[64];
    struct wsap_term *split_term;
    wsap_terminal_view *split_view;
    wsap_split_dir split_dir;
    uint8_t active_side; /* 0=primary, 1=split */
} wsap_dock_terminal;

#define WSAP_LSP_POOL_MAX 4u

/* One warm language-server slot managed by wsap_ide's concurrent LSP pool. */
typedef struct wsap_lsp_pool_slot {
    wsap_lsp_client *primary;
    char *lang;
    char *name;
    char *root;
    char *python_venv;
    bool initialized;
    bool no_inlay;
    bool no_folding;
    wsap_lsp_client *aux;
    char *aux_name;
    bool aux_initialized;
    bool aux_no_inlay;
    bool aux_no_folding;
    uint64_t last_used_seq;
} wsap_lsp_pool_slot;

/* Stable callback context binding one LSP pool slot endpoint to its wsap_ide. */
typedef struct wsap_lsp_slot_cb_ctx {
    struct wsap_ide *ide;
    size_t slot_idx;
    bool is_aux;
} wsap_lsp_slot_cb_ctx;

/* Drag-and-drop overlay controller owned by wsap_ide. */
struct wsap_dnd;

/* Recursive filesystem watcher owned by wsap_ide. */
struct wsap_watcher;

/* Private panel state owned by ui/panels.c. */
struct wsap_panel_state;

/* Central IDE state owned by one application window. */
typedef struct wsap_ide {
    struct yasl_loop *loop;
    wui_tk_yasl_host *host;
    wui_tk_yasl_window *window;
    void *app_ctx;
    wui_tk_yasl_window *(*open_window)(struct wsap_ide *, wui_tk_yasl_open_spec *);
    void (*release_window)(struct wsap_ide *, wui_tk_yasl_window *);
    bool window_inactive;
    wui_tk_font_session *fonts;
    wui_tk_css_sheet css_sheet;
    bool has_css_sheet;
    bool headless;
    bool quit_requested;
    bool fullscreen;
    bool show_fps;
    bool show_inspector;
    bool debug_stats_reset;

    const wsap_theme *theme;
    struct wsap_theme_entry *installed_themes;
    wsap_icon_cache *icon_cache;
    wsap_icon_pack *icon_pack;
    wsap_icon_install_job *icon_install_job;
    wsap_settings settings;
    wsap_keymap *keymap;
    wsap_project *project;
    wsap_symbol_index *sym_index;
    uint64_t sym_seq;
    size_t sym_total_matched;
    bool sym_scanning;
    bool sym_partial;
    wsap_git *git;
    struct wsap_blame_job *blame_job;
    struct wsap_history_job *history_job;
    struct wsap_call_preview *call_preview;
    wsap_lsp_client *lsp;
    char *lsp_lang;
    char *lsp_name;
    char *lsp_root;
    bool lsp_initialized;
    wsap_lsp_client *lsp_aux;
    char *lsp_aux_lang;
    char *lsp_aux_name;
    bool lsp_aux_initialized;
    bool lsp_no_inlay;
    bool lsp_no_folding;
    bool lsp_aux_no_inlay;
    bool lsp_aux_no_folding;
    wsap_lsp_pool_slot lsp_pool[WSAP_LSP_POOL_MAX];
    wsap_lsp_slot_cb_ctx lsp_pool_cb_ctx[WSAP_LSP_POOL_MAX][2];
    size_t lsp_pool_active;
    uint64_t lsp_use_seq;
    uint64_t inlay_req_due_ms;
    wsap_tab *inlay_req_tab;
    uint64_t inlay_req_rev;
    uint64_t fold_req_due_ms;
    wsap_tab *fold_req_tab;
    uint64_t fold_req_rev;
    struct wsap_watcher *watcher;
    bool watch_refresh_pending;
    bool watch_refresh_git;
    /* The watcher holds more events than one poll took. */
    bool watch_more;
    uint64_t watch_refresh_due_ms;
    uint64_t watch_check_due_ms;
    wsap_tab *overwrite_target;
    struct editor_file_state overwrite_state;
    uint64_t overwrite_revision;
    bool session_disabled;
    bool session_save_disabled;
    bool session_dirty;
    uint64_t session_save_due_ms;
    char *python_venv_active;
    wsap_dap_client *dap;
    wsap_task_list tasks;
    wsap_toolchain_registry toolchains;

    /* Workspace layout and panes. */
    wsap_pane_node *pane_root;
    wsap_pane *active_pane;
    bool zoomed;
    bool workspace_sidebar_open;
    wsap_focus_part focus_part;
    int active_dock;  /* Most recent dock for resize and close commands. */
    int focused_dock; /* Keyboard target, or -1 when a pane has focus. */
    bool top_dock_open;
    float top_dock_height;
    wui_tk_widget *dock_top, *dock_top_body;
    wsap_floating_dock floating[WSAP_PANEL_COUNT];
    wsap_left_panel left_panel;
    wsap_right_panel right_panel;
    wsap_bottom_panel bottom_panel;
    wsap_dock_panel_id dock_panels[WSAP_DOCK_CAP][WSAP_DOCK_PANEL_MAX];
    size_t dock_panel_count[WSAP_DOCK_CAP];
    wsap_dock_panel_id dock_active_panel[WSAP_DOCK_CAP];
    wui_tk_scalar_anim dock_anim[WSAP_DOCK_COUNT];
    float dock_anim_progress[WSAP_DOCK_COUNT];
    bool dock_open_target[WSAP_DOCK_COUNT];
    bool dock_anim_active[WSAP_DOCK_COUNT];
    bool dock_anim_inited;
    wui_tk_widget *dock_anim_host;
    wui_tk_widget *dev_overlay_host;
    bool dev_renderer_gpu;
    float fps_samples[240];
    size_t fps_sample_count;
    size_t fps_sample_idx;
    uint64_t fps_last_frame_ms;
    uint64_t fps_last_frame_ns;
    uint64_t fps_reset_ns;
    uint64_t fps_total_frames;
    uint64_t fps_slow_frames;
    float fps_cur;
    float fps_avg_ms;
    float fps_max_ms;
    float fps_p99_ms;
    float fps_one_pct_low;
    float fps_jitter_ms;
    float fps_cpu_ms;
    float fps_gpu_ms;
    bool fps_gpu_valid;
    float fps_display_ms;
    float fps_present_ms;
    uint64_t fps_input_pending_ns;
    bool fps_input_await_present;
    bool fps_input_await_screen;
    float fps_input_present_ms;
    bool fps_input_present_valid;
    float fps_input_screen_ms;
    bool fps_input_screen_valid;
    uint32_t fps_scene_ops;
    uint32_t fps_damage_rects;
    int32_t fps_viewport_w;
    int32_t fps_viewport_h;
    float fps_rss_mib;
    uint64_t fps_rss_last_ns;
    bool dev_overlay_prev_visible;
    bool inspector_has_target;
    char inspector_class[96];
    char inspector_tag[64];
    wui_tk_rect2i inspector_bounds;
    uint16_t inspector_pseudo;
    uint8_t inspector_inval;
    bool inspector_focusable;
    bool inspector_hidden;
    bool inspector_disabled;
    wui_tk_vec2i inspector_ptr;

    /* Navigation and closed tab history. */
    wsap_nav_entry *nav_hist;
    size_t nav_count;
    size_t nav_pos;
    wsap_closed_tab *closed_tabs;
    size_t closed_count;

    /* Search state. */
    wsap_search_options search_opts;
    wsap_search_options project_search_opts;
    wsap_search_history search_history;
    char *buffer_search_query;
    char buffer_replace_query[256];
    char project_search_query[256];
    wsap_project_search_hit *project_hits;
    size_t project_hit_count;
    bool project_search_expand_all;
    bool project_search_show_filters;

    /* Dock selection indices. */
    size_t project_selected;
    size_t git_selected;
    int git_tab; /* 0=changes, 1=history */
    char git_history_selected[41];
    char git_commit_msg[512];
    bool git_commit_expanded;
    size_t outline_selected;
    size_t diag_selected;
    bool dirty_prompt_active;
    int pending_close_kind;
    wsap_pane *pending_close_pane;
    wsap_tab *pending_close_tab;
    size_t pending_close_root;
    bool pending_close_force;
    bool fmt_save_pending;
    wsap_tab *fmt_save_tab;
    uint64_t fmt_save_doc_rev;
    uint64_t fmt_save_deadline_ms;
    int64_t fmt_save_req_id;
    uint64_t fmt_save_session_id;
    bool fmt_save_from_save_all;
    bool fmt_save_notify_user;
    bool save_all_active;
    wsap_tab *save_as_target;
    bool save_as_target_lost;
    bool save_as_from_save_all;
    uint64_t autosave_last_ms;
    bool diag_refresh_paused;
    bool dap_hover_pending;
    wsap_editor_view *dap_hover_ev;
    char dap_hover_expr[128];
    bool call_hier_incoming;
    size_t var_selected;
    bool call_hier_open;

    /* Bottom dock integrated terminals. dock_term and dock_term_view mirror the
     * active entry in dock_terms (or NULL when dock_term_count is 0). */
    wsap_dock_terminal *dock_terms;
    size_t dock_term_count;
    size_t dock_term_cap;
    size_t dock_term_active;
    size_t dock_term_seq;
    struct wsap_term *dock_term;
    wsap_terminal_view *dock_term_view;

    /* Settings and keymap editor UI state. */
    size_t settings_nav_index;
    bool settings_focus_nav;
    char keymap_filter_query[128];
    bool keymap_conflict_filter;
    bool keymap_keystroke_search;
    size_t keymap_selected;
    int branch_filter; /* 0=all, 1=local, 2=remote */
    int git_picker_tab; /* 0=branches, 1=stash */
    int new_process_tab; /* 0=launch, 1=attach, 2=debug, 3=task */
    char keystroke_rec[128];
    bool keystroke_recording;

    /* Pending chord state and which-key hints. */
    wsap_keystroke pending_strokes[WSAP_KEYMAP_MAX_CHORD];
    size_t pending_count;
    wsap_key_hint pending_hints[32];
    size_t pending_hint_count;
    bool which_key_visible;

    /* Active modal/overlay state. */
    wsap_modal_kind modal_kind;
    wsap_prompt_kind prompt_kind;
    char modal_query[256];
    char modal_title[128];
    wsap_picker_entry *picker_items;
    size_t picker_count;
    size_t picker_selected;
    wsap_modal_kind last_picker_kind;
    char toast_text[256];
    char toast_action_name[64];
    uint64_t toast_until_ms;
    size_t blame_status_line; /* 1-based while the status message is from Git Blame. */
    /* Smooth open/close overlay animation state. */
    wui_tk_scalar_anim modal_anim;
    float modal_progress;
    bool modal_closing;
    bool modal_open_visual;
    wui_tk_scalar_anim which_key_anim;
    float which_key_progress;
    bool which_key_closing;
    bool which_key_open_visual;
    wui_tk_scalar_anim toast_anim;
    float toast_progress;
    bool toast_closing;
    bool toast_open_visual;
    int app_menu_index;
    void *native_menu; /* Retained AppKit controller when installed. */
    bool app_menu_active;
    char last_status_msg[256];
    char last_task_cmd[512];
    bool lsp_args_focused;
    char lsp_args_query[256];
    size_t skill_dummy;
    /* Last automatic LSP hover request metadata (compared by pointer identity only). */
    const wsap_editor_view *hover_req_ev;
    uint32_t hover_req_line;
    uint32_t hover_req_col;
    uint64_t hover_req_ws;
    uint64_t hover_req_we;

    /* Retained widget tree handles. */
    wui_tk_widget *ui_root;
    wui_tk_widget *titlebar;
    wui_tk_widget *body;
    wui_tk_widget *dock_left;
    wui_tk_widget *dock_right;
    wui_tk_widget *dock_bottom;
    wui_tk_widget *center_area;
    wui_tk_widget *panes_host;
    wui_tk_widget *statusbar;
    wui_tk_widget *modal_backdrop;
    wui_tk_widget *modal_overlay;
    wui_tk_widget *which_key_host;
    wui_tk_widget *which_key_overlay;
    wui_tk_widget *toast_host;
    wui_tk_widget *toast_overlay;
    wui_tk_widget *dock_left_body;
    wui_tk_widget *dock_left_list;
    wui_tk_vec2i dock_scroll[WSAP_PANEL_COUNT];
    wui_tk_widget *menu_btns[8];
    wui_tk_widget *sash_left;
    wui_tk_widget *sash_right;
    wui_tk_widget *sash_bottom;
    int sash_drag_kind; /* 0=none, 1=left, 2=right, 3=bottom, 4=top */
    int sash_drag_start_pos;
    int sash_drag_start_size;
    struct wsap_dnd *dnd;
    char dnd_src_path_cache[PATH_MAX];
    char dnd_src_real_cache[PATH_MAX];
    char dnd_dst_path_cache[PATH_MAX];
    char dnd_dst_real_cache[PATH_MAX];
    struct wsap_panel_state *panel_state;
    struct wsap_modal_extra *modal_state;
    char vsix_status[384];
    wui_tk_vec2i last_os_drag_pos;
    bool has_os_drag_pos;
    size_t tab_ctx_pane_idx;
    size_t tab_ctx_tab_idx;
    wsap_terminal_view *ctx_term_view;
    wui_tk_widget *dock_right_body;
    wui_tk_widget *dock_bottom_body;
    wui_tk_label *title_label;
    bool title_compact;
    wui_tk_widget *menu_strip;
    wui_tk_widget *menu_toggle;
    wui_tk_widget *window_controls;
    wui_tk_button *maximize_btn;
    wui_tk_button *title_sidebar_btn;
    wui_tk_widget *title_term_btn;
    wui_tk_widget *status_left;
    wui_tk_label *status_branch;
    wui_tk_label *status_errors;
    wui_tk_label *status_warnings;
    wui_tk_label *status_message;
    wui_tk_widget *status_term_btn;
    wui_tk_widget *status_pos_btn;
    wui_tk_label *status_pos_lbl;
    wui_tk_widget *status_cursors_btn;
    wui_tk_label *status_cursors_lbl;
    wui_tk_widget *status_indent_btn;
    wui_tk_label *status_indent_lbl;
    wui_tk_widget *status_enc_btn;
    wui_tk_label *status_enc_lbl;
    wui_tk_widget *status_eol_btn;
    wui_tk_label *status_eol_lbl;
    wui_tk_widget *status_lang_btn;
    wui_tk_label *status_lang_lbl;
    wui_tk_widget *status_wrap_btn;
    wui_tk_label *status_wrap_lbl;
    wui_tk_widget *status_vim_btn;
    wui_tk_label *status_vim_lbl;
    char vim_status_cached[64];
    wui_tk_widget *status_theme_btn;
    wui_tk_label *status_right;
    wui_tk_label *toast_label;
    wui_tk_input *modal_input;
    wui_tk_widget *modal_list;
    wui_tk_input *dock_search_input;
    wui_tk_input *dock_commit_input;
    wui_tk_widget *dock_git_commit; /* Selected History row, owned by its dock. */
    wui_tk_input *dock_watch_input;
    /* Cached chrome inputs for wsap_ide_sync_chrome() early-return. */
    bool chrome_cache_valid;
    unsigned chrome_state;
    int chrome_width;
    bool chrome_transparent;
    bool chrome_left_dock_open;
    float chrome_ui_font_size;
    int chrome_overlay_h;
    int chrome_overlay_ctrl_r;
    bool chrome_rounded;
    bool chrome_controls_hidden;
    bool chrome_maximized;
    bool chrome_compact;
    /* Coalesced wakeup descriptor signaled by terminal reader threads. */
    int term_wake_rd;
    int term_wake_wr;
    int term_wake_watch;
    bool term_wake_ready;
    _Atomic int term_wake_pending;
} wsap_ide;

/* Destroys every child of parent without destroying parent. Accepts NULL. */
void wsap_ui_clear_children(wui_tk_widget *parent);

/* Lifecycle and layout management for wsap_ide. */
bool wsap_ide_init(wsap_ide *ide, bool headless);
void wsap_ide_destroy(wsap_ide *ide);
void wsap_ide_build_ui(wsap_ide *ide);
/* Collapses empty splits and updates the workspace. A pane pointer becomes
 * invalid when its last tab closes, unless it is the only pane. */
void wsap_ide_rebuild_panes(wsap_ide *ide);
void wsap_ide_apply_theme(wsap_ide *ide, const char *theme_name);
/* Rebuilds the style sheet for the current theme and font settings. */
void wsap_ide_refresh_style(wsap_ide *ide);
/* Updates editors, previews and terminals across tabs and split panes. */
void wsap_ide_sync_fonts(wsap_ide *ide);
/* Applies Vim mode and the optional text objects without resetting an active mode. */
void wsap_ide_sync_editor_vim(const wsap_ide *ide, wsap_editor_view *ev);
void wsap_ide_update_statusbar(wsap_ide *ide);
/* Updates the statusbar Vim mode badge when the active editor's mode changes. */
void wsap_ide_sync_vim_statusbar(wsap_ide *ide);
void wsap_ide_show_toast(wsap_ide *ide, const char *msg, const char *action_name);

/* Active item and pane helpers. */
wsap_tab *wsap_ide_active_tab(const wsap_ide *ide);
/* Returns WSAP_ICON_NONE for tabs whose icon comes from the file pack. */
wsap_icon_id wsap_special_tab_icon(const wsap_theme *theme, wsap_item_kind kind, wui_tk_color *tint);
wsap_editor_view *wsap_ide_active_editor(const wsap_ide *ide);
/* Borrow the live file buffer, preferring the active pane if a file is split. */
const struct editor_document *wsap_ide_find_open_document(const wsap_ide *ide, const char *path);
struct wsap_term *wsap_ide_active_term(const wsap_ide *ide);
wsap_terminal_view *wsap_ide_active_term_view(const wsap_ide *ide);
void wsap_ide_focus_active_content(wsap_ide *ide);

/* File and tab operations. */
wsap_tab *wsap_ide_open_file(wsap_ide *ide, const char *path, uint32_t line, uint32_t col);
void wsap_ide_open_lsp_location(wsap_ide *ide, const char *path, wsap_lsp_position pos);
wsap_tab *wsap_ide_open_new_file(wsap_ide *ide);
wsap_tab *wsap_ide_open_terminal_tab(wsap_ide *ide, const char *cmd, const char *title);

/* Spawns and focuses a new shell in the Terminal panel, wherever it's docked.
 * Returns NULL if ide is NULL, allocation fails, or PTY creation fails. */
wsap_terminal_view *wsap_ide_new_dock_terminal(wsap_ide *ide);

/* Terminates and removes the dock terminal at index, keeping dock_term and
 * dock_term_view synchronized with the remaining active session. Closes a
 * fixed dock and restores pane focus when the last session exits. No-op when
 * ide is NULL or index is out of range. */
void wsap_ide_close_dock_terminal(wsap_ide *ide, size_t index);

/* Activates the dock terminal at index and focuses its selected split.
 * No-op when ide is NULL or index is out of range. */
void wsap_ide_select_dock_terminal(wsap_ide *ide, size_t index);

/* A dock session can hold two independent shells, side by side or stacked. */
wsap_terminal_view *wsap_ide_split_dock_terminal(wsap_ide *ide, size_t index);
wsap_terminal_view *wsap_ide_split_dock_terminal_at(wsap_ide *ide, size_t index,
                                                    wsap_split_dir dir, bool before);
void wsap_ide_close_focused_terminal(wsap_ide *ide);
void wsap_ide_move_dock_terminal(wsap_ide *ide, size_t src, size_t insert);

/* Closes the secondary split terminal on index, keeping the
 * primary session alive and focused. No-op when index has no split. */
void wsap_ide_close_dock_terminal_split(wsap_ide *ide, size_t index);

/* Focuses side (0=primary, 1=split) of the dock terminal at index and updates
 * active visual styling on both views. */
void wsap_ide_focus_dock_terminal_side(wsap_ide *ide, size_t index, uint8_t side);

/* Toggles the Terminal panel in its current dock. */
void wsap_ide_toggle_bottom_terminal(wsap_ide *ide);
wsap_tab *wsap_ide_open_special_tab(wsap_ide *ide, wsap_item_kind kind, const char *title, const char *path);
/* Open a clean, read-only diff for a repository-relative path. */
wsap_tab *wsap_ide_open_git_diff(wsap_ide *ide, const char *rel_path, bool staged);
/* Open or focus the details and patch for a commit in the current repository. */
wsap_tab *wsap_ide_open_commit(wsap_ide *ide, const char *hash);
/* Show the current repository's graph, refreshing an existing graph in this pane. */
void wsap_ide_open_git_graph(wsap_ide *ide);
/* Saves tab, formatting it first through an existing LSP client when
 * format_first and format_on_save are enabled. Prompts for a path when the tab
 * is untitled. Returns false when the tab is untitled or writing the file
 * fails; returns true when the file was written or formatting was queued. */
bool wsap_ide_save_tab(wsap_ide *ide, wsap_tab *tab, bool format_first);
/* Saves every dirty editable tab, prompting for each untitled tab, formatting
 * named tabs with an existing LSP client when format_on_save is enabled, and
 * skipping clean tabs. Returns false when any save fails, an untitled prompt is
 * waiting for confirmation, or the sequence was cancelled. */
bool wsap_ide_save_all(wsap_ide *ide);
/* Completes the pending Save As prompt for its captured target tab, or for the
 * active tab when no target was captured. A new buffer resolves relative paths
 * in its project folder when available. Returns false when the path is empty,
 * the target is no longer open, or writing the file fails. */
bool wsap_ide_confirm_save_as(wsap_ide *ide, const char *path);
/* Cancels the pending Save As prompt target and stops any active Save All
 * sequence without saving further tabs. */
void wsap_ide_cancel_save_as(wsap_ide *ide);
void wsap_ide_close_tab(wsap_ide *ide, wsap_pane *pane, size_t index, bool force);
void wsap_ide_close_other_tabs(wsap_ide *ide, wsap_pane *pane);
void wsap_ide_close_side_tabs(wsap_ide *ide, wsap_pane *pane, bool right_side);
void wsap_ide_close_clean_tabs(wsap_ide *ide, wsap_pane *pane);
void wsap_ide_close_all_tabs(wsap_ide *ide, wsap_pane *pane);
void wsap_ide_reopen_closed_tab(wsap_ide *ide);
void wsap_ide_activate_tab(wsap_ide *ide, wsap_pane *pane, size_t index);
void wsap_ide_swap_tab(wsap_ide *ide, wsap_pane *pane, int delta);
void wsap_ide_split_pane(wsap_ide *ide, wsap_split_dir dir, bool insert_before);
void wsap_ide_activate_pane_dir(wsap_ide *ide, int dx, int dy);
void wsap_ide_swap_pane_dir(wsap_ide *ide, int dx, int dy);
void wsap_ide_nav_push(wsap_ide *ide, const char *path, uint32_t line, uint32_t col);
void wsap_ide_nav_step(wsap_ide *ide, int delta);

/* Context builder for keymap matching. */
void wsap_ide_fill_context(const wsap_ide *ide, const char *const **out_flags,
                           size_t *out_flag_count, wsap_ctx_kv *kv_buf,
                           size_t kv_cap, size_t *out_kv_count,
                           wsap_context_env *env);

/* Keyboard routing into keymap engine and chord state machine. */
bool wsap_ide_handle_key(wsap_ide *ide, const wui_tk_key_event *ev);

/* Refreshes Git diff hunks on the active editor and status bar branch name. */
void wsap_ide_refresh_git_for_active(wsap_ide *ide);

/* Opens or closes the inline Find and Replace bar for pane (active pane when NULL). */
void wsap_ide_pane_set_search_open(struct wsap_ide *ide, struct wsap_pane *pane,
                                   bool open, bool show_replace,
                                   bool focus_replace);

/* Own a copy of the complete query, including long identifiers from Vim. */
bool wsap_ide_set_buffer_query(wsap_ide *ide, const char *query);

/* Re-runs buffer search for pane's active editor and updates highlights and match counter. */
void wsap_ide_pane_update_search(struct wsap_ide *ide, struct wsap_pane *pane);

/* Steps the active match in pane's Find bar by delta (+1 next, -1 previous). */
void wsap_ide_pane_search_step(struct wsap_ide *ide, struct wsap_pane *pane,
                               int delta);

/* Returns true when any open tab across all panes contains unsaved modifications. */
bool wsap_ide_has_dirty_tabs(const struct wsap_ide *ide);

/* Requests application exit, prompting sequentially for unsaved tabs when interactive. */
void wsap_ide_request_quit(struct wsap_ide *ide);

/* Runs buffer search inside the active editor and updates highlight ranges. */
void wsap_ide_run_buffer_search(wsap_ide *ide, const char *query, bool jump_next, int dir);

/* Spawns or fetches the LSP client matching the active editor's language. */
void wsap_ide_ensure_lsp_for_active(wsap_ide *ide);

/* Stops the active pooled language server slot and starts a fresh server for
 * the active editor when LSP is enabled and a server is installed. Does nothing
 * when ide is NULL. */
void wsap_ide_restart_lsp(wsap_ide *ide);

/* Selects the Python virtualenv override (NULL or empty for auto-detect),
 * persists it in settings.json, and restarts Python LSP servers if active. */
void wsap_ide_set_python_venv(wsap_ide *ide, const char *venv_path);

/* Returns the currently active Python virtualenv path (or NULL for system). */
const char *wsap_ide_active_python_venv(const wsap_ide *ide);

/* Loads and activates the icon pack at theme_json_path (NULL for built-in),
 * persists it in settings.json, and refreshes open tabs and panels. */
void wsap_ide_set_icon_pack(wsap_ide *ide, const char *theme_json_path);

/* Starts an async install of an icon pack from Open VSX, GitHub, URL,
 * or local path/archive. Results are applied automatically on poll. */
void wsap_ide_install_icon_pack(wsap_ide *ide, const char *spec);

/* Opens or closes project folders, refreshing Git, tasks, DAP, and symbol roots. */
void wsap_ide_open_folder(wsap_ide *ide, const char *path);
bool wsap_ide_reveal_path_in_tree(wsap_ide *ide, const char *path, bool ensure_panel_visible);
void wsap_ide_close_folder(wsap_ide *ide, size_t root_index);
void wsap_ide_close_all_folders(wsap_ide *ide);
void wsap_ide_request_open_dialog(wsap_ide *ide, bool folder);
void wsap_ide_update_title(wsap_ide *ide);
/* Builds the title bar in ui_root before the body is appended. */
void wsap_ide_build_titlebar(wsap_ide *ide);
/* Applies the negotiated YASL window state before layout. Pass the logical
 * window width and whether the compositor supports transparent corners. */
void wsap_ide_sync_chrome(wsap_ide *ide, unsigned state, int width, bool transparent);

/* Returns the static tab title for panel_id, or "Panel" for unrecognized IDs. */
const char *wsap_dock_panel_title(wsap_dock_panel_id panel_id);

/* Restores a populated floating slot or returns its panels to their home on failure. */
bool wsap_ide_restore_float(wsap_ide *ide, int slot);
void wsap_ide_close_float(wsap_ide *ide, wui_tk_yasl_window *window);
void wsap_ide_service_floats(wsap_ide *ide);
void wsap_ide_toggle_dock(wsap_ide *ide, int dock);
void wsap_ide_reset_dock_layout(wsap_ide *ide);
bool wsap_ide_toggle_float(wsap_ide *ide, wsap_dock_panel_id panel, bool whole_group);

/* Returns the dock slot (fixed edge or floating group)
 * currently hosting panel_id, or -1 if ide is NULL or panel_id is absent. */
int wsap_ide_dock_of_panel(const wsap_ide *ide, wsap_dock_panel_id panel_id);

/* Activates panel_id inside its current dock, opens that dock if hidden, keeps
 * legacy panel enums synchronized, and rebuilds the dock UI. */
void wsap_ide_activate_dock_panel(wsap_ide *ide, wsap_dock_panel_id panel_id);

/* Opens a panel in its current dock and focuses its content after attachment. */
void wsap_ide_focus_dock_panel(wsap_ide *ide, wsap_dock_panel_id panel_id);

/* Restores keyboard focus without rebuilding an already mounted panel. */
void wsap_ide_refocus_dock(wsap_ide *ide, int dock);

/* Hides the dock and returns keyboard focus to the active pane. */
void wsap_ide_close_dock(wsap_ide *ide, int dock);

/* Moves or reorders panel_id into dst_dock at insert_idx, activates panel_id in
 * dst_dock, opens dst_dock, collapses the source dock when emptied, synchronizes
 * legacy panel enums, and rebuilds affected docks. */
void wsap_ide_move_dock_panel(wsap_ide *ide, wsap_dock_panel_id panel_id,
                              int dst_dock, size_t insert_idx);

/* Applies ide->settings.show_minimap to every open editor view. */
void wsap_ide_apply_minimap_setting(wsap_ide *ide);

/* Applies the preferred dock sizes in logical pixels. */
void wsap_ide_sync_dock_sizes(wsap_ide *ide);

/* Adjusts the bottom dock from its fitted height by delta logical pixels.
 * A reset restores the default height instead. */
void wsap_ide_resize_bottom_dock(wsap_ide *ide, int delta, bool reset);

/* Synchronizes and advances the edge dock transitions
 * at now_ms. Returns now_ms while animating (requesting the next display
 * refresh), or 0 when all docks are settled. */
uint64_t wsap_ide_tick_dock_anims(wsap_ide *ide, uint64_t now_ms);

/* Registers a coalesced wakeup fd on loop for integrated terminal reader
 * threads and attaches existing terminals to it. Returns false if ide or loop
 * is NULL or creating the wakeup descriptor/watch fails. */
bool wsap_ide_attach_term_wake(wsap_ide *ide, struct yasl_loop *loop);

/* Polls integrated terminal events without forcing immediate snapshot rebuilds.
 * Returns true if any visible terminal view needs a redraw. */
bool wsap_ide_poll_terminals(wsap_ide *ide);

/* Returns a lightweight signature covering live terminal view pointers,
 * bounds, visibility, and assigned grid slots for detecting deferred layout
 * changes across scene build without locking wsap_vtcore. */
uint64_t wsap_ide_term_layout_sig(const wsap_ide *ide);

/* Polls non-blocking PTY, LSP, and DAP file descriptors. Returns true if UI changed. */
bool wsap_ide_poll_io(wsap_ide *ide);

/* Interval of wsap_ide_poll_io() calls while work is pending that signals no
 * descriptor. */
#define WSAP_IDE_POLL_MS 20u

/* Largest number of descriptors that wsap_ide_poll_fds() reports. */
#define WSAP_IDE_POLL_FD_MAX (2u * WSAP_LSP_POOL_MAX + 2u)

/* Writes the descriptors whose input wsap_ide_poll_io() reads to fds and returns
 * their number. The set can change with each event and each poll. */
size_t wsap_ide_poll_fds(const wsap_ide *ide, int fds[WSAP_IDE_POLL_FD_MAX]);

/* Returns the time in milliseconds from now_ms until the next wsap_ide_poll_io()
 * call when no event and no descriptor of wsap_ide_poll_fds() asks for one
 * earlier: WSAP_IDE_POLL_MS while work is pending, and up to one second. */
uint32_t wsap_ide_poll_delay_ms(const wsap_ide *ide, uint64_t now_ms);

/* Records frame cadence metrics for the live FPS developer overlay. No-op when
 * ide->show_fps is false unless debug_stats_reset is set. */
void wsap_ide_record_frame_time(wsap_ide *ide, uint64_t now_ms, bool gpu);

/* Clears accumulated frame counters, latency probes, and pacing ring buffer. */
void wsap_ide_reset_frame_stats(struct wsap_ide *ide);

/* Synchronizes ide->show_fps and overlay invalidation after fps_overlay_flags
 * or show_fps_overlay changes. */
void wsap_ide_apply_fps_overlay_settings(struct wsap_ide *ide);

/* Returns true when WSAP_NO_SESSION disables reading and writing session.json. */
bool wsap_ide_session_env_disabled(void);

/* Returns true when a session.json file already exists on disk. */
bool wsap_ide_has_saved_session(void);

/* Schedules a debounced write of session.json on structural layout changes. */
void wsap_ide_mark_session_dirty(wsap_ide *ide);

/* Atomically writes open roots, panes, tabs, dock state, and cursor/scroll state
 * to session.json. Returns false when disabled or when persistence fails. */
bool wsap_ide_save_session(wsap_ide *ide);

/* Restores open roots, panes, tabs, dock state, and cursor/scroll state from
 * session.json. Returns true when at least one tab was restored. */
bool wsap_ide_restore_session(wsap_ide *ide);

/* Updates open tab paths, titles, and clean document bindings across all panes
 * after renaming or moving a file or directory. Safe to call with NULL args. */
void wsap_ide_update_open_tabs_after_move(wsap_ide *ide, const char *old_path,
                                          const char *new_path, bool moved_dir);

/* Converts clipboard text into active view paste. */
void wsap_ide_on_paste(wsap_ide *ide, const char *utf8, size_t len);

#endif /* WSAP_UI_WORKSPACE_H */
