# Changelog

## 0.7.0

- Editors: the tab also lists editors the repositories offer that are not installed, with their status.
- Editors: Y changes the order: by status, by name, or this console first. The choice is kept.
- Editors: Update all installs every available editor update in turn and reports how many succeeded or failed.
- Editor updates go straight to the newest version in the repository instead of the next one up.
- Installing an editor removes other folders that hold an older copy of the same editor, which made it look stuck on
  the old version. When copies remain, the newest is used.

## 0.6.0

- Reviewing an editor with large data files no longer slows the screen down, which also lost button presses
  (Back, Install). Very long lines continue on the next rows.
- Back and Install no longer stop working after a progress window closes.
- Editors: moving through the page list no longer opens every page on the way, and letters such as g and q are not
  cut off in it.
- Editors: Back from a page returns to the row that opened it; Up and Down did nothing there before.
- Review: the right stick scrolls smoothly in every direction, and dragging scrolls sideways too.
- Faster lists and dialogs: rows out of view are not drawn, game icons load as they scroll in, and the write
  review, backup lists, hex comparison and QR codes are no longer worked out again every frame.
- Editors: `list` widget to add, change and remove values, picked by name when the editor knows them.
- Installing and opening an editor's code run in the background with a progress window. Installs are logged.
- Lua: `st.game_data.read` takes `offset` and `length`, so editors can read parts of game files of any size.

## 0.5.1

- Switch 2: game names and icons load (larger icon buffer, compressed title tables).
- Games missing from the application list are found from their saves.
- Game screen lists editors made for the game before generic ones.
- Opening a game no longer jumps into its editor; Settings > Open the only editor directly turns it back on.
- Unsaved shows in the header next to the status instead of over it.
- Deleting an editor or backup no longer fails with an I/O error on Switch.
- Exit shows + on consoles.
- Lua: `deflate.patch`, and `decompress` with `prefix` or `offset`/`length`, for large compressed saves.

## 0.5.0

- An editor that does not recognize the save asks before writing (hold to confirm).
- After writing, written values no longer show as changed, and the next review lists only new edits.
- Write is not offered when nothing differs from the save on disk.
- Repository refresh and the update check run in the background; the header shows them. The game list stays usable.
- Dialogs queue instead of replacing each other.
- Updates: Skip this version.
- The hex editor no longer creates an empty editor draft, and fits small screens (8 bytes a row, fewer columns).
- 3DS: lower Lua memory and instruction limits (Old 3DS: 16 MB, New 3DS: 32 MB).
- Saves are read back after writing; a difference is reported.
- Focus starts on the first game or editor, not on Search.
- Buttons: X searches on every list, - reloads or refreshes. PC: Ctrl+Q exits (Ctrl+S only writes).
- Game list: "Editor" badge instead of a green dot. Field actions show the Y button. Left/Right shows in the footer.
- Game screen: an editor row opens the editor (X: details). One save and one editor: the game opens straight in it.
- Backups: local time, optional names, rename; Import is below the list. Reset save. Back up all games.
- Delete, restore, reset and similar buttons must be held.
- Review: Values first, bytes and steps behind Show details; sized to its content.
- Repositories never downloaded show "Not loaded" instead of "Unreachable".
- Errors from the core are translated.
- PC: the FTP server accepts only this computer unless Allow other devices is on; a warning shows without a password.

## 0.4.0

- 3DS: SaveTinker.cia for the HOME Menu. Installed that way, updates download and install the CIA.
  The 3DS QR code on the release installs the CIA with FBI (Remote Install > Scan QR Code).
- 3DS: add a repository by scanning its QR code with the camera (Repositories > Add repository).
- 3DS: app icon.
- Left/Right on a number no longer drops the highlight, so the next press does not start from the top.
- Repeated steps on one value show once in the change review, with a count.
- 3DS: the title cache is read in one go at start-up. The log shows how long loading games took, by step.
- Holding Y no longer opens a list of "(Untitled)" windows.
- A field changed several times in a row is listed once in the changes.
- Show (Games, Editors) opens a list of switches; several can be on. A console also lists editors for any console.
- Interface size and Language open a menu instead of stepping with Left/Right.
- Editor details: game lines wrap; a Repository section shows where the editor came from (the repository's
  homepage, or its GitHub page).
- 3DS: settings are saved (renaming over the old file failed there, so changes were lost on restart), and
  saving no longer stalls the screen. The log rotates again.
- 3DS: start-up reuses which games have saves; Reload (X) checks them all again. Game cards are always checked.
- 3DS: Normal text is about 10 px; the bottom screen buttons keep their size.
- A new interface size applies after a short pause, not on every step.

## 0.3.0

- Interface size now changes text size too (it only changed spacing before). New sizes: Tiny and Huge.
- 3DS: smaller text and rows; Interface size also sets row height there.
- 3DS: background tasks get CPU time while they run, so refreshes and the game list finish sooner.
- 3DS: refreshing repositories no longer rewrites an unchanged index; one refresh took two minutes writing it.
- FTP server (Settings > FTP server): shares the SD card, the editors folder and/or the saves, with an optional
  password. Saves are backed up before their first change.
  It keeps running after its screen is left and can start with the app.
- 3DS: the game list loads in the background with progress, skips titles without saves and caches their details.
  Downloads reuse one connection.
- Writing a save no longer rescans the game list.
- Games and Editors tabs: search (also on −) and a Show filter (with editors, game editors, generic, by
  console). The game list no longer recounts editors every frame.
- Settings shows the FTP server address while it runs.
- 3DS: section headers no longer cut off the tails of letters.
- FTP on 3DS: data connections work.
- Editor: Left from a field goes back to the page list; the change review fits small screens and scrolls.
- Lists wrap from top to bottom as well as bottom to top.
- Editor creator: opens the game's saves in the hex editor to mark fields.
- Repositories: entries skipped as broken are shown on the repository and in the refresh message.
- Editors: `st.map{...}` marks a table keyed 1..n so option lists use its keys as values; `st.labels` results are
  marked already.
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
