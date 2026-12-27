ui_src = files(
    'app.c',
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

ui_lib = static_library(
    'wsap-editor-ui',
    ui_src,
    include_directories: inc,
    dependencies: ui_deps,
    link_with: [editor_lib, ide_lib, terminal_lib],
)
