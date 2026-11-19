# wsap_editor

A small code editor. It builds on the WSAP UI framework and the YASL window
system. It is not a terminal.

The editor document model and the editor viewport widget live in this
repository. The window, render, and widget layer come from the WSAP framework.

## Build

The build needs the WSAP framework SDK. Install the SDK to a staging prefix
first. The framework repository is a separate checkout.

```sh
cd wsap_framework
meson setup build -Dtests=false -Dbenchmarks=false
meson install -C build --destdir /tmp/wsap-sdk
```

Point pkg-config at the staging prefix:

```sh
export PKG_CONFIG_PATH=/tmp/wsap-sdk/usr/local/lib/pkgconfig
export PKG_CONFIG_SYSROOT_DIR=/tmp/wsap-sdk
```

Then build this repository:

```sh
meson setup build
ninja -C build
meson test -C build
```

Install the binary to a staging prefix:

```sh
meson install -C build --destdir /tmp/wsap-editor-prefix
```

The binary is `build/src/app/wsap_editor`.

## Run

```sh
wsap_editor [OPTIONS] FILE[:LINE[:COL]]...
```

Examples:

```sh
wsap_editor src/app/main.c
wsap_editor src/app/main.c:40:5
```

Options:

- `--debug-socket PATH` listens for debug commands on a Unix socket.
- `--width N` sets the window width. The default is 1100.
- `--height N` sets the window height. The default is 760.

Keys:

- Text keys insert text. `Tab` inserts a tab. With a selection, `Tab`
  replaces the selection with one tab. `Shift+Tab` also inserts a tab.
  Indent and outdent of the selected lines are not implemented yet.
- `Ctrl+Tab` and `Ctrl+Shift+Tab` move the focus to the other pane.
- The arrow keys move the caret. `Shift` with an arrow selects.
- `Ctrl+Left` and `Ctrl+Right` go to the start of the previous or the next
  word in the line. At a line edge they go to the next line.
- `Page Up` and `Page Down` move one page.
- `Home` and `End` go to the start and the end of the line.
- `Ctrl+Home` and `Ctrl+End` go to the start and the end of the text.
- `Ctrl+A`, `Ctrl+C`, `Ctrl+X`, `Ctrl+V`, `Ctrl+Z`, and `Ctrl+Y` run the edit
  commands.
- `Ctrl+Shift+S` asks for a path and saves the focused pane to it. The
  status bar becomes a path entry. `Enter` saves and `Escape` cancels. A
  path that names another file that exists needs a second `Enter`. The
  prompt refuses the file of the other pane. `Ctrl+S` on a pane with no
  path, such as the right pane at start, asks too.
- `Ctrl+S` saves the focused pane. Some saves need a second save request.
  The first request keeps the file, and the title tells why. `Escape` or an
  edit of the text cancels the second step.
  - If the file changed on disk after the load or the last save, the next
    request overwrites the file.
  - If the file encoding cannot hold a character, the next request writes
    UTF-8 and makes UTF-8 the encoding of the document.
  - If the file did not load without loss, such as UTF-16 with a surrogate
    that has no pair, the next request writes U+FFFD for the lost bytes.
- `Ctrl+Q` quits. A quit saves each modified document that has a path, with
  the same rules. A quit is a save request.

The mouse wheel scrolls the view. A drag selects text. A click on the gutter
toggles a breakpoint or a fold.

The app opens the first file path in the left pane. With no path it starts a
new empty document. The right pane starts with a new empty document, and Save
As gives it a path. The app ignores more paths for now. It has no tab bar, no LSP, no Git
view, and no tree view.

## Debug

Start the app with a debug socket:

```sh
wsap_editor --debug-socket /tmp/wsap-editor.sock FILE
```

Then use the WSAP debug client from the framework checkout:

```sh
wsap_framework/scripts/wsap-debug -s /tmp/wsap-editor.sock tree
wsap_framework/scripts/wsap-debug -s /tmp/wsap-editor.sock lint
wsap_framework/scripts/wsap-debug -s /tmp/wsap-editor.sock screenshot /tmp/wsap-editor.png
wsap_framework/scripts/wsap-debug -s /tmp/wsap-editor.sock key a
wsap_framework/scripts/wsap-debug -s /tmp/wsap-editor.sock scroll 40
```

The server answers these commands: `help`, `windows`, `state`, `tree`,
`widget`, `hit`, `scene`, `lint`, `overlay`, `frame`, `screenshot`, `key`,
`type`, `text`, `move`, `down`, `up`, `click`, `scroll`, `leave`, and `quit`.
One connection accepts more than one command. The `tree` command writes the
widget tree as JSON. The `screenshot` command writes the last frame as a PNG
file. `scroll X Y LINES` sends a wheel event. `scroll LINES` moves the first
visible line and returns the new line number.

## Framework boundary

The installed SDK has the UI toolkit, paint, font, and render packages. It
also installs the window UI binding header `ui/yasl/client.h`, which declares
`window_ui_mount`. This app does not use the binding. It hosts the editor
widget with the public `ui_surface` API and the public YASL surface API. It
does not copy or patch framework sources.

The debug server is local to the app. It uses the public debug writers and the public PNG writer.

## Layout

```text
src/app/          app shell, argument parsing, debug socket
src/editor/       editor document model
src/editor_view/  editor viewport widget
tests/editor/     document model tests
tests/editor_view/ editor viewport widget tests
```

## License

MIT. The copyright holder is Berke Güzel.

## Third-party notices

The editor holds no third-party code of its own.
Its framework dependency ships the third-party notices and the Rust crate list in
`THIRD_PARTY.md` in the `wsap_framework` repository.
The document model and the viewport widget here are MIT, as this repository.
