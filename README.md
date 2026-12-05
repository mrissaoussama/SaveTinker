# SaveTinker

[![Build](https://github.com/mrissaoussama/SaveTinker/actions/workflows/build.yml/badge.svg)](https://github.com/mrissaoussama/SaveTinker/actions/workflows/build.yml)

Save editor for Switch, Switch 2, 3DS and PC. Each game is handled by a Lua editor installed from a repository,
like a source in a homebrew store.

- Backs up a save before the first write. Backups can be restored or exported, and saves imported from a folder.
- Switch and Switch 2: game saves, including Switch games on Switch 2.
- 3DS: game saves, extra data, DSiWare and DS cartridges.
- Undo, redo, search, a review of every change before writing, and a hex editor.
- Repository support: add any editor repository by URL, then install and update editors from the app.
- Any save file or folder can be added in Settings and linked to a game. GBA and DS saves link to a ROM with
  the same name in the same folder or one up.

Editors: [savetinker-editors](https://github.com/mrissaoussama/savetinker-editors). Writing one:
[docs/editors.md](docs/editors.md) and [savetinker-editor-template](https://github.com/mrissaoussama/savetinker-editor-template).

## Releases

| Console | File | Copy to |
|---|---|---|
| Switch | `SaveTinker.nro` | `/switch/SaveTinker/SaveTinker.nro` |
| Switch 2 | `SaveTinker-switch2.nro` | `/switch/SaveTinker/SaveTinker.nro` |
| 3DS | `SaveTinker.3dsx` | `/3ds/SaveTinker/SaveTinker.3dsx` |

## Planned

- More consoles
- FTP

## Building

| Command | Needs |
|---|---|
| `scripts/build.sh pc` | [MSYS2](https://www.msys2.org) UCRT64: gcc, ninja, SDL2, curl |
| `scripts/build.sh switch` | [devkitPro](https://devkitpro.org/wiki/Getting_Started): `switch-dev`, `switch-sdl2`, `switch-curl`, `switch-mesa` |
| `scripts/build.sh switch2` | [ounce-devkit](https://github.com/ouncebrew/ounce-devkit) in devkitPro |
| `scripts/build.sh 3ds` | devkitPro: `3ds-dev`, `3ds-curl` |

## Command line

```sh
savetinker-cli validate my-editor/
savetinker-cli run my-editor/ save/ --set "Player/Gold=999" --out edited/
savetinker-cli diff save/ edited/
savetinker-cli new my-editor/ --id me.game --name "Game" --title 0100ABCD00000000
savetinker-cli pack editors/ repo/ --name "My Editors"
savetinker-cli inspect my-editor/main.lua
```

## License

This project is licensed under the GNU GPLv3. Additional Terms 7.b and 7.c of GPLv3 apply to this. See
[LICENSE](LICENSE) for details.
