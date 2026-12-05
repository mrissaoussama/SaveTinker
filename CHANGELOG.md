# Changelog

## 0.2.1

- Windows releases ship only as `SaveTinker-windows.zip`. The standalone exe lacked its DLLs. The in-app
  updater now installs from the zip (0.2.0 users update by hand once).

## 0.2.0

- `st.deflate.decompress` accepts a preset dictionary: `{dictionary = data}`.
- Fixed option and bit maps with gaps in their keys failing to load.
- Switch: controllers work on any player slot.
- Switch: game names show again on firmware 21.
- Games tab: Y changes the sort order (name, recently played, editors first, most saves, title ID).
- Settings: hide system saves (on by default).
- Long menus and option lists scroll instead of overflowing the screen.
- D-pad scrolls to text above the first or below the last row before wrapping.
- Fixed search only working once.

## 0.1.0

First public beta.

- Save editor for Switch, Switch 2, 3DS (game saves, extra data, DSiWare, DS cartridges) and PC, using Lua
  editors installed from repositories.
- SaveTinker editors repository added on first start.
- Backups before the first write, restore, export and folder import.
- Downloads are https only and must match a sha256.
