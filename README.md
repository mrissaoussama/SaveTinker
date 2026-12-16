# SaveTinker

Save editor for Switch, Switch 2, 3DS and PC. Each game is handled by a Lua editor, installed from a repository
or by hand.

## Features

- Backup before the first write; restore, export, and import from a folder.
- Switch and Switch 2 game saves, including Switch games on Switch 2.
- 3DS game saves, extra data, DSiWare and DS cartridges.
- GBA and DS save files, linked to a ROM with the same name.
- Undo and redo, search, a review of every change before writing, hex editor.
- Editor repositories: add one by URL, install and update editors in the app.
- FTP server: share the SD card, the editors folder and the saves with a PC on the same network.

Editors: [savetinker-editors](https://github.com/mrissaoussama/savetinker-editors). Writing one:
[docs/editors.md](docs/editors.md), [savetinker-editor-template](https://github.com/mrissaoussama/savetinker-editor-template).

## Requirements

| Console | Needs |
|---|---|
| Switch | Atmosphère and the Homebrew Menu |
| Switch 2 | [kaiHEN](https://github.com/ouncebrew/kaihen) with the Homebrew Menu (hbmenu); kaiHEN runs on firmware 23.0.1 and lower (December 2026) |
| 3DS | Luma3DS and the Homebrew Launcher |
| PC | Windows, or build from source |

On Switch, the Homebrew Menu opened from the album has little memory. Editors that need more offer to relaunch
through a game: hold R while the game starts.

## Install

| Console | File | Copy to |
|---|---|---|
| Switch | `SaveTinker.nro` | `/switch/SaveTinker/SaveTinker.nro` |
| Switch 2 | `SaveTinker-switch2.nro` | `/switch/SaveTinker/SaveTinker.nro` |
| 3DS | `SaveTinker.cia` | Install with FBI (or scan the 3DS QR code on the release page in FBI) |
| 3DS (Homebrew Launcher) | `SaveTinker.3dsx` | `/3ds/SaveTinker/SaveTinker.3dsx` |
| Windows | `SaveTinker-windows.zip` | Any folder; run `SaveTinker.exe` |

## Controls

| Button | Action |
|---|---|
| A | Open, edit, select |
| B | Back |
| X | Search (hex editor: find next) |
| Y | Menu, sort, field actions |
| L / R | Tab or page |
| ZL / ZR | Undo / redo |
| + | Write changes; exit on the main screen |
| - | Reload or refresh on the main screen; log in the editor |
| Left / Right | Change a number or choice |

3DS: START is +, SELECT is -. PC keyboard: Enter, Esc, X, Y, Q/E, Ctrl+Z/Ctrl+Y, Ctrl+S (write), F1 (-), Ctrl+Q (exit).

Opening a game with one save and one editor goes straight into the editor; B goes back to the game.
Delete, restore, reset and write-anyway buttons must be held.

## Data and backups

| Console | Data folder |
|---|---|
| Switch, Switch 2 | `sdmc:/switch/SaveTinker` |
| 3DS | `sdmc:/3ds/SaveTinker` |
| PC | `console/SaveTinker` in the working folder (`--console <folder>` to change) |

Backups go to `<data folder>/backups`, editors to `<data folder>/editors`. To restore: open the game, pick the
save, then **Backups**. Manual backups can be named. Only automatic backups are pruned; manual and original
backups are kept. **Settings > Back up all games** backs up every save at once. **Reset save** in a save's menu
empties it (after a backup) so the game starts over.

## FTP

**Settings > FTP server** picks what to share (SD card, editors, saves), the port (5000) and an optional password,
then starts the server. It keeps running after you leave that screen (FTP shows in the header) and the screen
shows the address to type in an FTP client (passive mode, any user name). On PC it only accepts this computer
unless **Allow other devices** is on; without a password, anyone on the network can then change your saves.

| Folder | Holds |
|---|---|
| `/sd` | The SD card (Switch and 3DS) |
| `/editors` | `<data folder>/editors`; put an editor folder here to install it by hand |
| `/saves/<game>/<save>` | The files inside each save |

With one thing shared it is the root. Saves are backed up before their first change when automatic backups are
on; an upload that is cut off leaves the save as it was. Files cannot be moved between saves.

## Building

| Command | Needs |
|---|---|
| `scripts/build.sh pc` | [MSYS2](https://www.msys2.org) UCRT64: gcc, cmake, ninja, pkgconf, SDL2, curl. Linux: g++ 14, SDL2, curl, OpenGL |
| `scripts/build.sh switch` | [devkitPro](https://devkitpro.org/wiki/Getting_Started): `switch-dev`, `switch-sdl2`, `switch-curl`, `switch-mesa` |
| `scripts/build.sh switch2` | [ounce-devkit](https://github.com/ouncebrew/ounce-devkit) on devkitPro, plus `switch-dev`, `switch-sdl2`, `switch-curl` |
| `scripts/build.sh 3ds` | devkitPro: `3ds-dev`, `3ds-curl`, `3ds-mbedtls` |

## Command line

`savetinker-cli` ships in `SaveTinker-windows.zip` and is built by `scripts/build.sh pc` (`build/pc/tools/cli/`).

```sh
savetinker-cli validate my-editor/
savetinker-cli run my-editor/ save/ --set "Player/Gold=999" --out edited/
savetinker-cli diff save/ edited/
savetinker-cli new my-editor/ --id me.game --name "Game" --title 0100ABCD00000000
savetinker-cli pack editors/ repo/ --name "My Editors"
savetinker-cli inspect my-editor/main.lua
```

## FAQ

**My game has no editor.** Check the Editors tab after a refresh, add another repository, or write one
([docs/editors.md](docs/editors.md)).

**An editor says it needs a newer SaveTinker.** It uses a newer editor API; update the app.

**Something went wrong after writing.** Restore the backup from the game's **Backups** list.

## License

GNU GPLv3. Additional terms 7.b and 7.c apply. See [LICENSE](LICENSE).
