# Local VSIX snippet support

`wsap_editor` imports declarative snippets from local `.vsix` files without executing extension code or extracting archive entries to disk.

## Install and insert a snippet

Verify the archive license before installing a `.vsix` file: obtaining an archive does not grant permission to use or redistribute its contents.

Open "Extensions & Tooling → Install VSIX..." and enter a `.vsix` file path. Open an editor tab, run "Snippets: Insert Snippet..." from the command palette, and press `Enter` on a result. `Tab` and `Shift+Tab` move between placeholders, and `Escape`, undo, or redo ends snippet mode.

Local VSIX import requires archive support in your build. Color themes ([color theme downloads](themes.md)) and icon packs are installed separately.

## Supported manifest and snippet fields

| Field | Behavior |
|---|---|
| `contributes.snippets` | Array of `{ "language": "<id>", "path": "<relative json>" }` entries in `package.json` |
| `prefix` | String or array of strings (stores one snippet entry per distinct nonempty prefix) |
| `body` | String or array of lines joined with `\n` |
| `description` | Optional text shown beside the snippet in the picker |
| `scope` | Optional comma-separated language list or array overriding the contributed language for filtering |

Each declared snippet path resolves relative to the directory containing `package.json` (`extension/` in a standard VSIX layout, or the archive root as a fallback). Snippet JSON files allow comments and trailing commas. Other manifest contributions—such as themes, icon themes, languages, grammars, commands, and activation events—are ignored.

## Size limits and safety

| Limit | Value |
|---|---|
| Maximum VSIX file size | 64 MiB |
| Maximum archive entries inspected | 4,096 |
| Maximum `package.json` size | 1 MiB |
| Maximum snippet file size | 1 MiB |
| Maximum declared snippet files | 64 |
| Maximum snippets stored per installation | 512 |
| Maximum expanded snippet size | 64 KiB |
| Maximum tabstops per snippet | 128 |
| Maximum stored snippets file size | 4 MiB |

Only `package.json` and declared snippet files are read from a `.vsix` ZIP archive. Unsafe archive paths (absolute paths, `..` segments, or backslashes), non-regular entries, and malformed snippet entries are skipped with warnings.

## Storage

`wsap_editor` stores installed snippets in `$XDG_DATA_HOME/wsap_editor/snippets/installed.json` (falling back to `~/.local/share/wsap_editor/snippets/installed.json`). Reinstalling a `.vsix` archive with the same `publisher.name` ID replaces previous entries for that extension and preserves entries from other extensions. If the existing snippet store is unreadable or malformed, or if the updated store would exceed 4 MiB, installation fails and leaves existing snippets unchanged.

## Language filtering and expansion

The snippet picker filters snippets by the active document language: a snippet with a nonempty `scope` matches when any scope token matches the language ID or an alias, and otherwise the `contributes.snippets.language` value must match. Plain-text editors display every installed snippet.

Snippet expansion supports numbered tabstops (`$1`, `${1}`, `$0`), placeholders (`${1:default}`), choices (`${1|one,two|}`), backslash escapes (`\$`, `\}`, `\\`, `\,`, `\|`), `$$` as a literal dollar sign, and the variables `TM_FILENAME`, `TM_FILENAME_BASE`, `TM_FILEPATH`, `TM_DIRECTORY`, `TM_LINE_NUMBER`, `TM_LINE_INDEX`, `TM_SELECTED_TEXT`, and `TM_CURRENT_LINE`. Every line after the first inherits the active line's leading whitespace. When a snippet body does not declare tabstop `0` and has fewer than 128 tabstops, expansion appends a final tabstop at the end.

## Unsupported features

Mirrored tabstops are not synchronized between occurrences. Variable transforms, shell-like variable defaults beyond `${NAME:default}`, file templates, regex transforms, and built-in global snippets are not supported. Multi-cursor insertion applies tabstop navigation to the primary cursor only. `wsap_editor` reloads installed snippets from disk each time the snippet picker opens rather than watching the file in the background.
