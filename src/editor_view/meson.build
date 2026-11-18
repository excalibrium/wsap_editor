editor_view_src = files(
    'editor_view.c',
)

editor_view_lib = static_library(
    'wsap-editor-view-widget',
    editor_view_src,
    link_with: editor_lib,
    include_directories: inc,
    dependencies: framework_deps,
)
