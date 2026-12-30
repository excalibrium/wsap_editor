# Local workflows

This guide covers file editing, search, Git, splits, docks, terminals, previews, and configuration workflows in `wsap_editor`.

## Files, search, and editing

| Shortcut (macOS / Linux and Windows) | Action |
|---|---|
| `Cmd+F` / `Ctrl+F` | Focus Find in the active pane |
| `Cmd+Shift+F` / `Ctrl+Shift+F` | Focus the project search query in Search |
| `Cmd+P` / `Ctrl+P` | Open File Finder |
| `Cmd+T` / `Ctrl+T` | Open Project Symbols |
| `Cmd+Option+P` / `Ctrl+Alt+P` | Toggle "Preview" in File Finder, Project Symbols, Outline, and References |
| `Cmd+N` / `Ctrl+N` | Create an untitled editor tab |
| `Cmd+S` / `Ctrl+S` | Save the active document |

In "Files", scroll horizontally with a trackpad, `Shift`+wheel, or the bottom scrollbar to read long file names; the file tree preserves its scroll position on refresh. In document views, pan in both directions with a touchpad or scroll horizontally with `Shift`+wheel. Soft wrap aligns text at the left edge, and thin overlay scrollbars expand when the pointer approaches them.

Each editor pane retains its own Find query, replacement, and search options. Project Search opens on the left by default, and the shortcut follows the panel if you move the panel. In File Finder and Project Symbols, navigate with the arrow keys, press `Enter` to open a result, or press `Escape` to cancel.

Typing either side of `()`, `[]`, `{}`, `<>`, a single or double quote, or a backtick wraps selected text. Each selection remains inside its pair for nested wrapping, and Undo removes one layer across all selections.

Pressing `Enter` preserves indentation, adds one level after an opening bracket, after `:` in Python and YAML, and after block openers such as `then` and `do` in shell scripts and Lua, and dedents one level after `return`, `pass`, `break`, `continue`, and `raise` in Python or `;;` in shell scripts. Keywords that close a block or begin its next branch, such as `else:`, `fi`, and `end`, dedent as you type them. Pressing `Enter` between matching brackets moves the closing bracket onto its own line. "Editor: Newline Below", "Editor: Newline Above", and `o` and `O` in Vim mode apply the same indentation rules.

When saving a new untitled tab, a relative path resolves under the project root shown in "Save As", which records the project selected when the tab was created. Absolute paths save anywhere, and relative paths use the launch directory when no project is open. Save All saves dirty tabs including background tabs, prompts for each untitled file, and runs format-on-save when a language server is available; canceling stops saving the remaining tabs.

Open files without unsaved edits reload automatically via FSEvents on macOS, inotify on Linux, and periodic checks for standalone files. When an open buffer contains unsaved edits, `wsap_editor` preserves those edits and pauses autosave for that file; use "Save As" to retain both versions or "Save" to review the overwrite prompt.

## Git history, diffs, and blame

| Shortcut or limit | Behavior |
|---|---|
| `Cmd+'` / `Ctrl+'` | Toggle the inline diff at the caret |
| `Cmd+"` / `Ctrl+"` | Toggle all inline diffs in the file |
| `Cmd+click` / `Ctrl+click` | Open the source file at the clicked diff line |
| 8 MiB | Maximum file size shown in commit diffs before a notice replaces the file |
| 20,000 lines | Maximum file length for inline Git blame |

In "Git → History", click a commit or navigate with `Up`/`Down` and `Enter`, or click the button beside the branch name to open the commit graph. Both views display removed and added line counts (such as `-1104 +768`), with hover tooltips showing totals in narrow panes. Opening a commit displays its message and all changed files in a single read-only tab, where the arrow beside a file name collapses that file. Merge totals and diffs compare against the first parent.

Clicking a file in "Git → Changes" displays both versions side by side or in a single column with "Unified", a mode persisted for subsequent tabs. Move between changes with the arrow buttons or the next-change and previous-change commands, and use "Stage", "Unstage", and "Discard" on the marked change. Click an unchanged-line row to expand hidden lines. The diff tab follows edits, commits, and external file changes, and supports Find, copy, and Vim motions.

Clicking the colored gutter bar at the left edge of a changed line displays removed lines in red above the new lines with changed words highlighted; clicking the bar again hides the inline diff. Open inline diffs follow unsaved edits and display unstaged changes.

Inline Git blame follows unchanged lines during edits and clears author and commit attribution for new or modified lines until committed, including saved and staged changes. Undoing an edit restores the original attribution. In larger files, attribution updates in the background after a typing pause.

