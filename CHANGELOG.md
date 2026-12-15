# Changelog

## Unreleased

- DS cartridges: 128 KB EEPROM saves are detected; writes are read back and verified.
- Backups: manual and original backups are never pruned.
- Fixed crashes from bad or old settings files.
- Editor sandbox hardened.
- 3DS: touch buttons on the bottom screen; Undo works on Old 3DS.
- Windows: paths with non-ASCII characters work.
- Switch: saves that need more space are extended before writing.
- Switch: cache saves on the SD card are listed; each cache index opens its own save.
- Switch and 3DS: HOME and sleep are blocked while a save is written.
- Long tasks (backup, restore, import, loading an editor) run in the background with a progress popup.
- Delete, restore and import dialogs default to Cancel.
- Added save files get backup slots per path. Backups made before this for added files no longer appear in
  their list; they are still in the backups folder.
- Translation updates.
- Repositories: a broken entry is skipped with a warning instead of rejecting the whole repo.
- Editors: `st.options(map)`; `st.game.has_dlc` matches full ids exactly and short ids by DLC index.
- `st.memfile`: `View:setStr`, UTF-16 surrogate pairs, text cut at character boundaries, bounded view cache.
- `savetinker-cli`: `run` refuses libraries instead of crashing; `pack` keeps unchanged zips byte for byte.
- `savetinker-cli validate`: unknown platform ids and icons over 64 KB are errors; `.jpeg` and upper-case icon
  extensions are accepted.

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
