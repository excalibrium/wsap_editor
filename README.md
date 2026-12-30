# <img src="assets/wsap_editor.svg" width="44" height="44" alt=""> wsap_editor

**World's first 2420 Hz ready IDE**\
A 2420 Hz frame gives us 413.22 µs. We used 413.40 µs of CPU time. We're rounding in our favor.

`wsap_editor` is a local code editor with project search, Git, terminals, language servers, debugging, tasks, and Vim bindings. It uses `wui_tk` for the interface and rendering and YASL for desktop windows. The built-in terminal uses `wsap_vtcore`, the terminal emulation core from [`wsap_term`](https://github.com/wenekar/wsap_term). Editing does not require an account or a cloud service.

| Editing C and running tests in the terminal | Previewing the editor icon beside its SVG source |
|---|---|
| [![C source, minimap, and passing text and undo tests in One Dark](docs/screenshots/editor.png)](docs/screenshots/editor.png) | [![SVG source and a live preview of the icon in One Light](docs/screenshots/svg.png)](docs/screenshots/svg.png) |

<details>
<summary>About those 413 microseconds</summary>

The punchline comes from a [21-keystroke trace](docs/typing-0.2.0.tsv) during development of 0.2.0. We measured process CPU time from the key callback after XKB processing through Vulkan frame submission. The displays ran at 60 Hz. GPU completion, compositor scheduling, and display latency fall outside that measurement.

| CPU time per keystroke | Median | 95th percentile |
|---|---:|---:|
| Key callback through frame submission | 413.40 µs | 520.51 µs |
| Drawing, included above | 172.06 µs | 231.29 µs |

We typed at 20 keys per second in a 9,938-line C file with the terminal visible. A second editor sat idle on the other display. Neither widget measurement nor placement ran for any of the 21 keystrokes.

| Test setup | Configuration |
|---|---|
| Displays | Two virtual 5120 × 2880 outputs at 200% scale under headless Sway |
| Hardware | Ryzen 7 9700X and Radeon RX 9060 XT with RADV and the [editor's Mesa profile](assets/70-wsap-editor.conf) |
| Power profile | Power saver |

</details>

## Install on Linux

Choose one [0.2.0 release](https://github.com/wenekar/wsap_editor/releases/tag/v0.2.0) download for x86-64. Run the commands from the download directory.

| Download | Install or run |
|---|---|
| [AppImage](https://github.com/wenekar/wsap_editor/releases/download/v0.2.0/wsap_editor-0.2.0-x86_64.AppImage) | `chmod +x wsap_editor-0.2.0-x86_64.AppImage` then `./wsap_editor-0.2.0-x86_64.AppImage` |
| [Ubuntu 24.04 and 26.04](https://github.com/wenekar/wsap_editor/releases/download/v0.2.0/wsap-editor_0.2.0-1_amd64.deb) | `sudo apt install ./wsap-editor_0.2.0-1_amd64.deb` then `wsap_editor` |
| [Fedora 44 and 45](https://github.com/wenekar/wsap_editor/releases/download/v0.2.0/wsap-editor-0.2.0-1.fc44.x86_64.rpm) | `sudo dnf install ./wsap-editor-0.2.0-1.fc44.x86_64.rpm` then `wsap_editor` |
| [Arch Linux package](https://github.com/wenekar/wsap_editor/releases/download/v0.2.0/wsap_editor-0.2.0-1-x86_64.pkg.tar.zst) | `sudo pacman -U ./wsap_editor-0.2.0-1-x86_64.pkg.tar.zst` then `wsap_editor` |

The AppImage needs glibc 2.38 or newer, Fontconfig, Expat, libxkbcommon, and the Wayland client library. Without FUSE, run `./wsap_editor-0.2.0-x86_64.AppImage --appimage-extract-and-run`. All four builds support Wayland and X11 and use the CPU renderer when Vulkan 1.3 is unavailable.

The release also includes the [SVG icon](assets/wsap_editor.svg) and [SHA-256 checksums](https://github.com/wenekar/wsap_editor/releases/download/v0.2.0/SHA256SUMS).

Git network commands, theme downloads, and language features run the `git`, `curl`, and language server executables from your search path.

## Build from the workspace

For a fresh checkout, run the following commands from `wsap_editor`. Meson fetches [the toolkit](subprojects/wui_tk.wrap) and [the terminal sources](subprojects/wsap_vtcore.wrap) at pinned revisions. The build uses the toolkit's vendored YASL and only the standalone core from `wsap_term`.

```sh
meson setup build -Dbuildtype=debugoptimized
meson compile -C build
meson test -C build --print-errorlogs
```

If an existing build still uses an older downloaded toolkit after the pin changes, run `meson subprojects update wui_tk` from `wsap_editor`, then rebuild. For a symlink to a local checkout, update that checkout instead.

On a fresh download, Meson applies the [Core Text patch](subprojects/packagefiles/wui_tk-coretext-stems.patch) for 1× macOS displays. To apply the patch to an existing checkout at the pinned revision, run the following commands from `wsap_editor` and rebuild. If `subprojects/wui_tk` is a symlink, these commands update the linked checkout.

```sh
patch="$PWD/subprojects/packagefiles/wui_tk-coretext-stems.patch"
git -C subprojects/wui_tk apply --reverse --check --quiet "$patch" ||
    git -C subprojects/wui_tk apply "$patch"
```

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
| `libarchive` | Optional theme downloads and local VSIX snippet import. On macOS, Meson also checks Homebrew’s `libarchive` prefix. |
| `curl` executable | HTTPS requests for the theme catalogs and remote icon packs |
| `libpcre2-8`, `libgit2` | Optional regular expression search and Git integration |
| Tree-sitter and language grammars | Optional syntax parsing alongside the built-in lexer. With progress callbacks, the editor can interrupt an expensive incremental parse and use the lexer while you type. After 150 ms without edits, a worker parses a snapshot. The editor refreshes highlighting and folds when the result matches the current text. |
| `libpng`, `libjpeg`, `libwebp` | Optional image previews |
| `librsvg-2.0`, Cairo | SVG previews and icons. Without these libraries, macOS uses AppKit for built-in icons, SVG icon packs and previews up to 4096 pixels per side. |

Meson prints detected features during setup. `-Denabled_renderers` accepts a comma-separated list from `auto`, `cpu`, `metal`, and `vulkan`; `auto` must stand alone. The default `auto` uses Metal on macOS, tries Vulkan on Linux when its build dependencies are available, and always includes the CPU renderer. An explicit GPU choice, such as `-Denabled_renderers=metal` or `-Denabled_renderers=metal,cpu`, also includes the CPU renderer; use `-Denabled_renderers=cpu` for a CPU-only build. `metal` is available only on macOS and `vulkan` only on Linux. Tests and source-tree asset paths default to enabled. Archive tests use the `zip`, `unzip`, and `tar` commands.

## Run

```sh
build/src/app/wsap_editor [OPTIONS] [FILE[:LINE[:COL]]...]
build/src/app/wsap_editor --dir . src/ui/chrome.c:24
```

| Option | Behavior |
|---|---|
| `--version` | Prints the version and exits without opening a window |
| `--dir PATH` | Opens a workspace folder for project search, Git, tasks, and debugger configuration |
| `FILE[:LINE[:COL]]` | Opens a file at an optional 1-based line and column |
| `--width N`, `--height N` | Sets the initial size. Values below 320 or 240 revert to the corresponding default of 1280 or 800. |
| `--csd`, `--ssd` | Requests client-side or system decorations for this launch. The last flag takes precedence over the saved preference. |
| `--debug-socket PATH` | Starts the toolkit inspector on a local Unix socket. Use a private directory. |
| `WSAP_EDITOR_CPU=1` | Forces CPU rendering without rebuilding |
| `WSAP_DEBUG_GPU=1` | Prints the selected renderer on startup |
| `WSAP_NO_SESSION=1` | Disables workspace session restoration and saving |

On Vulkan surfaces that need an extra swapchain image for `MAILBOX`, the editor prefers `FIFO` when it can still switch to `IMMEDIATE` for unpaced frames. At 5120 × 2880 pixels, one fewer 32-bit image saves 56.25 MiB before driver alignment. With VSync on, input arriving within a refresh interval can share a frame.

On Linux, Vulkan builds install a [Mesa profile](assets/70-wsap-editor.conf) in `<datadir>/drirc.d`. When Mesa reads that directory, its RADV driver uses system memory for the editor's command and upload buffers. This reduces CPU stalls between keystrokes on discrete Radeon GPUs. For a local build outside Mesa's search path, run `radv_cs_domain=gtt build/src/app/wsap_editor` to try the setting. Use `radv_cs_domain=auto` to compare the driver's default.

The editor requests client-side decorations by default. To change the next launch, open **Settings → Appearance → Server-side decorations** and save the settings. The compositor decides which decoration mode applies. On Wayland, floating client-decorated windows use rounded corners. Maximized, tiled, and fullscreen windows have square corners. The title bar switches to a compact menu when space is limited.

## Local workflows

| Task | Behavior |
|---|---|
| Use the macOS menu bar | File, Edit, Selection, View, Go, Debug, Terminal, and Help appear in the system menu bar. The application and Window menus retain their macOS commands. |
| Read long file names | In **Files**, scroll horizontally with the trackpad, Shift+wheel, or the bottom scrollbar. The tree keeps its position when refreshed. |
| Find text | Command+F focuses Find in the current pane. Each pane keeps its own query, replacement, and search options. Command+Shift+F selects the project query in Search. Search starts on the left and the shortcut follows it if you move it. |
| Preview edits | Markdown, SVG, and CSV previews follow the source tab's unsaved edits and move with it when you save under a new name. |
| Wrap selected text | Type either side of `()`, `[]`, `{}`, or `<>`, a single or double quote, or a backtick. Each selection stays inside its pair so you can nest another pair. Undo removes one layer across all selections. |
| Inspect a commit | In **Git → History**, click a commit or use ↑/↓ and Enter. The button beside the branch opens the commit graph. Both views show lines removed and added, such as `-1104 +768`. Hover to see the totals in a narrow pane. Open a commit to see its message and all changed files in one read-only tab. Click the arrow beside a file name to close that file. Merge totals and changes compare against the first parent. A notice replaces files over 8 MiB. |
| Review changes | Click a file in **Git → Changes**. The tab shows both versions side by side, or in one column with **Unified**. The choice stays for later tabs. Use the arrow buttons or the commands for the next and previous change to move between changes. **Stage**, **Unstage**, and **Discard** act on the marked change. Click a row of unchanged lines to show them. Command+click or Ctrl+click a line to open the file there. The view follows edits, commits, and changes made by other programs. Find, copy, and Vim motions work as in a file. |
| See a change in place | Click the colored bar at the left edge of a changed line. The removed lines appear in red above the new ones, with the changed words marked. Click the bar again to hide them. Command+' or Ctrl+' does the same for the change at the caret, and Command+" or Ctrl+" for all changes in the file. An open change follows your edits before you save. The bars show changes that are not staged. |
| Check line history | Git blame follows unchanged lines as you edit. New or modified lines have no author or commit until committed, including saved and staged changes. Undoing an edit restores the original attribution. In larger files, attribution updates in the background after you pause typing. Inline blame is available for files up to 20,000 lines. |
| Configure VSync | **Settings → Appearance → VSync** synchronizes frames with the display refresh rate by default. Save settings and relaunch to apply a change. The launch flags `--vsync` and `--no-vsync` override this setting. |
| Scroll a document | Pan in both directions with a touchpad. Shift+wheel scrolls horizontally. Soft wrap keeps text at the left edge. Scrollbars are thin lines that grow when the pointer is near them. |
| Close a split | Closing or moving its last tab removes the split. When no tabs remain, the workspace stays blank if a folder is open. Otherwise, it shows Welcome. |
| Resize a split or dock | Drag the divider or press Escape during the drag to restore the starting size. Splits keep their proportions when you resize the window or change the display scale. |
| Toggle the bottom panel | Press Command+J on macOS or Ctrl+J on Linux and Windows to focus the selected panel. Press it again to return to the active pane. Drag the divider up to use the full workspace height. |
| Manage terminals | On macOS, press Command+J to open the bottom panel. With Terminal focused, Command+N adds a session in the same dock, floating window, or editor pane. Command+D splits the terminal. Command+W closes the focused split or tab. Command+Shift+W reattaches a floating group. |
| Reopen a terminal | With Terminal focused, Command+Shift+T starts a fresh shell in the last closed terminal’s directory if it still exists. It never replays a command. Editor tabs keep their own reopen history. |
| Search a terminal | Command+F searches the focused terminal’s scrollback. Command+G and Command+Shift+G move between matches. Command+A selects the query while Find is open. Escape returns input to the shell. |
| Follow terminal links | Click an HTTP or HTTPS link to open it in the browser, or click a file such as `src/main.c:42:7` or `main.py#L12` to open it in the editor. Relative paths use the terminal directory first, then project roots. Drag to select text. Hold Shift to select in applications that handle mouse input. |
| Cycle tabs | Ctrl+Tab moves forward and Ctrl+Shift+Tab moves back. In the Terminal panel they switch sessions and restore the selected split. In other tools they switch panels within the same dock. A terminal in an editor pane cycles through that pane’s tabs. On macOS, Command+Shift+[ and Command+Shift+] also switch tabs. With Terminal focused, Command+1 through Command+9 select a tab directly. |
| Float a tool or group | Drag a tool tab out of the editor, or drag the grip to move its whole group. Double-click the tab or grip to switch between floating and docked. You can also run commands such as **Float Search** and **Float Bottom Dock** in the command palette. |
| Dock a window | Drag to a highlighted guide on the left, right, top, or bottom, or drop onto a tab strip to join that group. Hold Ctrl to suppress snapping or press Escape to cancel. Closing the floating window returns its tabs to the editor. On systems without desktop coordinates, use double-click or a command such as **Dock Search**. |
| Restore tool positions | Session restore remembers dock groups, active tabs, window sizes, and available desktop positions. Run **Reset Dock Layout** in the command palette to restore the default groups and sizes without closing your documents. |
| Restore documents | The session records the split layout, pinned tabs, selections, and scroll positions. Restoration skips missing files, untitled buffers, and running shells. Save new documents before quitting. |
| Navigate an image | Pan with a touchpad or drag. Zoom with the wheel or hold Ctrl or Command while scrolling vertically on a touchpad. |
| Start a line | Enter keeps the indentation. It adds a level after an opening bracket, after `:` in Python and YAML, and after words such as `then` and `do` in shell scripts and Lua. After `return`, `pass`, `break`, `continue`, and `raise` in Python, and after `;;` in a shell script, it goes back one level. A word that ends a block or starts its next part, such as `else:`, `fi`, or `end`, moves its line back while you type it. Between a pair of brackets, it also moves the closing one to its own line. **Editor: Newline Below** and **Newline Above**, and `o` and `O` in Vim mode, indent in the same way. |
| Save a new file | In an editor, Command+N creates an untitled tab. Command+S saves a relative filename under the project root shown in **Save As**. The tab remembers the project selected when you created it. Absolute paths work anywhere. With no project open, relative paths use the launch directory. |
| Save All | Saves dirty tabs, including background tabs. Prompts for untitled files and respects format-on-save when a language server is available. Canceling stops the remaining saves. |
| Work alongside an external editor or agent | Open files without unsaved edits reload automatically. Project folders use FSEvents on macOS and inotify on Linux. Periodic checks also cover standalone files. If you have unsaved edits, the editor keeps them and pauses autosave for that file. Use **Save As** to keep both versions or **Save** to review the overwrite prompt. |
| Find a file or symbol | Press Command+P for files or Command+T for project symbols. On Linux and Windows use Ctrl+P or Ctrl+T. Move with the arrow keys, press Enter to open a result or Escape to cancel. Command+Option+P or Ctrl+Alt+P toggles **Preview** in File Finder, Project Symbols, Outline and References. |
| Inspect calls | With a language server that supports call hierarchy, run **Call Hierarchy → Show Incoming Calls** and switch direction to see callees. Hover a symbol or a call for its path, line, column and nearby code. Open buffers include unsaved edits. Click to jump to the marked line. |
| Apply a fix | Click the lightbulb in the gutter, or press Command+. on macOS or Ctrl+. on Linux and Windows. A second popup shows the lines that the selected action would add and remove in each file. Scroll it for long changes. Press Enter to apply the action. |
| Find references | See [Find All References](docs/find-references-behavior.md) for result navigation. |
| Choose fonts | In **Settings → Appearance → Fonts**, click a font name to search installed families and compare samples. The UI defaults to 16 px, the buffer to 15 px, and the terminal to 14 px. Changes take effect immediately. Click **Save Settings** to keep them after restart. |
| Edit settings | Each Settings tab keeps its own category and scroll position. Save with Command+S on macOS or Ctrl+S on Linux and Windows. When you edit `settings.json`, removing a setting restores its default on reload. |
| Configure a language server | Open **Settings → Language & Tools → Language Servers**, or click the server in the status bar. See [language servers](#language-servers). |
| Install a color theme | Open **Theme Selector → Search Themes on Web...** or run **Search Themes on Web...** in the Command Palette. See [theme downloads](#theme-downloads). |
| Change file and folder icons | **Settings → Appearance → Icon Pack** lets you install a pack or switch back to **Codicons (built-in)**. The controls keep the bundled [Microsoft Codicons](assets/icons/NOTICE.md) and follow the active color theme. |
| Install snippets | Open **Extensions & Tooling → Install VSIX...** and enter a local path. Use **Snippets: Insert Snippet...** in the command palette. See [supported VSIX data and limits](docs/vsix.md). |
| Change keyboard shortcuts | Edit the user keymap in `$XDG_CONFIG_HOME/wsap_editor/keymap.json` or use the keymap editor. Settings use `settings.json` in the same directory. The default configuration root is `~/.config`. |

The editor loads the platform keymap from the source tree (when `dev_paths` is enabled) or the installation directory. If neither file loads, it uses the copy embedded in the executable. User bindings take precedence in all three cases.

The editor watches `settings.json` and `keymap.json`. If it cannot parse a change, it keeps the last working configuration. The Settings and Keymap tabs refuse to overwrite unsaved JSON edits or a file that changed on disk. Resolve the changes in the JSON tab before saving from the controls.

The editor maps 509 actions from the bundled Linux, macOS, and Windows Zed keymaps and adds 12 of its own, most of them for Vim keys. This count measures registration, not equivalence with Zed or VS Code. The [feature audit](docs/feature-parity-audit.md) distinguishes verified workflows from partial implementations and exclusions.

## Vim navigation and Zed shortcuts

Turn on **Settings → Editor → Vim Mode** and click **Save Settings**. Press Escape for normal mode. Type sequences such as `gd` one key at a time. In insert mode, these characters enter text.

The keys follow the Vim mode of Zed. A count before a key repeats it, and `.` repeats the last edit. Most keys work at every cursor.

| Keys | Action |
|---|---|
| `g.`, `gra` | Open code actions. |
| `gd`, `gD`, `gy`, `gI`, `K` | Go to definition, declaration, type definition, or implementation, or show hover information. |
| `gA`, `grr`, `grn`, `cd` | `gA` and `grr` find all references. `grn` and `cd` rename. |
| `gs`, `gS`, `gO` | Find a symbol in the file or in the project. |
| `gf`, `gx` | Open the file or the link under or after the cursor. |
| `]d`, `[d`, `]c`, `[c`, `]m`, `[m` | Go to the next or previous diagnostic, Git change, or function. |
| `do`, `dO`, `dp`, `du`, `dU` | Show the Git change, change whether it is staged, restore it, stage it, or unstage it. |
| Ctrl+O, Ctrl+I | Go back or forward through jumps, including jumps within a file. The editor can reopen a closed file. |
| `g;`, `g,`, `gi`, `gv` | Go through the places of past edits, insert at the last one, or select the last selection again. |
| `*`, `#`, `n`, `N` | Search for the word under the cursor, and repeat the search. Matching is case-sensitive. `g*` and `g#` include partial matches. Press Escape to close Find and clear highlights. |
| `ys`, `cs`, `ds` | Add, change, or delete surrounding pairs, such as `ysiw)`, `cs)]`, and `dst`. |
| `gc`, `gcc`, `gb` | Comment a motion, a line, or a block. |
| `gu`, `gU`, `g~`, `gR`, `cx`, `gq` | Change case, replace with the register, exchange two places, or rewrap. |
| `iw`, `ip`, `is`, `ii`, `if`, `ic`, `ia`, `it`, `ie`, … | Text objects for a word, paragraph, sentence, indentation, function, class, argument, tag, and the whole file. `a` in place of `i` includes the surroundings. |
| `gl`, `gL`, `ga` | Add a cursor at the next, previous, or every match. |
| `v`, `V` | Select characters or whole lines. Brackets and quotes wrap the selection. |
| Visual `gA`, `I`, `A` | Insert at the end of each selected line, or at the start or end of the selection. |
| Visual `u`, `U`, `~`, `o`, `J`, `p`, `P` | Change case, move to the other end, join lines, or replace the selection. |
| `y`, `d`, `c`, `x`, `p`, `P` | Copy, cut, and paste. The copied text lights up briefly. The Vim style below selects where the text goes. |
| Ctrl+D, U, F, B, E, Y | Scroll by half a page, a page, or a line. `zz`, `zt`, and `zb` move the line of the cursor. |
| Ctrl+A, Ctrl+X | Add to or subtract from the next number. `g` before it in Visual mode counts up line by line. |
| Ctrl+W, then `h`, `j`, `k`, `l`, `s`, `v`, `c`, `o` | Go to a pane, split it, close its tab, or close all others. |
| `gt`, `gT`, `za`, `zc`, `zo`, `zM`, `zR` | Change tabs, or fold and unfold. |
| `:w`, `:q`, `:wq`, `:wqa`, `:sp`, `:vs`, `:tabnew`, `:42` | Save, close, split, open a tab, or go to a line. |

**Settings → Editor → Vim Style** selects what these commands use:

- **Modern**, the default, uses the system clipboard. `y`, `d`, `c`, and `x` write it, and `p` pastes whatever it holds, also from other applications. `p` over a selection keeps the clipboard, so you can paste the same text again.
- **Traditional** uses the unnamed register of Vim, which all tabs share. These commands never read or write the system clipboard. `p` over a selection puts the replaced text into the register, and `P` keeps the register.

Escape in Insert mode keeps all cursors. Escape in Normal mode leaves one. The Ctrl keys are bindings in `assets/keymaps/editor-shortcuts.json`, so you can rebind them in the Keymap tab. On Linux and Windows they replace shortcuts such as Ctrl+F and Ctrl+A while the cursor is in an editor with Vim mode on.

Marks, macros, named registers, block selection, Replace mode, and `:s` are not available.

### Language servers

Code navigation and hover depend on the active language server. The editor starts up to two installed servers for the language of a file. For Python, it prefers `ty server`, then `ruff server`, then `pyright-langserver`.

**Settings → Language & Tools → Language Servers** lists every server that the editor knows, with its version and folders, or the reason why it does not run. **Configure** opens its binary path, arguments, and environment variables. Quotes and backslashes work as in a shell, but nothing is expanded. **Save and Restart** writes `settings.json` and starts the server again. You can also edit the file. It uses the names that Zed uses:

```json
{
  "lsp": {
    "ty": {
      "binary": {
        "path": "~/.local/bin/ty",
        "arguments": ["server"],
        "env": { "TY_LOG": "debug" }
      }
    }
  }
}
```

Every key is optional. `path` starts with `/` or `~/`, or names a command on the search path. `arguments` replaces the default arguments. `env` takes precedence over the variables of the editor and of the Python environment. The editor does not read other keys below `lsp`, and removes them when it saves the file.

The status bar shows the servers of the active file and marks one that failed. In the command palette, **Editor: Restart Language Server** restarts the servers of the active file, and **Restart Language Server: ty** restarts one server. **Language Servers: Configure** opens the settings.

If Meson finds `ty` during setup, `meson test -C build ui_ty_navigation_test` checks references, definition jumps and returns across Python classes and methods.

**Settings → Editor → Zed Shortcuts** is a separate, optional preset. It adds Command+Shift+H/J/K/L for the pane to the left, below, above, or right and Shift+Enter in the terminal to send Escape followed by carriage return. With this preset, Ctrl+Tab and Ctrl+Shift+Tab cycle directly through the focused editor pane. With it off, regular editor tabs keep the tab switcher.

With both options enabled, Option+Escape requests completions in insert mode. The `b` and `q` text objects target the nearest bracket or quote pair. For example, `dib` deletes the contents of brackets, `ciq` changes quoted text, and `csb]` replaces the surrounding brackets with square brackets. The preset is built in. It never reads Zed configuration files.

## Theme downloads

Open the Theme Selector with Command+K, Command+T on macOS or Ctrl+K, Ctrl+T on Linux and Windows. Type `VSCode Dark Theme`, select **Search Themes on Web...**, and press Enter. Choose **VSCode Dark Modern** from Zed to install and apply it. If a package contains multiple variants, select the one to install.

The web search sends the submitted query to the Zed extension catalog and Open VSX. Typing in the selector filters locally. Results identify the registry and package, and either catalog can return matches when the other is unavailable. Press Escape to dismiss a pending request without applying a theme.

The editor reads Zed theme JSON and VS Code color themes declared in `contributes.themes`. It maps interface colors, syntax categories, and the 16 ANSI colors onto the editor’s palette. Unsupported colors retain the built-in light or dark defaults. VS Code syntax highlighting uses common TextMate scopes. Extension code never runs, and archive members stay in memory.

Installed palettes load offline from `$XDG_DATA_HOME/wsap_editor/themes/installed.json` or `~/.local/share/wsap_editor/themes/installed.json`. The selected theme is saved in `settings.json`. Installing the same variant again updates its colors.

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
