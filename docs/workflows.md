# Local workflows

## Files, search, and editing

Click the search field in the title bar to open the picker. Choose Files, Recent, Find in Files, Symbols, Commands, or Commits. Commits appears when a Git repository is open. The arrows to the left of search and the mouse Back and Forward buttons revisit editor locations. The three layout buttons on the right toggle the primary sidebar, bottom panel, and secondary sidebar.

| Shortcut (macOS / Linux and Windows) | Action |
|---|---|
| `Ctrl+-` / `Alt+Left` | Go Back |
| `Ctrl+_` / `Alt+Right` | Go Forward |
| `Cmd+F` / `Ctrl+F` | Focus Find in the active pane |
| `Cmd+Shift+F` / `Ctrl+Shift+F` | Focus the project search query in Search |
| `Cmd+Shift+H` / `Ctrl+Shift+H` | Open project search with Replace visible |
| `Cmd+P` / `Ctrl+P` | Open File Finder. Enter returns to a live tab across splits or opens the selected file. |
| `Cmd+Enter` / `Ctrl+Enter` | Open the selected file to the right from Files or Recent. Save any edits first because each copy has its own buffer. |
| `Cmd+Shift+P` / `Ctrl+Shift+P` | Open the command palette |
| `Cmd+K`, `Cmd+D` / `Ctrl+K`, `Ctrl+D` | Move the newest selection to the next match and keep earlier selections |
| `Cmd+T` / `Ctrl+T` | Open Project Symbols |
| `Cmd+Option+P` / `Ctrl+Alt+P` | Toggle "Preview" in File Finder, Recent, Project Symbols, Outline, and References. The editor remembers the choice. |
| `Cmd+N` / `Ctrl+N` | Create an untitled document tab |
| `Cmd+S` / `Ctrl+S` | Save the active document |

An unsaved tab displays a dot in its close button. Hover over the dot or focus the button with the keyboard to reveal the close icon. Editing, saving, and undoing changes keep neighboring tabs in place.

In "Files", scroll horizontally with a touchpad, `Shift`+wheel, or the bottom scrollbar to read long file names; the file tree preserves its scroll position on refresh. In document views, pan in both directions with a touchpad or scroll horizontally with `Shift`+wheel. Soft wrap aligns text at the left edge, and thin overlay scrollbars expand when the pointer approaches a scrollbar.

Each editor pane retains its own Find query, replacement, and search options. Project Search opens on the left by default, and the shortcut follows the panel when moved to another dock. In File Finder and Project Symbols, navigate with the arrow keys, press `Enter` to open a result, or press `Escape` to cancel.

File Finder matches every word of the query against the file name and its folder, in any order: `user tasks` finds `backend/user/tasks.py`. Matches in the file name rank first.

| Query | Result |
|---|---|
| Empty | The files visited in this window come first. `Enter` returns to the previous file. |
| `tasks.py:12` or `tasks.py:12:5` | Opens the file at line 12, or at line 12 and column 5 |
| `web/new/page.ts` | The last row, "Create File", creates the file and its missing folders in the project of the active file |

A clock marks a closed file that you visited in this window. In a workspace with several folders, each path starts with the name of its folder.

| Task | How to use it |
|---|---|
| Revisit a file | Choose "File → Open Recent Files" or Recent in the picker. The picker lists up to 64 distinct paths from this window. It focuses a live tab across splits or restores the last visited selection and viewport for a closed file. |
| Search one directory | In Files, right-click a directory or a file inside it and choose "Search in Directory". Clear the directory above the query to search all roots again. Expand the filters for include and exclude globs. |
| Keep search results | In Search, press `Ctrl+Enter` on Linux and Windows or `Cmd+Enter` on macOS. You can also choose "Edit → Open Search Results in Editor Tab". The read-only tab retains the filtered matches while you run another search. Use the arrow keys to select a result, `Enter` to open it, and Back to return. |
| Find task markers | Choose "Edit → Find TODO and FIXME". The search matches uppercase whole words in the current scope, including unsaved edits. It requires PCRE2. Editing the preset query restores your earlier search options. |
| Match capitalization | In Find or project search, enable Preserve Case for a literal replacement. Replacing `red` with `blue` in a case-insensitive search changes `red`, `Red`, and `RED` to `blue`, `Blue`, and `BLUE`. Mixed case and non-ASCII text keep the replacement as typed. |
| Reorder lines | In Selection, choose "Sort Lines Ascending", "Sort Lines Descending", or "Remove Duplicate Lines". A single caret applies the command to the entire document. Each command takes one undo step. Sorting compares bytes. Removing duplicates keeps the first occurrence. |
| Copy a source reference | Choose "Copy File Location" on an editor tab for `path:line` or `path:first-last`. Right-click a problem or diagnostic for "Copy Message" or "Copy Location" (`path:line:column`). |

