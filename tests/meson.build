fs = import('fs')

test_src = files(
    'editor/annotations_test.c',
    'editor/document_test.c',
    'editor/edit_test.c',
    'editor/encoding_test.c',
    'editor/file_test.c',
    'editor/journal_test.c',
    'editor/largefile_test.c',
    'editor/position_test.c',
    'editor/text_test.c',
    'editor/undo_test.c',
)

foreach source : test_src
    name = fs.stem(source)
    test(name, executable(name, source,
                          link_with: editor_lib,
                          include_directories: inc,
                          dependencies: framework_deps))
endforeach

view_test_src = files(
    'editor_view/demo_test.c',
    'editor_view/editor_view_test.c',
)

foreach source : view_test_src
    name = fs.stem(source)
    test(name, executable(name, source,
                          link_with: editor_view_lib,
                          include_directories: inc,
                          dependencies: framework_deps))
endforeach
