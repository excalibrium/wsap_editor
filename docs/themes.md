# Color theme downloads

Open the Theme Selector with `Cmd+K`, `Cmd+T` on macOS or `Ctrl+K`, `Ctrl+T` on Linux and Windows. Type a query such as `VSCode Dark Theme`, select "Search Themes on Web...", and press `Enter`. Select a theme such as "VSCode Dark Modern" from Zed to install and apply it. When a package contains multiple variants, select the variant to install.

## Catalog search and parsing

Typing in the Theme Selector filters installed themes locally. Submitting a web search queries the Zed extension catalog and Open VSX. Results identify the registry and package, and either catalog can return matches when the other is unavailable. Press `Escape` to cancel a pending request without applying a theme.

`wsap_editor` reads Zed theme JSON files and VS Code color themes declared under `contributes.themes`. The importer maps interface colors, syntax categories, and the 16 ANSI colors onto the editor palette, preserving built-in light or dark defaults for unsupported colors. VS Code syntax highlighting maps common TextMate scopes. The importer never executes extension code and stores archive members in memory.

## Persistence

Installed palettes load offline from `$XDG_DATA_HOME/wsap_editor/themes/installed.json` (defaulting to `~/.local/share/wsap_editor/themes/installed.json`). The active theme selection is saved in `settings.json`. Reinstalling the same variant updates its stored colors.
