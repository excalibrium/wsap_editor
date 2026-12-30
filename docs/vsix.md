# Local VSIX snippet support

The snippet importer (`src/ide/snippets.c`) imports declarative snippets from local `.vsix` files without executing extension code or extracting archive entries to disk.

## Install and insert a snippet

Verify the archive license before installing a `.vsix` file: obtaining an archive does not grant permission to use or redistribute its contents.

Open "Extensions & Tooling → Install VSIX..." and enter a `.vsix` file path. Open an editor tab, run "Snippets: Insert Snippet..." from the command palette, and press `Enter` on a result. `Tab` and `Shift+Tab` move between placeholders, and `Escape`, undo, or redo ends snippet mode.

| Component | Role |
|---|---|
| `libarchive` (optional build dependency) | Reads `.vsix` archives |
| `yyjson` | Parses manifest, snippet, and persisted store JSON |
| [Color theme picker](themes.md) | Downloads Zed and Open VSX themes independently of snippets |
| Icon-pack installer | Installs local and remote icon themes independently of snippets |

When `wsap_editor` is built without `libarchive`, VSIX import reports that archive support is unavailable. Explicit remote icon sources can use HTTPS, GitHub, or Open VSX; an Open VSX lookup failure does not trigger a Microsoft Marketplace request.

## Supported manifest data

| Manifest field | Behavior |
|---|---|
| `contributes.snippets` | Array of `{ "language": "<id>", "path": "<relative json>" }` entries |
| Snippet file `prefix` | String or array of strings (stores one snippet entry per distinct nonempty prefix) |
| Snippet file `body` | String or array of lines joined with `\n` |
| Snippet file `description` | Optional string shown in the picker detail |
| Snippet file `scope` | Optional comma-separated language list or array overriding the contributed language for filtering |

Each declared path resolves relative to the directory containing `package.json` (`extension/` in a standard VSIX layout, or the archive root as a fallback). The snippet importer ignores all other manifest contributions, including themes, icon themes, languages, grammars, commands, and activation events.

## Limits and safety

| Limit | Value |
|---|---|
| Maximum VSIX file size | 64 MiB |
| Maximum archive entries inspected | 4096 |
| Maximum bytes read from archive members (each pass) | 8 MiB |
| Maximum `package.json` size | 1 MiB |
| Maximum snippet file size | 1 MiB |
| Maximum declared snippet files | 64 |
| Maximum snippets stored per installation | 512 |
| Maximum expanded snippet size | 64 KiB |
| Maximum tabstops per snippet | 128 |
| Maximum persisted store size | 4 MiB |

The snippet importer loads the archive into a bounded memory buffer, scans that buffer in two passes with `libarchive` restricted to the ZIP format, and reads only `package.json` and declared snippet files. The snippet importer rejects archive entry names and declared snippet paths that are absolute, contain `..` segments, or use backslashes, and skips non-regular archive entries; each skipped item adds a diagnostic. `yyjson` parses `package.json` and snippet files (allowing comments and trailing commas in snippet JSON) and skips malformed entries with diagnostics.

## Persistence

`wsap_editor` normalizes installed snippets into `$XDG_DATA_HOME/wsap_editor/snippets/installed.json` (falling back to `~/.local/share/wsap_editor/snippets/installed.json`) and replaces the snippet store atomically through a temporary file, `fsync`, and `rename`. Reinstalling a VSIX archive with the same `publisher.name` ID replaces previous entries for that extension and preserves entries from other extensions. If the existing snippet store is unreadable or malformed, or if the updated store would exceed 4 MiB, installation fails with a diagnostic and leaves the existing store unchanged.

## Language filtering and expansion

The snippet picker filters snippets by the active document language: a snippet with a nonempty `scope` matches when any scope token is an accepted language ID or alias, and otherwise the `contributes.snippets.language` value must match. A plain-text editor displays every installed snippet. The language table maps `wsap_editor` languages to VS Code language IDs such as `javascript`, `typescript`, `python`, `shellscript`, `cpp`, and `markdown`.

Expansion produces plain UTF-8 text and tabstop byte ranges for the `wsap_snippets` engine. Expansion supports numbered tabstops (`$1`, `${1}`, `$0`), placeholders (`${1:default}`), choices (`${1|one,two|}`), backslash escapes (`\$`, `\}`, `\\`, `\,`, `\|`), `$$` as a literal dollar sign, and the variables `TM_FILENAME`, `TM_FILENAME_BASE`, `TM_FILEPATH`, `TM_DIRECTORY`, `TM_LINE_NUMBER`, `TM_LINE_INDEX`, `TM_SELECTED_TEXT`, and `TM_CURRENT_LINE`. Every line after the first inherits the active-line leading whitespace. When the body does not declare tabstop `0` and contains fewer than 128 tabstops, expansion appends an implicit final tabstop `0`.

## Diagnostics and limitations

The `wsap_vsix_install_local()` function writes a `wsap_vsix_report` containing a summary, installed snippet count, and up to 16 diagnostics with 256-byte message buffers. Fatal errors include unreadable archives, missing `package.json`, absent or non-array `contributes.snippets`, archives without usable snippets, and persistence write failures. Warnings cover unsafe or duplicate entries, non-regular entries, malformed snippet files, missing snippet paths, missing prefixes, and invalid bodies.

Mirrored tabstops are not synchronized between occurrences. Variable transforms, shell-like variable defaults beyond `${NAME:default}` fallback, file templates, regex transforms, and built-in global snippets are not supported. Multi-cursor insertion applies tabstop ranges to the primary cursor only. `wsap_editor` loads snippets from the persisted snippet store each time the picker opens and does not watch the store file in the background.
