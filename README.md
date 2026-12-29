# wsap_editor

`wsap_editor` is a local code editor with project search, Git, terminals, language servers, debugging, tasks, and Vim bindings. It uses `wui_tk` for the interface and rendering, YASL for desktop windows, and `wsap_vtcore` for terminal emulation. Editing does not require an account or a cloud service.

## Build from the workspace

For a fresh checkout, run the following commands from `wsap_editor`. Meson fetches [the toolkit](subprojects/wui_tk.wrap) and [the terminal sources](subprojects/wsap_vtcore.wrap) at pinned revisions. The build uses the toolkit's vendored YASL and only the standalone core from `wsap_term`.

```sh
meson setup build -Dbuildtype=debugoptimized
meson compile -C build
meson test -C build --print-errorlogs
```

If an existing build still uses an older downloaded toolkit after the pin changes, run `meson subprojects update wui_tk` from `wsap_editor`, then rebuild. For a symlink to a local checkout, update that checkout instead.

### Local dependencies without downloads

To use sibling `wui_tk` and `wsap_term` directories instead, set up these links before the first Meson configuration. The commands do not replace downloaded subprojects. Check existing directories or links before configuring Meson. Do not run `meson subprojects update` through a link to a working tree: it can change the linked repository.

```sh
mkdir -p subprojects
test -e subprojects/wui_tk || ln -s ../../wui_tk subprojects/wui_tk
test -e subprojects/yasl || ln -s wui_tk/subprojects/yasl subprojects/yasl
test -e subprojects/wsap_vtcore || ln -s ../../wsap_term/subprojects/term subprojects/wsap_vtcore
meson subprojects download md4c # Skip this if md4c is installed.
meson setup build --wrap-mode=nodownload -Dbuildtype=debugoptimized
meson compile -C build
meson test -C build --print-errorlogs
```

On macOS, if a build directory was configured before `wsap_vtcore` LTO was disabled, refresh its cached option before rebuilding: run `meson configure build -Dterm:b_lto=false` for the wrapped bridge layout or `meson configure build -Dwsap_vtcore:b_lto=false` for the direct `wsap_vtcore` symlink. Fresh configurations apply this automatically.

| Dependency | Use |
|---|---|
| Meson 1.6 or newer, Ninja, a C23 compiler, Python 3.10 or newer, `yyjson` | Build tools, embedded assets, and JSON parsing |
| `wui_tk`, its vendored YASL, and `wsap_vtcore` | Required subprojects. Install Git for wrap downloads and the toolkit's font and desktop backend dependencies. |
| `md4c` | Markdown parsing for previews, notebooks, and language server popups. Meson uses the installed library if it finds one, or downloads [a pinned release](subprojects/md4c.wrap). |
| Vulkan, Metal | Optional GPU rendering. Set `-Denabled_renderers=cpu` for a CPU-only build. |
| `libarchive` | Optional local VSIX snippet import |
| `libpcre2-8`, `libgit2` | Optional regular expression search and Git integration |
| Tree-sitter and language grammars | Optional syntax parsing alongside the built-in lexer |
| `libpng`, `libjpeg`, `libwebp` | Optional image previews |
| `librsvg-2.0`, Cairo | SVG previews and icons. Without these libraries, macOS uses AppKit for built-in icons and SVG icon packs, but not for previews. |

Meson prints detected features during setup. `-Denabled_renderers` accepts a comma-separated list from `auto`, `cpu`, `metal`, and `vulkan`; `auto` must stand alone. The default `auto` uses Metal on macOS, tries Vulkan on Linux when its build dependencies are available, and always includes the CPU renderer. An explicit GPU choice, such as `-Denabled_renderers=metal` or `-Denabled_renderers=metal,cpu`, also includes the CPU renderer; use `-Denabled_renderers=cpu` for a CPU-only build. `metal` is available only on macOS and `vulkan` only on Linux. Tests and source-tree asset paths default to enabled. Archive tests use the `zip`, `unzip`, and `tar` commands.

## Run

```sh
build/src/app/wsap_editor [OPTIONS] [FILE[:LINE[:COL]]...]
build/src/app/wsap_editor --dir . src/ui/chrome.c:24
```

