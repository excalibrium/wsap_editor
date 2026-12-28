ui_src = files(
    'app.c',
    'chrome.c',
    'dispatch.c',
    'dnd.c',
    'editor_view.c',
    'icons.c',
    'modals.c',
    'panels.c',
    'terminal_view.c',
    'theme.c',
    'viewer_widgets.c',
    'workspace.c',
)

editor_css_header = custom_target(
    'wsap-editor-editor-css',
    input: files('../../assets/ui/editor.css'),
    output: 'editor_css.h',
    command: [
        wui_tk_sub.get_variable('python'),
        meson.project_source_root() / 'subprojects' / 'wui_tk' / 'tools' / 'embed_css.py',
        'WSAP_IDE_CSS_RULES',
        '@INPUT@',
        '@OUTPUT@',
    ],
)

ui_lib = static_library(
    'wsap-editor-ui',
    ui_src + [editor_css_header],
    include_directories: inc,
    dependencies: ui_deps,
    link_with: [editor_lib, ide_lib, terminal_lib],
)