## Splits, docks, and sessions

| Shortcut (macOS / Linux and Windows) | Action |
|---|---|
| `Cmd+J` / `Ctrl+J` | Focus the selected bottom panel, or return to the active editor pane |
| `Ctrl+Tab`, `Ctrl+Shift+Tab` | Cycle tabs forward or backward in the active dock, terminal panel, or editor pane |
| `Cmd+Shift+[`, `Cmd+Shift+]` | Switch tabs on macOS |
| `Escape` (while dragging) | Restore starting split size or cancel dock snapping |
| `Ctrl` (while dragging) | Suppress dock edge snapping |

On macOS, "File", "Edit", "Selection", "View", "Go", "Debug", "Terminal", and "Help" appear in the system menu bar, while the application and "Window" menus retain their macOS commands.

Closing or moving the last tab removes the split. When no tabs remain, the workspace remains blank if a folder is open or displays "Welcome" otherwise. Drag a divider to resize a split or dock, or drag the bottom panel divider upward to expand the bottom panel to full workspace height. Splits preserve their proportions across window resizes and display scale changes.

`Ctrl+Tab` and `Ctrl+Shift+Tab` switch terminal sessions and restore the selected split in the Terminal panel, switch panels within the same dock in other tools, and cycle pane tabs in an editor pane (including a terminal placed inside an editor pane).

To float a tool or dock group, drag a tool tab out of the editor, drag the grip to move its whole group, double-click the tab or grip to toggle floating and docked states, or run commands such as "Float Search" and "Float Bottom Dock" in the command palette. To dock a floating window, drag the window to a highlighted edge guide on the left, right, top, or bottom, or drop the window onto a tab strip to join that group. Closing a floating window returns its tabs to the editor. On systems without global desktop coordinates, dock through double-click or a command such as "Dock Search".

Session restore preserves dock groups, active tabs, window sizes, available desktop positions, split layout, pinned tabs, selections, and scroll positions. Restoration skips missing files, untitled buffers, and running shells; save new documents before quitting. Run "Reset Dock Layout" in the command palette to restore default dock groups and sizes without closing open documents.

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

## Code intelligence and previews

Markdown, SVG, and CSV previews follow unsaved edits from the source tab and move with the tab when saved under a new name. In image previews, pan with a touchpad or by dragging, and zoom with the scroll wheel or by holding `Ctrl` or `Cmd` while scrolling vertically on a touchpad.

With a language server that supports call hierarchy, run "Call Hierarchy → Show Incoming Calls" and switch direction to inspect callees. Hover a symbol or call for its path, line, column, and nearby code (open buffers include unsaved edits), and click to jump to the marked line. For reference search navigation and picker controls, see [Find All References](find-references-behavior.md).

Click the gutter lightbulb, or press `Cmd+.` on macOS or `Ctrl+.` on Linux and Windows, to open code actions. A second popup displays a scrollable diff preview of lines that the selected action adds and removes in each file; press `Enter` to apply the action.

To configure a language server, open "Settings → Language & Tools → Language Servers" or click the server entry in the status bar; see [language servers](language-servers.md). To install local snippet archives, open "Extensions & Tooling → Install VSIX...", enter a local archive path, and run "Snippets: Insert Snippet..." from the command palette; see [local VSIX snippet support](vsix.md).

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

To install a color theme, open "Theme Selector → Search Themes on Web..." or run "Search Themes on Web..." in the command palette; see [color theme downloads](themes.md). To change file and folder icons, use "Settings → Appearance → Icon Pack" to install an icon pack or return to "Codicons (built-in)". UI controls retain the bundled [Microsoft Codicons](../assets/icons/NOTICE.md) and follow the active color theme.

## Configuration loading and action coverage

`wsap_editor` loads the platform keymap from the source tree when `dev_paths` is enabled, or from the installation directory. If neither file loads, `wsap_editor` uses the copy embedded in the executable. User bindings take precedence in all three cases.

`wsap_editor` watches `settings.json` and `keymap.json`. If a change cannot be parsed, `wsap_editor` preserves the last working configuration. The Settings and Keymap tabs refuse to overwrite unsaved JSON edits or a file that changed on disk; resolve conflicts in the JSON tab before saving from the controls.

The action registry maps 509 actions from the bundled Linux, macOS, and Windows Zed keymaps and adds 12 editor-specific actions, primarily for Vim keys. This count measures registration rather than behavioral equivalence with Zed or VS Code. The [local editor feature audit](feature-parity-audit.md) distinguishes verified workflows from partial implementations and exclusions.