| Option | Behavior |
|---|---|
| `--dir PATH` | Opens a workspace folder for project search, Git, tasks, and debugger configuration |
| `FILE[:LINE[:COL]]` | Opens a file at an optional 1-based line and column |
| `--width N`, `--height N` | Sets the initial size. Values below 320 or 240 revert to the corresponding default of 1280 or 800. |
| `--csd`, `--ssd` | Requests client-side or system decorations for this launch. The last flag takes precedence over the saved preference. |
| `--debug-socket PATH` | Starts the toolkit inspector on a local Unix socket. Use a private directory. |
| `WSAP_EDITOR_CPU=1` | Forces CPU rendering without rebuilding |
| `WSAP_DEBUG_GPU=1` | Prints the selected renderer on startup |
| `WSAP_NO_SESSION=1` | Disables workspace session restoration and saving |

The editor requests client-side decorations by default. To change the next launch, open **Settings → Appearance → Server-side decorations** and save the settings. The compositor decides which decoration mode applies. On Wayland, floating client-decorated windows use rounded corners. Maximized, tiled, and fullscreen windows have square corners. The title bar switches to a compact menu when space is limited.

## Local workflows

| Task | Behavior |
|---|---|
| Scroll a document | Pan in both directions with a touchpad. Shift+wheel scrolls horizontally. Soft wrap keeps text at the left edge. |
| Close a split | Closing or moving its last tab removes the split. When no tabs remain, the workspace stays blank if a folder is open. Otherwise, it shows Welcome. |
| Toggle the bottom panel | Press Command+J on macOS or Ctrl+J on Linux and Windows to focus the selected panel. Press it again to return to the active pane. Drag the divider up to use the full workspace height. |
| Navigate an image | Pan with a touchpad or drag. Zoom with the wheel or hold Ctrl or Command while scrolling vertically on a touchpad. |
| Save All | Saves dirty tabs, including background tabs. Prompts for untitled files and respects format-on-save when a language server is available. Canceling stops the remaining saves. |
| Find symbols and references | Searches the local project symbol index. See [Find All References](docs/find-references-behavior.md) for result navigation. |
| Install snippets | Open **Extensions & Tooling → Install VSIX...** and enter a local path. Use **Snippets: Insert Snippet...** in the command palette. See [supported VSIX data and limits](docs/vsix.md). |
| Change keyboard shortcuts | Edit the user keymap in `$XDG_CONFIG_HOME/wsap_editor/keymap.json` or use the keymap editor. Settings use `settings.json` in the same directory. The default configuration root is `~/.config`. |

The editor loads the platform keymap from the source tree (when `dev_paths` is enabled) or the installation directory. If neither file loads, it uses the copy embedded in the executable. User bindings take precedence in all three cases.

The editor maps 509 actions from the bundled Linux, macOS, and Windows Zed keymaps. This count measures registration, not equivalence with Zed or VS Code. The [feature audit](docs/feature-parity-audit.md) distinguishes verified workflows from partial implementations and exclusions.

## Development

| Path | Responsibility |
|---|---|
| `assets/keymaps/`, `tools/gen_actions.py` | Source keymaps and generated action registry |
| `assets/ui/editor.css`, `src/ui/theme.c` | Embedded screen styles and runtime theme colors |
| `src/editor/` | Documents, undo, encoding, journals, multiple cursors, and syntax |
| `src/ide/` | Project services, search, Git, LSP, DAP, tasks, settings, and snippet import |
| `src/terminal/` | PTY and terminal core integration |
| `src/ui/` | Window chrome, editor and terminal views, panels, modals, workspace, and action dispatch |
| `tests/` | Model, service, terminal, and UI tests |

For a sanitizer build, run these commands from the editor directory. The test fixtures use `TMPDIR` or the build working directory. If your shell preloads another library, unset `LD_PRELOAD` before launching AddressSanitizer.

```sh
meson setup build-asan --wrap-mode=nodownload -Dbuildtype=debug -Db_sanitize=address,undefined
meson compile -C build-asan
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 meson test -C build-asan --print-errorlogs
```

For GUI checks, use a separate headless Wayland session with a private home, runtime directory, and XDG configuration, cache, and data directories. Clear inherited display and session variables before starting the compositor. Use Sway with the headless backend and Pixman for CPU checks, or Weston with the GL renderer for Vulkan. Check the selected renderer rather than assuming that a GPU build used Vulkan.

## License

MIT. Copyright (c) Berke Güzel.