Project Search reports when it truncates results at 5,000 matches. Result tabs last until you close the tab or window. If a file has changed at a match, the editor goes to the recorded location, displays a warning, and leaves the selection empty.

Typing either side of `()`, `[]`, `{}`, `<>`, a single or double quote, or a backtick wraps selected text. Each selection remains inside its pair for nested wrapping, and Undo removes one layer across all selections.

Pressing `Enter` preserves indentation, adds one level after an opening bracket, after `:` in Python and YAML, and after block openers such as `then` and `do` in shell scripts and Lua, and dedents one level after `return`, `pass`, `break`, `continue`, and `raise` in Python or `;;` in shell scripts. Keywords that close a block or begin its next branch, such as `else:`, `fi`, and `end`, dedent when typed. Pressing `Enter` between matching brackets moves the closing bracket onto its own line. "Editor: Newline Below", "Editor: Newline Above", and `o` and `O` in Vim mode apply the same indentation rules.

When saving a new untitled document, a relative path resolves under the project root shown in "Save As", which records the project selected when the document was created. Absolute paths save anywhere, and relative paths use the launch directory when no project is open. Save All saves every dirty document, including background tabs, prompts for each untitled document, and runs format-on-save when a language server is available; canceling stops remaining saves.

Open files without unsaved edits reload automatically via FSEvents on macOS, inotify on Linux, and periodic checks for standalone files. When an open document contains unsaved edits, `wsap_editor` preserves those edits and pauses autosave for that document; use "Save As" to retain both versions or "Save" to review the overwrite prompt.

## Git history, diffs, and blame

| Shortcut (macOS / Linux and Windows) or limit | Behavior |
|---|---|
| `Ctrl+Shift+G` | Focus the Git panel |
| `Cmd+1` and `Cmd+2` / `Ctrl+1` and `Ctrl+2` | Switch between Changes and History while Git has focus |
| `Down` in the commit message | Move into the list of changes |
| `Space` in Changes | Stage or unstage the selected file |
| `Enter` in Changes or History | Open the selected diff |
| `Cmd+Option+C` / `Ctrl+Alt+C` in Changes | Copy the selected file path |
| `Cmd+'` / `Ctrl+'` | Toggle the inline diff at the caret |
| `Cmd+"` / `Ctrl+"` | Toggle all inline diffs in the file |
| `Cmd+click` / `Ctrl+click` | Open the source file at the clicked diff line |
| 200 commits | Maximum number of loaded entries in Git History |
| 8 MiB | Maximum file size shown in commit diffs before a notice replaces the file |
| 20,000 lines | Maximum file length for inline Git blame |

In Changes, use the branch button to switch branches and the arrow beside Commit for additional Git actions. Switching to History keeps the draft commit message. Use `Up` and `Down` to select a file, `Enter` to open the diff, or `Alt+Enter` on Linux and Windows to open the working file. Choose Unified or Split to set the layout for subsequent diff tabs. The arrow buttons navigate changes. The hunk buttons apply to the marked change. The file buttons apply to the entire file. Click an unchanged-line row to expand it. The diff tab follows edits, commits, and external file changes and supports Find, copy, and Vim motions.

