# Local VSIX snippet support

`wsap_editor` reads declarative snippets from local VSIX archives through `src/ide/snippets.c`. The reader accepts local ZIP-based VSIX files only; it performs no network access, runs no extension code, and writes no archive entries to disk.

## Install and insert a snippet

Use an archive whose license permits use in this editor. The VSIX format does not grant permission to use or redistribute its contents. The snippet installer does not download a missing archive or check license terms for you.

Open **Extensions & Tooling → Install VSIX...** and enter the path to a local `.vsix` file. Open an editor tab, run **Snippets: Insert Snippet...** from the command palette, and press Enter on a result. Tab and Shift+Tab move between placeholders. Escape ends snippet mode. Undo and redo also end snippet mode.

| Requirement | Effect |
|---|---|
| `libarchive` available at build time | Enables local ZIP-based VSIX import. Without it, import reports that support is unavailable. |
| `yyjson` | Required by the editor to read manifest, snippet, and settings data |
| [Color theme picker](../README.md#theme-downloads) | Downloads theme packages from Zed and Open VSX and saves the selected palette independently of snippets |
| Separate icon-pack installer | Reads supported icon themes, including local archives. Explicit remote icon sources can use HTTPS, GitHub, or Open VSX. An Open VSX lookup failure does not trigger a Microsoft Marketplace request. |

## Supported manifest data

| Manifest field | Behavior |
|---|---|
| `contributes.snippets` | Array of `{ "language": "<id>", "path": "<relative json>" }` entries |
| Snippet file `prefix` | String or array of strings; the first nonempty prefix is stored |
| Snippet file `body` | String or array of lines joined with `\n` |
| Snippet file `description` | Optional string shown in the picker detail |
| Snippet file `scope` | Optional comma-separated language list or array; overrides the contributed language for language filtering |

Each declared path is resolved relative to the directory containing `package.json` (`extension/` for standard VSIX layout). Paths containing `..` segments, absolute paths, backslashes, or non-regular entries are ignored with a diagnostic. The snippet importer ignores other contributions, including themes, icon themes, languages, grammars, commands, and activation events.

## Limits and safety

| Limit | Value |
|---|---|
| Maximum VSIX file size | 64 MiB |
| Maximum archive entries inspected | 4096 |
| Maximum bytes read from archive members (each pass) | 8 MiB |
| Maximum `package.json` size | 1 MiB |
| Maximum snippet file size | 1 MiB |
| Maximum declared snippet files | 64 |
| Maximum snippets stored per install | 512 |
| Maximum expanded snippet size | 64 KiB |
| Maximum tabstops per snippet | 128 |
| Maximum persisted store size | 4 MiB |

The installer reads the archive into a bounded buffer, opens it twice with libarchive's ZIP-only reader, and reads only the fixed `package.json` entry plus declared snippet JSON files. It never extracts paths from the archive. Entry names that are absolute, contain `..`, or use backslashes are rejected during scanning. Non-regular entries are skipped. Snippet files and manifest fields are parsed with yyjson; malformed entries add bounded diagnostics and are skipped.

## Persistence

Installed snippets are normalized into `$XDG_DATA_HOME/wsap_editor/snippets/installed.json`, falling back to `~/.local/share/wsap_editor/snippets/installed.json`. The store is replaced atomically through a temporary file and `rename`. Reinstalling a VSIX with the same `publisher.name` ID replaces its previous entries and preserves other extension entries. A malformed or unreadable store, or an install whose normalized store would exceed the 4 MiB limit, fails with a diagnostic and leaves the existing store file unchanged.

## Language filtering and expansion

The picker filters snippets by the active editor language: a snippet with a nonempty `scope` matches when any scope token is an accepted language ID or alias, and otherwise the `contributes.snippets.language` value must match. A plain-text editor shows every installed snippet. The language table maps `wsap_editor` languages to VS Code language IDs such as `javascript`, `typescript`, `python`, `shellscript`, `cpp`, and `markdown`.

Expansion inserts plain UTF-8 text plus tabstop byte ranges consumed by the existing `wsap_snippets` engine. It supports numbered tabstops (`$1`, `${1}`, `$0`), placeholders (`${1:default}`), choices (`${1|one,two|}`), backslash escapes (`\$`, `\}`, `\\`, `\,`, `\|`), `$$` as a literal dollar sign, and the variables `TM_FILENAME`, `TM_FILENAME_BASE`, `TM_FILEPATH`, `TM_DIRECTORY`, `TM_LINE_NUMBER`, `TM_LINE_INDEX`, `TM_SELECTED_TEXT`, and `TM_CURRENT_LINE`. Every line after the first is indented with the active line's leading whitespace. An implicit final tabstop `0` is appended when the body does not declare one and fewer than 128 tabstops are present.

## Diagnostics and limitations

`wsap_vsix_install_local()` returns a report containing a summary, installed snippet count, and up to 16 diagnostics with 256-byte messages. Fatal conditions include unreadable archives, missing `package.json`, absent or non-array `contributes.snippets`, archives with no usable snippets, and persistence write failures. Warnings cover unsafe or duplicate entries, malformed snippet files, missing snippet paths, missing prefixes, and invalid bodies.

Mirrored tabstops are not synchronized between occurrences. Variable transforms, shell-like variable defaults beyond `${NAME:default}` fallback, file templates, regex transforms, and built-in global snippets are not supported. Multi-cursor insertion applies tabstop ranges to the primary cursor only. Snippets load from the persisted store on each picker open; there is no background file watcher.
