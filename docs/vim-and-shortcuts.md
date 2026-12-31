# Vim navigation and Zed shortcuts

## Vim mode

Enable "Settings → Editor → Vim Mode" and click "Save Settings". Press `Escape` to enter Normal mode; enter multi-key sequences such as `gd` sequentially.

Vim bindings follow Zed Vim mode. A numeric count before a key repeats the operation, and `.` repeats the last edit. Most commands operate on every active cursor.

| Keys | Action |
|---|---|
| `g.`, `gra` | Open code actions |
| `gd`, `gD`, `gy`, `gI`, `K` | Go to definition, declaration, type definition, or implementation, or show hover information |
| `gA`, `grr`, `grn`, `cd` | Find all references (`gA`, `grr`) or rename (`grn`, `cd`) |
| `gs`, `gS`, `gO` | Find a symbol in the file or in the project |
| `gf`, `gx` | Open the file or link under or after the cursor |
| `]d`, `[d`, `]c`, `[c`, `]m`, `[m` | Go to the next or previous diagnostic, Git change, or function |
| `do`, `dO`, `dp`, `du`, `dU` | Show the Git change, toggle its staged state, restore it, stage it, or unstage it |
| `Ctrl+O`, `Ctrl+I` | Move backward or forward through jump history, which includes commits, diffs, and the Git lists they were opened from (reopening closed files if needed) |
| `g;`, `g,`, `gi`, `gv` | Navigate past edit locations, insert at the last edit location, or reselect the previous selection |
| `*`, `#`, `n`, `N` | Search case-sensitively for the word under the cursor and repeat the search; `g*` and `g#` include partial matches, and `Escape` closes Find and clears highlights |
| `ys`, `cs`, `ds` | Add, change, or delete surrounding pairs such as `ysiw)`, `cs)]`, and `dst` |
| `gc`, `gcc`, `gb` | Toggle comments for a motion, line, or block |
| `gu`, `gU`, `g~`, `gR`, `cx`, `gq` | Change case, replace with register contents, exchange two regions, or rewrap text |
| `iw`, `ip`, `is`, `ii`, `if`, `ic`, `ia`, `it`, `ie`, … | Select inner text objects for a word, paragraph, sentence, indentation, function, class, argument, tag, or whole file; replace `i` with `a` to include surroundings |
| `gl`, `gL`, `ga` | Add a cursor at the next, previous, or every match |
| `v`, `V` | Select characters or whole lines; typing brackets or quotes wraps the selection |
| Visual `gA`, `I`, `A` | Insert at the end of each selected line, or at the start or end of the selection |
| Visual `u`, `U`, `~`, `o`, `J`, `p`, `P` | Change case, swap selection ends, join lines, or replace the selection |
| `y`, `d`, `c`, `x`, `p`, `P` | Copy, cut, and paste using the configured Vim style; copied text highlights briefly |
| `Ctrl+D`, `Ctrl+U`, `Ctrl+F`, `Ctrl+B`, `Ctrl+E`, `Ctrl+Y` | Scroll by half a page, a full page, or a single line; `zz`, `zt`, and `zb` reposition the cursor line |
| `Ctrl+A`, `Ctrl+X` | Increment or decrement the next number; prefix with `g` in Visual mode to increment progressively line by line |
| `Ctrl+W`, then `h`, `j`, `k`, `l`, `s`, `v`, `c`, `o` | Focus an adjacent pane, split the pane, close its tab, or close all other panes |
| `gt`, `gT`, `za`, `zc`, `zo`, `zM`, `zR` | Switch tabs, or fold and unfold regions |
| `:w`, `:q`, `:wq`, `:wqa`, `:sp`, `:vs`, `:tabnew`, `:42` | Save, close, split, open a tab, or jump to a line |

Selecting text in Normal mode with the mouse, `Shift` and an arrow key, or a command such as "Select Next" enters Visual mode, so `y`, `d`, and `c` act on the selection. In Visual mode, every caret shortcut (such as `Option+Right` or `End`) extends the selection. `Option+Up` and `Option+Down` (`Alt` on Linux and Windows) move the current or selected lines and keep them selected.

A collapsed section behaves as one line: `j`, `k`, and `w` pass over it, while `V`, `dd`, `yy`, and `Option+Up` or `Option+Down` include all of its lines. Jumping to a hidden line expands the section.

### Vim clipboard style

"Settings → Editor → Vim Style" selects how `y`, `d`, `c`, `x`, `p`, and `P` store and paste text:

- **Modern** (default): `y`, `d`, `c`, and `x` write to the system clipboard, and `p` pastes the current clipboard contents, including text copied from other applications. Pasting with `p` over a selection preserves the clipboard for repeated pastes.
- **Traditional**: `y`, `d`, `c`, `x`, `p`, and `P` use the unnamed Vim register shared across all tabs without reading or writing the system clipboard. Pasting with `p` over a selection stores the replaced text in the register, whereas `P` preserves the register.

`Escape` in Insert mode preserves all cursors, whereas `Escape` in Normal mode collapses to a single cursor. You can rebind Vim `Ctrl` shortcuts in the Keymap tab. On Linux and Windows, those bindings override default shortcuts such as `Ctrl+F` and `Ctrl+A` while focus is inside an editor with Vim mode enabled.

Marks, macros, named registers, block selection, Replace mode, and `:s` are not implemented.

## Zed shortcuts preset

"Settings → Editor → Zed Shortcuts" is an optional built-in preset that never reads external Zed configuration files. The preset adds `Cmd+Shift+H`, `Cmd+Shift+J`, `Cmd+Shift+K`, and `Cmd+Shift+L` to move focus to the pane on the left, below, above, or right, and maps `Shift+Enter` in the terminal to send `Escape` followed by a carriage return. When enabled, `Ctrl+Tab` and `Ctrl+Shift+Tab` cycle directly through the focused editor pane; when disabled, regular editor tabs retain the tab switcher.

When both Vim Mode and Zed Shortcuts are enabled, `Option+Escape` requests completions in Insert mode, and the `b` and `q` text objects target the nearest bracket or quote pair (for example, `dib` deletes bracket contents, `ciq` changes quoted text, and `csb]` replaces surrounding brackets with square brackets).