To stage part of a change, place the caret on a changed line or select a contiguous range and choose **Stage Lines**. Open the staged diff and choose **Unstage Lines** to undo the selection in the index. The commands also appear as **Git: Stage Range** and **Git: Unstage Range**. Both leave the working file intact. If another program changes either version, review the refreshed diff before trying again.

| Layout | Which lines change in the index |
|---|---|
| Split | A row with text on both sides replaces the old line with the new line. A row with only one side adds or removes that line. |
| Unified | A selected `-` line removes the old text. A selected `+` line adds the new text. Select both for a replacement. |
| Either | The editor skips context, headers and missing-newline notices. A selection ending at column one of the next line excludes that line. |

In History, filter loaded commits by ID, author, subject, or message body. Use `Up`, `Down`, and `Enter` to open a commit, or choose "Copy Commit ID" to copy its full ID. "Show File History" follows the file through detected renames along the first parent of each commit. Use "Open Line Commit" on an attributed line to jump directly to its commit. Open the commit graph from the History toolbar.

History and the graph show removed and added line counts. Hover over a count in a narrow pane for the total. Each commit opens in a read-only tab with its message and all changed files. Click the arrow beside a file to collapse its diff. Merge totals and diffs compare against the first parent.

Clicking the colored gutter bar at the left edge of a changed line displays removed lines in red above the new lines with changed words highlighted. Clicking the bar again hides the inline diff. Open inline diffs follow unsaved edits and display unstaged changes.

Inline Git blame follows unchanged lines during edits and clears author and commit attribution for new or modified lines until committed, including saved and staged changes. Undoing an edit restores the original attribution. In larger files, attribution updates in the background after a typing pause.

## Splits, docks, and sessions

| Shortcut (macOS / Linux and Windows) | Action |
|---|---|
| `Ctrl+Alt+PageUp` and `Ctrl+Alt+PageDown` | Move the active tab to the previous or next editor split |
| `Cmd+J` / `Ctrl+J` | Focus the selected bottom panel, or return to the active editor pane |
| `Ctrl+Tab`, `Ctrl+Shift+Tab` | Open the tab switcher in the editor or cycle tabs in a dock or terminal |
| `Cmd+Shift+[` and `Cmd+Shift+]` / `Ctrl+PageUp` and `Ctrl+PageDown` | Switch directly to the previous or next tab |
| `Escape` (while dragging) | Restore starting split size or cancel dock snapping |
| `Ctrl` (while dragging) | Suppress dock edge snapping |

On macOS, "File", "Edit", "Selection", "View", "Go", "Debug", "Terminal", and "Help" appear in the system menu bar, while the application and "Window" menus retain their macOS commands.

Closing or moving the last tab removes the split. When all tabs close, the workspace remains empty if a directory is open or displays "Welcome" otherwise. Drag a divider to resize a split or dock, or drag the bottom panel divider upward to expand the bottom panel to full workspace height. Splits preserve their proportions across window resizes and display scale changes.

