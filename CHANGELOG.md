# Changelog

## 0.2.0

- `st.deflate.decompress` takes a preset dictionary: `{dictionary = data}`.
- Option and bit maps whose keys happen to look like a list with gaps are read as maps instead of failing.
- Switch: controllers on any player slot work, not only player 1 and handheld (docked Joy-Cons and Pro Controllers).
- Switch: game names show again on firmware 21, which stores them compressed.
- Games tab: Y changes the order (name, recently played, editors first, most saves, title ID); the choice is kept.
- Settings: hide system saves (on by default).
- Menus and option lists stop at 80% of the screen and scroll instead of growing past it.
- The D-pad scrolls to text above the first or below the last row before wrapping around, like the stick.
- Search works again after the first one: the button that closed the system keyboard no longer reaches the app.

## 0.1.0

First public beta.

- Save editor for Switch, Switch 2, 3DS (game saves, extra data, DSiWare, DS cartridges) and PC, driven by Lua
  editors installed from repositories.
- The SaveTinker editors repository is added on first start.
- Backups before the first write, restore, export and folder import.
- Writes on Switch respect the save journal across every file written, so restoring a large backup no longer
  overflows it, and a file that fits the journal is never committed half written.
- 3DS extra data that changes size is written beside the old file before the old one is removed.
- Downloads are https only, editor packages must list a sha256, and app updates must ship a `.sha256` file.
- The 3DS build carries Mozilla's CA certificates for https.
- Hardened format readers (BYML, MSBT, zip names) against damaged files.
