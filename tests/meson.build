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

shell_test_src = files(
    'shell/split_view_test.c',
    'shell/status_bar_test.c',
)

foreach source : shell_test_src
    name = fs.stem(source)
    test(name, executable(name, source,
                          link_with: shell_lib,
                          include_directories: inc,
                          dependencies: framework_deps))
endforeach

# The app shell test links the app library. It has no window.
app_test = executable('app_test', 'app/app_test.c',
                      link_with: app_lib,
                      include_directories: inc,
                      dependencies: framework_deps)
test('app_test', app_test)
