# SaveTinker

A universal save editor for Switch, Switch 2, 3DS and PC. Each game is handled by a Lua editor, installed from a repository
or by hand.

## Features

- Backup before the first write; restore, export, and import from a folder.
- Switch and Switch 2 game saves, including Switch games on Switch 2.
- 3DS game saves, extra data, DSiWare and DS cartridges.
- GBA and DS save files, linked to a ROM with the same name.
- Undo and redo, search, a review of every change before writing, hex editor.
- Editor repositories: add one by URL, install and update editors in the app.
- FTP server: share the SD card, the editors folder and the saves with a PC on the same network.
- Built-in editor creator: use a hex editor to create simple editors.
Editors: [savetinker-editors](https://github.com/mrissaoussama/savetinker-editors) (included by default).

## Docs

[docs/editors.md](docs/editors.md), [savetinker-editor-template](https://github.com/mrissaoussama/savetinker-editor-template).

## Screenshots

<img width="2559" height="1416" alt="image" src="https://github.com/user-attachments/assets/c1907c4a-fdbc-4dbb-b590-dff1d27ee91f" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/3d87640a-c005-443a-9e47-d015c120a152" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/04c47b6e-aa8a-4241-b419-42e7dfa37e47" />
<img width="1920" height="1080" alt="image" src="https://github.com/user-attachments/assets/c3f8ec97-ca82-4461-b3a8-819bf530d138" />

## Building

| Command | Needs |
|---|---|
| `scripts/build.sh pc` | [MSYS2](https://www.msys2.org) UCRT64: gcc, cmake, ninja, pkgconf, SDL2, curl. Linux: g++ 14, SDL2, curl, OpenGL |
| `scripts/build.sh switch` | [devkitPro](https://devkitpro.org/wiki/Getting_Started): `switch-dev`, `switch-sdl2`, `switch-curl`, `switch-mesa` |
| `scripts/build.sh switch2` | [ounce-devkit](https://github.com/ouncebrew/ounce-devkit) on devkitPro, plus `switch-dev`, `switch-sdl2`, `switch-curl` |
| `scripts/build.sh 3ds` | devkitPro: `3ds-dev`, `3ds-curl`, `3ds-mbedtls` |

## Command line

A cli is shipped in the windows release for testing and simple usage

```sh
savetinker-cli validate my-editor/
savetinker-cli run my-editor/ save/ --set "Player/Gold=999" --out edited/
savetinker-cli diff save/ edited/
savetinker-cli new my-editor/ --id me.game --name "Game" --title 0100ABCD00000000
savetinker-cli pack editors/ repo/ --name "My Editors"
savetinker-cli inspect my-editor/main.lua
```
