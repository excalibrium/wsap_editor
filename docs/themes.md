# Color theme downloads

`wsap_editor` searches and installs color themes from the Zed extension catalog and Open VSX. Open the Theme Selector (`Cmd+K`, `Cmd+T` on macOS; `Ctrl+K`, `Ctrl+T` on Linux and Windows), enter a query, select "Search Themes on Web...", and press `Enter`. Select a theme—and a variant when the package provides multiple—to install and apply the palette.

## Catalog search and parsing

Typing in the Theme Selector filters installed themes locally. Submitting a web search queries the Zed extension catalog and Open VSX. Results identify the registry and package, and either catalog can return matches when the other is unavailable. Press `Escape` to cancel a pending request without applying a theme.

The theme importer reads Zed theme JSON files and VS Code color themes declared under `contributes.themes`. It maps interface colors, syntax categories, the 16 ANSI colors, and common TextMate scopes onto the editor palette, preserving built-in light or dark defaults for unsupported colors. The theme importer reads archive members in memory without extracting files or executing extension code.

## Persistence

`wsap_editor` loads installed palettes offline from `$XDG_DATA_HOME/wsap_editor/themes/installed.json` (falling back to `~/.local/share/wsap_editor/themes/installed.json`) and saves the active theme selection in `settings.json`. Reinstalling a variant updates its stored palette.
