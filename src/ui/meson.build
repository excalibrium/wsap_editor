ui_src = files(
    'app.c',
    'buffer_search.c',
    'call_preview.c',
    'change_preview.c',
    'diff_view.c',
    'chrome.c',
    'dispatch.c',
    'dnd.c',
    'docking.c',
    'editor_view.c',
    'editor_vim.c',
    'git_blame.c',
    'git_history.c',
    'icons.c',
    'inline_changes.c',
    'lsp_edits.c',
    'modals.c',
    'symbol_picker.c',
    'mono.c',
    'panels.c',
    'scrollbar.c',
    'terminal_links.c',
    'terminal_view.c',
    'theme.c',
    'theme_catalog.c',
    'theme_import.c',
    'theme_library.c',
    'viewer_widgets.c',
    'debug.c',
    'python.c',
    'python_console.c',
    'review.c',
    'workspace.c',
)

if system == 'darwin'
    ui_src += files('menu_macos.m', 'docking_macos.m')
endif

if use_appkit_icons
    ui_src += files('icons_macos.m')
endif

editor_css_header = custom_target(
    'wsap-editor-editor-css',
    input: files('../../assets/ui/editor.css'),
    output: 'editor_css.h',
    command: embed_text + ['WSAP_IDE_CSS_RULES', '@INPUT@', '@OUTPUT@'],
)

codicon_header = custom_target(
    'wsap-editor-codicons',
    input: codicon_files,
    output: 'codicons.h',
    command: [wui_tk_sub.get_variable('python'), files('../../tools/embed_icons.py'), '@OUTPUT@', '@INPUT@'],
)

ui_lib = static_library(
    'wsap-editor-ui',
    ui_src + [editor_css_header, codicon_header],
    include_directories: inc,
    dependencies: ui_deps,
    link_with: [editor_lib, ide_lib, terminal_lib],
)
