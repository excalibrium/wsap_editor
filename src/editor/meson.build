editor_src = files(
    'annotations.c',
    'document.c',
    'edit.c',
    'encoding.c',
    'file.c',
    'journal.c',
    'largefile.c',
    'position.c',
    'text.c',
    'undo.c',
)

editor_lib = static_library(
    'wsap-editor-model',
    editor_src,
    include_directories: inc,
    dependencies: framework_deps,
)
