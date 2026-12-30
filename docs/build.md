# Build and run

This guide covers building `wsap_editor` from source, linking local workspace subprojects, installing optional dependencies, and configuring runtime options.

## Build from the workspace

For a fresh checkout, run the following commands from `wsap_editor`. Meson fetches [the toolkit](../subprojects/wui_tk.wrap) and [the terminal sources](../subprojects/wsap_vtcore.wrap) at pinned revisions. The build uses the vendored YASL copy inside `wui_tk` and only the standalone core from `wsap_term`.

```sh
meson setup build -Dbuildtype=debugoptimized
meson compile -C build
meson test -C build --print-errorlogs
```

If an existing build still uses an older downloaded toolkit after the pin changes, run `meson subprojects update wui_tk` from `wsap_editor`, then rebuild. For a symlink to a local checkout, update that checkout instead.

On a fresh download, Meson applies the [Core Text patch](../subprojects/packagefiles/wui_tk-coretext-stems.patch) for 1× macOS displays. To apply the patch to an existing checkout at the pinned revision, run the following commands from `wsap_editor` and rebuild. If `subprojects/wui_tk` is a symlink, these commands update the linked checkout.

```sh
patch="$PWD/subprojects/packagefiles/wui_tk-coretext-stems.patch"
git -C subprojects/wui_tk apply --reverse --check --quiet "$patch" ||
    git -C subprojects/wui_tk apply "$patch"
```

## Local dependencies without downloads

To use sibling `wui_tk` and `wsap_term` directories instead of wrap downloads, create the symlinks shown in the following commands before the first Meson configuration. These commands do not replace existing downloaded subprojects; verify existing directories or links before configuring Meson. Do not run `meson subprojects update` through a symlink to a working tree because `meson subprojects update` can modify the linked repository.

```sh
mkdir -p subprojects
test -e subprojects/wui_tk || ln -s ../../wui_tk subprojects/wui_tk
test -e subprojects/yasl || ln -s wui_tk/subprojects/yasl subprojects/yasl
test -e subprojects/wsap_vtcore || ln -s ../../wsap_term/subprojects/term subprojects/wsap_vtcore
meson subprojects download md4c # Skip this command if md4c is installed.
meson setup build --wrap-mode=nodownload -Dbuildtype=debugoptimized
meson compile -C build
meson test -C build --print-errorlogs
```

On macOS, if a build directory was configured before `wsap_vtcore` LTO was disabled, refresh its cached option before rebuilding: run `meson configure build -Dterm:b_lto=false` for the wrapped bridge layout or `meson configure build -Dwsap_vtcore:b_lto=false` for the direct `wsap_vtcore` symlink. Fresh configurations apply this option automatically.

## Dependencies and build options

| Dependency | Role |
|---|---|
| Meson 1.6 or newer, Ninja, a C23 compiler, Python 3.10 or newer, `yyjson` | Build tools, embedded assets, and JSON parsing |
| `wui_tk`, vendored YASL, `wsap_vtcore` | Required UI, windowing, and terminal subprojects |
| `md4c` | Markdown parsing for previews, notebooks, and language server popups |
| Vulkan, Metal | Optional GPU rendering |
| `libarchive` | Optional theme downloads and local VSIX snippet import |
| `curl` executable | HTTPS requests for theme catalogs and remote icon packs |
| `libpcre2-8`, `libgit2` | Optional regular expression search and Git integration |
| Tree-sitter and language grammars | Optional syntax parsing alongside the built-in lexer |
| `libpng`, `libjpeg`, `libwebp` | Optional image previews |
| `librsvg-2.0`, Cairo | Optional SVG previews and icons |

Wrap downloads require Git, and building `wui_tk` requires its font and desktop backend dependencies. Meson uses an installed `md4c` library when available or downloads [a pinned `md4c` release](../subprojects/md4c.wrap). On macOS, Meson also searches the Homebrew `libarchive` prefix, and AppKit renders built-in icons, SVG icon packs, and SVG previews up to 4096 pixels per side when `librsvg-2.0` and Cairo are absent. At runtime, Git network commands, theme downloads, and language features invoke `git`, `curl`, and language server executables from `PATH`.

When Tree-sitter progress callbacks are available, `wsap_editor` can interrupt an expensive incremental parse and fall back to the built-in lexer while you type. After 150 ms without edits, a worker parses a document snapshot and refreshes syntax highlighting and folds when the result matches the current document text.

Meson reports detected features during setup. `-Denabled_renderers` accepts a comma-separated list from `auto`, `cpu`, `metal`, and `vulkan`; `auto` must stand alone. The default `auto` selects Metal on macOS, probes Vulkan on Linux when its build dependencies are available, and always includes the CPU renderer. An explicit GPU selection, such as `-Denabled_renderers=metal` or `-Denabled_renderers=metal,cpu`, also includes the CPU renderer; pass `-Denabled_renderers=cpu` for a CPU-only build. `metal` is available only on macOS, and `vulkan` is available only on Linux. Tests and source-tree asset paths default to enabled, and archive tests require the `zip`, `unzip`, and `tar` commands.

## Launch options and environment

```sh
build/src/app/wsap_editor [OPTIONS] [FILE[:LINE[:COL]]...]
build/src/app/wsap_editor --dir . src/ui/chrome.c:24
```

| Option or variable | Behavior |
|---|---|
| `--version` | Prints the version and exits without opening a window |
| `--dir PATH` | Opens a workspace folder for project search, Git, tasks, and debugger configuration |
| `FILE[:LINE[:COL]]` | Opens a file at an optional 1-based line and column |
| `--width N`, `--height N` | Sets initial window size (values below 320 or 240 revert to 1280 or 800) |
| `--csd`, `--ssd` | Requests client-side or server-side decorations for this launch (last flag overrides the saved preference) |
| `--vsync`, `--no-vsync` | Overrides the saved VSync preference for this launch |
| `--debug-socket PATH` | Starts the toolkit inspector on a local Unix socket inside a private directory |
| `WSAP_EDITOR_CPU=1` | Forces CPU rendering without rebuilding |
| `WSAP_DEBUG_GPU=1` | Prints the selected renderer on startup |
| `WSAP_NO_SESSION=1` | Disables workspace session restoration and saving |

## Rendering and window decorations

On Vulkan surfaces that require an extra swapchain image for `MAILBOX`, `wsap_editor` prefers `FIFO` when the swapchain can still switch to `IMMEDIATE` for unpaced frames. At 5120 × 2880 pixels, one fewer 32-bit image saves 56.25 MiB before driver alignment. With VSync enabled, input arriving within a single refresh interval can share a frame.

On Linux, Vulkan builds install a [Mesa profile](../assets/70-wsap-editor.conf) in `<datadir>/drirc.d`. When Mesa reads that directory, its RADV driver places `wsap_editor` command and upload buffers in system memory. This configuration reduces CPU stalls between keystrokes on discrete Radeon GPUs. For a local build outside the Mesa search path, run `radv_cs_domain=gtt build/src/app/wsap_editor` to test the setting, and compare against the driver default with `radv_cs_domain=auto`.

`wsap_editor` requests client-side decorations by default. To change future launches, open "Settings → Appearance → Server-side decorations" and save the settings. The compositor decides which decoration mode applies. On Wayland, floating client-decorated windows use rounded corners, whereas maximized, tiled, and fullscreen windows use square corners. The title bar switches to a compact menu when horizontal space is limited.
