# Find All References Behavior

This note documents how Visual Studio Code and Zed handle reference searches as of 2026-12-27, and specifies the contract implemented for `WSAP_ACT_EDITOR_FIND_ALL_REFERENCES` (`editor::FindAllReferences`) in `wsap_editor`.

**Verification scope:** Neither `code` nor `zed` is installed on this host, so the Visual Studio Code and Zed tables cite official documentation, configuration keys, and upstream GitHub issue records rather than local binaries.

## Visual Studio Code

Visual Studio Code exposes two distinct reference commands with different UI surfaces. Both commands keep the originating caret at the invocation position on empty or multi-result queries instead of silently jumping to the first match.

| Command | Default keybinding | Setting | Presentation |
|---|---|---|---|
| Find All References (`references-view.findReferences`) | `Shift+Alt+F12` | `references.preferredLocation` (defaults to `"peek"`; `"view"` opens the sidebar) | Persistent References tree in the Side Bar, grouped by file with line snippets |
| Go to References (`editor.action.goToReferences`) | `Shift+F12` | `editor.gotoLocation.multipleReferences` (defaults to `"peek"`; alternatives `"goto"` and `"gotoAndPeek"`) | Inline peek widget beneath the caret line with a result tree and code preview |
| Peek References (`editor.action.referenceSearch.trigger`) | `Shift+F12` (legacy command ID) | `editor.gotoLocation.multipleReferences` | Inline peek widget or References view depending on `references.preferredLocation` |

The response count determines navigation behavior as follows:

| Result count | Behavior under default settings | Caret movement on invoke |
|---|---|---|
| 0 references | Displays a `"No references found"` notice or runs `editor.gotoLocation.alternativeReferenceCommand` when configured | None; caret remains at invocation position |
| 1 reference | `references-view.findReferences` populates the References view without jumping; `editor.action.goToReferences` jumps directly regardless of `editor.gotoLocation.multipleReferences` | None for Find All References; jumps to the single match for Go to References |
| Multiple references | Opens the inline peek widget (`"peek"` default) or the persistent References view, grouped by file with line numbers and source snippets | None under `"peek"` or `"view"`; jumps immediately only when `editor.gotoLocation.multipleReferences` is `"goto"` or `"gotoAndPeek"` |

Keyboard navigation differs between the inline peek widget and the persistent References view:

| Key | Inline peek widget (`peekViewResult`) | Persistent References view (`references-view`) |
|---|---|---|
| `Up` / `Down` | Moves selection through results and updates the preview pane | Moves selection through grouped file and reference rows and previews matches |
| `Left` / `Right` | Navigates tree expansion where applicable | Collapses or expands grouped file entries |
| `Enter` | Opens the selected reference in the editor and closes the peek widget | Opens the selected reference in the editor and moves focus into the buffer |
| `Escape` | Closes the peek widget and restores focus to the originating caret | Returns focus to the active editor without discarding the result list |
| `F4` / `Shift+F4` | Not bound by default to peek cycling (`editor.gotoNextSymbolFromResult` cycles results after `"goto"`) | Jumps globally to the next or previous reference across files |
| `Ctrl+K F2` | Toggles focus between the result list and the preview editor | Not applicable |

## Zed

Zed exposes a single `editor::FindAllReferences` action that renders LSP reference responses in a multibuffer tab. Each match appears as an editable excerpt grouped by file, with `excerpt_context_lines` (default `2`) surrounding lines of source context.

| Aspect | Default behavior |
|---|---|
| Action name | `editor::FindAllReferences` |
| Keybinding | `alt-shift-f12` in default keymap, `shift-f12` in VS Code keymap, and `g A` or `g r r` in Vim mode |
| Fallback integration | `"go_to_definition_fallback": "find_all_references"` falls back to references when definition lookup returns no target |
| Context lines setting | `excerpt_context_lines` (default `2`) |

The response count determines multibuffer behavior as follows:

| Result count | Behavior | Caret movement in originating buffer |
|---|---|---|
| 0 references | Displays a notification or status message reporting no references | None; caret remains at invocation position |
| 1 reference | Opens a multibuffer tab displaying the single excerpt instead of jumping straight to the file (tracked in `zed-industries/zed#4796`) | Originating file buffer caret is unchanged |
| Multiple references | Opens a multibuffer tab grouping all matching excerpts by file | Originating file buffer caret is unchanged |

Inside a reference multibuffer, users move between excerpts with standard cursor movement keys or open the Outline Panel (`ctrl-shift-b` / `cmd-shift-b`) to jump across grouped sections. Running `editor::OpenExcerpts` jumps from the selected excerpt into the standalone file buffer, and `ctrl-w` / `cmd-w` closes the multibuffer tab. Pressing `Escape` leaves sub-modes or restores normal editor focus rather than deleting the multibuffer tab.

## Comparison and `wsap_editor` Contract

Prior to this change, `WSAP_ACT_EDITOR_FIND_ALL_REFERENCES` reused `lsp_location_cb`, which called `wsap_ide_open_file()` on `resp->locations[0]` and showed a toast reading `"<N> locations found (jumped to first)"`. That behavior contradicted both editors because neither Visual Studio Code's Find All References (`references-view.findReferences`) nor Zed's `editor::FindAllReferences` jumps to the first match by default.

| Result count | `wsap_editor` behavior (`WSAP_ACT_EDITOR_FIND_ALL_REFERENCES`) | Caret movement on invoke |
|---|---|---|
| LSP error | Shows toast `"LSP references request failed"` | None |
| 0 references (or no convertible file paths) | Shows toast `"No references found"` | None |
| 1 reference | Opens `WSAP_MODAL_REFERENCES` listing the single entry (`rel_path:line:col` and trimmed source-line snippet) | None until confirmed |
| Multiple references | Opens `WSAP_MODAL_REFERENCES` sorted by file path, line, and column, listing `rel_path:line:col` and trimmed source-line snippet | None until confirmed |

Keyboard and mouse controls in `WSAP_MODAL_REFERENCES` match the shared modal picker contract in `src/ui/modals.c`:

| Input | Action |
|---|---|
| Typing | Fuzzy-filters references by relative `path:line:col` or source-line snippet |
| `Up` / `Down` / `Ctrl+P` / `Ctrl+N` | Moves selection one row |
| `PageUp` / `PageDown` | Moves selection ten rows |
| `Ctrl+Home` / `Ctrl+End` | Jumps to the first or last visible row |
| `Enter` or row click | Closes the modal and opens the selected reference at its 1-based line and column |
| `Escape` | Closes the modal and restores focus to the active editor without moving the caret |

Snippets prefer open editor documents (including unsaved edits) before falling back to reading the file from disk, so line numbers stay aligned with active LSP buffers. Opening `WSAP_MODAL_REFERENCES` does not overwrite `ide->last_picker_kind`, so reopening the last picker continues to target user-invoked fuzzy pickers such as Command Palette or File Finder.

## References

- Visual Studio Code Editing Evolved documentation (`code.visualstudio.com/docs/editor/editingevolved`)
- Visual Studio Code configuration schema: `editor.gotoLocation.multipleReferences` and `references.preferredLocation`
- Zed Multibuffers documentation (`zed.dev/docs/multibuffers`) and key-binding reference (`zed.dev/docs/key-bindings`)
- Zed GitHub issue `zed-industries/zed#4796` ("Go to reference when there's only one")
