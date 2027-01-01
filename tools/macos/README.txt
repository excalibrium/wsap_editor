wsap_editor for macOS 14 or newer

Move wsap_editor.app to the Applications folder and open it.

Apple has not notarized this build, so macOS blocks the first launch. Close the
warning, open System Settings > Privacy & Security, scroll down to Security, and
click Open Anyway. If the button is missing, run this command in Terminal:

    xattr -dr com.apple.quarantine /Applications/wsap_editor.app

Settings and keymap overrides go in ~/.config/wsap_editor. Themes, snippets, and
icon packs use ~/.local/share/wsap_editor.

The editor takes PATH from your login shell. Install Git, Python, Node.js, or
language servers separately when you need them, or select their locations in the
editor.

Inside the app, Contents/Resources/SOURCES.txt identifies the source revision,
and the licenses folder contains the editor license and third-party notices.

Choose Help > Start Performance Recording and click REC to save a timing trace.
Open viewer.html in a browser and drop the .wui.json file onto the page.
Playback works offline.

https://github.com/wenekar/wsap_editor