In the tab switcher, type part of a filename and press `Enter` to open the selected tab. Enable [Zed Shortcuts](vim-and-shortcuts.md#zed-shortcuts-preset) to cycle editor tabs directly with `Ctrl+Tab` and `Ctrl+Shift+Tab`. These shortcuts always cycle within the focused dock or terminal. Switching terminal sessions restores the selected split.

To float a tool or dock group, drag a tool tab out of the editor, drag the grip to move its whole group, double-click the tab or grip to toggle floating and docked states, or run commands such as "Float Search" and "Float Bottom Dock" in the command palette. To dock a floating window, drag the window to a highlighted edge guide on the left, right, top, or bottom, or drop the window onto a tab strip to join that group. Closing a floating window returns its tabs to the editor. On systems without global desktop coordinates, dock through double-click or a command such as "Dock Search".

Session restore preserves dock groups, active tabs, window sizes, available desktop positions, split layout, pinned tabs, selections, and scroll positions. Restoration skips missing files, untitled documents, and running shells; save new documents before quitting. Run "Reset Dock Layout" in the command palette to restore default dock groups and sizes without closing open documents.

## Terminals

| Shortcut (macOS, with Terminal focused) | Action |
|---|---|
| `Cmd+J` | Open or focus the bottom panel |
| `Cmd+N` | Add a terminal session in the same dock, floating window, or editor pane |
| `Cmd+D` | Split the focused terminal |
| `Cmd+W` | Close the focused terminal split or tab |
| `Cmd+Shift+W` | Reattach a floating terminal group |
| `Cmd+Shift+T` | Start a fresh shell in the last closed terminal directory |
| `Cmd+1` through `Cmd+9` | Select a terminal tab directly |
| `Cmd+F` | Search the focused terminal scrollback |
| `Cmd+G`, `Cmd+Shift+G` | Move to the next or previous search match |
| `Cmd+A` | Select the search query while Find is open |
| `Escape` | Return input from Find to the shell |

Reopening a terminal starts a fresh shell in the last closed terminal directory if that directory still exists, without replaying prior commands. Editor tabs maintain a separate history of closed tabs.

Click an HTTP or HTTPS link in terminal output to open the system browser, or click a file reference such as `src/main.c:42:7` or `main.py#L12` to open that location in the editor. Relative paths check the terminal working directory before project roots. Drag to select terminal text, or press and hold `Shift` while dragging to select text in applications that enable mouse reporting.

## Running and debugging Python

Open a saved Python file and use the Run or Debug button beside the breadcrumbs. The first run asks for permission to trust the containing project. Trust also allows project tasks and debug configurations to run. The editor saves changes to the active file before starting and stops if the file has a disk conflict.

| Command | Behavior |
|---|---|
| Python → Select Interpreter | Selects an environment for the active project root. Other roots retain their own settings. |
| Python → Run File | Runs the current script from its project root in a dedicated terminal. A repeat run replaces the previous terminal if the script has exited. |
| Python → Debug File | Launches the current script with [debugpy](https://github.com/microsoft/debugpy) in the selected environment. Install it in that environment before debugging. |
| Editor → Edit Breakpoint Condition | Stops at the current line when the expression evaluates to true. Clear the expression to stop unconditionally. |

Press `F9` to toggle a breakpoint before launch. Use `Shift+F9` to enter a log message. During a pause, select a stack frame to view its source, locals, and watch expressions. Expand a variable to inspect its children. The console evaluates expressions in the selected frame.

| Shortcut while paused (Linux and Windows) | Action |
|---|---|
| `F5` | Continue |
| `F10` | Step over |
| `F11` | Step into |
| `Shift+F11` | Step out |
| `Shift+F5` | Stop |

### Run pytest from the editor

Install [pytest](https://docs.pytest.org/en/stable/how-to/usage.html) in the selected project interpreter. Click the beaker beside the Python file's breadcrumbs to run that file. Each run saves the test file first. The Tests panel groups methods by class and shows the first failure. Select a result to jump to its source. The copy button copies the selected failure or skip message.

| Command | Scope |
|---|---|
| Python → Run Tests in File | All tests that pytest collects from the active file |
| Python → Run Test at Cursor | The function or method around the caret, including its decorators and all parameter values |
| Python → Rerun Failed Tests | The last run's failed case IDs, including their parameter values. The editor uses the original project even after you switch tabs. A collection error reruns the whole file. |
| Python → Stop Tests | Cancels the worker and keeps the results already reported |
| Python → Show Tests | Opens the results without starting a run |

### Python console

Open a Python file and press `Alt+Shift+E` to send the primary selection or current line to the Python panel. The editor runs the unsaved text. For example, select a function definition, run it, then run a call on a separate line. The panel displays the result. Use **Show Python Console** to start an interactive session without running the file.

| Control | Behavior |
|---|---|
| `Enter` | Runs a command or supplies a response to `input()`. Responses stay out of command history. |
| Up and Down | Recall single-line commands and return to the unfinished input. |
| `Ctrl+C` in the input | Copies a selection. With no selection, interrupts the running command. |
| Left and right arrows in the header | Switch between project and interpreter sessions. Each keeps its own variables and command history. |
| Clear Output | Clears visible output and preserves variables. |
| Close Console | Stops the selected interpreter and discards its session. |

The console requires project trust. It accepts up to 4 MiB per selection. Each window supports eight sessions, each with 32 single-line history entries and up to 1,024 output rows or 1 MiB of scrollback. Closing a project stops its consoles. The editor discards sessions on exit.

### Start a program or test in the debugger

Select "Debug → Choose Program or Test..." to list what the open folders can run. The entries for the active file come first.

| Project | Suggestions | Debugger |
|---|---|---|
| Python | The pytest test at the caret, the test file, and all tests, the Django development server, FastAPI with automatic reload, Flask, and the active file as a script or module | debugpy in the selected environment |
| Rust | Each binary of a Cargo package | `lldb-dap` or GDB 14 or later |
| C and C++ | The programs of configured Meson and CMake build folders, and the programs beside a Makefile | `lldb-dap` or GDB 14 or later |
| Go | The active package, its tests, the test at the caret, and other main packages | [Delve](https://github.com/go-delve/delve) |
| Zig and Swift | The programs in the build folder | `lldb-dap` or GDB 14 or later |

Press `Enter` to start an entry. The editor saves the active file, builds the program in a terminal, and starts the debugger after a successful build. The first start asks for permission to trust the folder. The output of a failed build stays open. "Debug → Stop" also cancels a build, and "Debug → Restart" repeats it.

Press `Ctrl+Enter`, or `Cmd+Enter` on macOS, to add the entry to `debug.json` and change its arguments or environment there. For an entry that is already in the file, the same shortcut opens it.

`F4` starts the first configuration in `debug.json`. In a project without configurations, it debugs the active Python file or opens this list for other files.

The "Attach" tab of the same dialog connects to a running process by its ID. Stopping the debugger then leaves the process running.

### Debug configurations

The editor reads `.wsap/debug.json` or `.zed/debug.json` in the project root and accepts the format of [Zed](https://zed.dev/docs/debugger). This example starts a Django development server and a program that needs a build:

```json
[
    {
        "label": "Django",
        "adapter": "Debugpy",
        "request": "launch",
        "program": "$ZED_WORKTREE_ROOT/manage.py",
        "args": ["runserver"],
        "django": true,
        "env": { "DJANGO_SETTINGS_MODULE": "mysite.settings.dev" }
    },
    {
        "label": "Server",
        "adapter": "CodeLLDB",
        "request": "launch",
        "build": { "command": "cargo", "args": ["build", "--bin", "server"] },
        "program": "$ZED_WORKTREE_ROOT/target/debug/server"
    }
]
```

Save changed files first, including `debug.json`: the editor reads it again for each start.

| Key | Behavior |
|---|---|
| `adapter` | `Debugpy`, `CodeLLDB`, `GDB`, or `Delve` selects the installed debugger. The editor uses `lldb-dap` for `CodeLLDB`. Any other value is the program of a debug adapter. |
| `adapterArgs` | Passes arguments to the adapter program. The editor then uses `adapter` as a program name. |
| `build` | Runs before each start: an object with `command` and `args`, or the label of a task in `.zed/tasks.json`. |
| `cwd` | Sets the working directory. The default is the project root. |
| `env` | Adds environment variables to those of the editor. `null` removes a variable. |

The debug adapter receives all other keys unchanged, such as `module` and `justMyCode` for debugpy. Strings can contain `$ZED_WORKTREE_ROOT`, `$ZED_FILE`, `$ZED_RELATIVE_FILE`, `$ZED_FILENAME`, `$ZED_STEM`, `$ZED_DIRNAME`, and `$ZED_RELATIVE_DIR`.

For Python, the debugger attaches to each process that the program starts, and breakpoints apply to all of them. The Django server therefore keeps its automatic reload: after a change, the debugger attaches to the new server process. If several processes stop, the next one appears when you continue the current one.

## Code intelligence and previews

Markdown, SVG, and CSV previews follow unsaved edits from the source tab and move with the tab when saved under a new name. In image previews, pan with a touchpad or by dragging, and zoom with the scroll wheel or by holding `Ctrl` or `Cmd` while scrolling vertically on a touchpad.

With a language server that supports call hierarchy, run "Call Hierarchy → Show Incoming Calls" and switch direction to inspect callees. Hover a symbol or call for its path, line, column, and nearby code (open documents include unsaved edits), and click to jump to the marked line. Reference search response behavior and picker controls follow [Find All References](find-references-behavior.md).

Press `F2` on a symbol, enter its new name, and press `Enter`. A rename confined to the active document takes effect in one undo step. When a rename touches other files, **Review Rename** opens a list of the affected files. Use the arrow keys to inspect each diff, switch between Unified and Split, or expand unchanged lines. Press `Esc` to cancel.

| Rename review | Behavior |
|---|---|
| Apply Rename | Opens previously closed files in background tabs. Each file has one undo step. Use Save All to write the changes to disk. |
| Conflicts | The editor rechecks every target before making the first change. A stale revision, external change, or conflicting buffer cancels the whole rename. |
| Scope | Text edits in the source file and open project folders. File operations and changes outside those folders require a separate workflow. |
| Limits | Up to 256 files with less than 128 MiB of combined original and proposed text |

Click the gutter lightbulb or press `Cmd+.` on macOS or `Ctrl+.` on Linux and Windows to open code actions. The preview shows which lines each action adds and removes. Extraction appears when the server supplies the corresponding edit. Press `Enter` to apply the selected action. Code actions can write files that are closed.

Configure language servers through "Settings → Language & Tools → Language Servers" or the status bar server entry ([language servers](language-servers.md)). Install local snippet archives through "Extensions & Tooling → Install VSIX..." and insert snippets via "Snippets: Insert Snippet..." in the command palette ([local VSIX snippet support](vsix.md)).

## Fonts, themes, icons, and keymaps

| Setting or file | Default or path |
|---|---|
| UI font size | 16 px |
| Buffer font size | 15 px |
| Terminal font size | 14 px |
| VSync | Enabled (synchronizes frames with the display refresh rate) |
| Settings file | `$XDG_CONFIG_HOME/wsap_editor/settings.json` (defaults to `~/.config/wsap_editor/settings.json`) |
| User keymap file | `$XDG_CONFIG_HOME/wsap_editor/keymap.json` (defaults to `~/.config/wsap_editor/keymap.json`) |

In "Settings → Appearance → Fonts", click a font name to search installed families and compare samples. Font changes apply immediately and persist after clicking "Save Settings". To change VSync, toggle "Settings → Appearance → VSync", save settings, and relaunch, or override per launch with `--vsync` and `--no-vsync`.

Each Settings tab preserves its category and scroll position; save with `Cmd+S` on macOS or `Ctrl+S` on Linux and Windows. Removing a key from `settings.json` restores its default on reload. Edit `$XDG_CONFIG_HOME/wsap_editor/keymap.json` or use the Keymap tab to customize keyboard shortcuts.

Install color themes through "Theme Selector → Search Themes on Web..." or "Search Themes on Web..." in the command palette ([color theme downloads](themes.md)). Change file and directory icons through "Settings → Appearance → Icon Pack", or return to "Codicons (built-in)". UI controls retain the bundled [Microsoft Codicons](../assets/icons/NOTICE.md) and follow the active color theme.

## Configuration loading and action coverage

`wsap_editor` loads the platform keymap from the source tree when `dev_paths` is enabled, or from the installation directory. If neither file loads, `wsap_editor` uses the copy embedded in the executable. User bindings take precedence in all three cases.

`wsap_editor` watches `settings.json` and `keymap.json`. If a change cannot be parsed, `wsap_editor` preserves the last working configuration. The Settings and Keymap tabs refuse to overwrite unsaved JSON edits or a file that changed on disk; resolve conflicts in the JSON tab before saving from the controls.

The [action generator](../tools/gen_actions.py) combines the bundled Linux, macOS, and Windows Zed keymaps with editor-specific commands. The [coverage test](../tests/ide/action_coverage_test.c) checks registration. The [feature audit](feature-parity-audit.md) identifies verified workflows, partial implementations, and exclusions.
