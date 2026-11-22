# SaveTinker

[![Build](https://github.com/mrissaoussama/SaveTinker/actions/workflows/build.yml/badge.svg)](https://github.com/mrissaoussama/SaveTinker/actions/workflows/build.yml)

A save editor that runs on the Switch, the 3DS and PC. It knows no game by itself: each game is handled by a
small Lua editor, installed from a repository the way you would add a source to a homebrew store.

- Lists the games and saves on the console, backs a save up before the first write and writes it back safely.
  Backups can be restored, exported to a folder, and a save can be imported from any folder.
- On 3DS: game saves, extra data, DSiWare saves and DS cartridges.
- Editors lay out the screen: numbers, switches, lists, item tables, pictures. Undo, redo, search, a list of
  every changed value before writing, reset to the loaded value (Y), and a hex editor for whatever no editor
  covers yet.
- Some editors go by save format instead of by game: Unreal Engine (plain or compressed), RPG Maker MV/MZ, JSON,
  Easy Save 3, INI and GameMaker ds_map, MessagePack, protobuf, .NET BinaryFormatter, Python pickle and Ren'Py,
  and Godot.
- Any save file or folder can be added from Settings with the file browser (on PC the system's own dialog, or
  drop it on the window), then linked to a game. GBA and DS saves find their ROM next to them or one folder up and link themselves.
- Errors and editor output go to `logs/savetinker.log` in the data folder.
- An editor can be started on the console by marking values in the hex editor, and finished on PC with
  `savetinker-cli`.

Editors: [savetinker-editors](https://github.com/mrissaoussama/savetinker-editors). To write your own, start
from [savetinker-editor-template](https://github.com/mrissaoussama/savetinker-editor-template).

## Building

| Target | Needs | Output |
|---|---|---|
| `scripts/build.sh pc` | [MSYS2](https://www.msys2.org) UCRT64: gcc, ninja, SDL2, curl | desktop app, `savetinker-cli`, tests |
| `scripts/build.sh switch` | [devkitPro](https://devkitpro.org/wiki/Getting_Started): `switch-dev`, `switch-sdl2`, `switch-curl`, `switch-mesa` | `build/switch/app/SaveTinker.nro` |
| `scripts/build.sh switch2` | [ounce-devkit](https://github.com/ouncebrew/ounce-devkit) installed into devkitPro | `build/switch2/app/SaveTinker.nro` |
| `scripts/build.sh 3ds` | devkitPro: `3ds-dev`, `3ds-curl` | `build/3ds/app/SaveTinker.3dsx` |

CMake options:

| Option | Default |
|---|---|
| `SAVETINKER_DEFAULT_REPO` | the [savetinker-editors](https://github.com/mrissaoussama/savetinker-editors) `repo.json`, added on first start; empty adds none |
| `SAVETINKER_UPDATE_REPO` | `mrissaoussama/SaveTinker`, where the app looks for updates; empty turns the updater off |
| `SAVETINKER_AUTHOR` | `mrissaoussama`, shown in the homebrew menu |

GitHub Actions (`.github/workflows/build.yml`) builds Linux and Windows with tests, Switch, Switch 2 and 3DS on every push.
Pushing a tag `v<version>` matching `project(... VERSION)` in `CMakeLists.txt` publishes a release with
`SaveTinker.nro`, `SaveTinker-switch2.nro`, `SaveTinker.3dsx`, `SaveTinker.exe`, a Windows zip and a `.sha256` for each, which the in-app
updater checks. A tag with a suffix (`v0.1.0-beta`) is a prerelease, which the updater skips.

The desktop build runs against a folder laid out like a console: `SaveTinker --demo` creates one from `examples/`,
`SaveTinker --console <folder>` uses an existing one. `--no-native-dialogs` keeps the built-in file browser.

## Translations

The app is in English and French (`app/lang/fr.json`, English text to translation). `scripts/update_translations.py`
adds new strings. A `<code>.json` in the data folder's `lang/` overrides the built-in one or adds a language.

## Command line tool

```sh
savetinker-cli validate my-editor/
savetinker-cli run my-editor/ save/ --set "Player/Gold=999" --out edited/
savetinker-cli diff save/ edited/
savetinker-cli new my-editor/ --id me.game --name "Game" --title 0100ABCD00000000
savetinker-cli pack editors/ repo/ --name "My Editors"
savetinker-cli inspect my-editor/main.lua
```

In an editor, X searches the current page by label and value.

Editors can also be started on the console: mark fields in the hex editor (Y menu) and install the draft from
**Create an editor** on the game screen.

## Editors

An editor is a folder with `manifest.json` and Lua files.

```json
{
  "id": "author.game-name",
  "name": "Game Name Editor",
  "version": "1.0.0",
  "api_version": 1,
  "source": "https://github.com/...",
  "icon": "icon.png",
  "dependencies": ["author.shared-lib", {"id": "community.json-tree", "version": ">=1.0.0"}],
  "games": [
    {"platform": "switch", "title_id": "0100ABCD00000000", "versions": [">=1.0.0"], "save_versions": ["3", "4"]},
    {"platform": "3ds", "title_id": "0004000000123400"}
  ]
}
```

- `versions`: `*`, `1.2.0`, `>=`, `>`, `<=`, `<` or `1.0.0 - 1.2.0`. Other versions open after a warning.
- `save_versions`: the same patterns, matched against what the editor's `save_version(save)` returns.
- `platform`: `switch`, `switch2`, `3ds`, `nds`, `gba`, `pc` or `*`. The Switch 2 build reports `switch2`;
  editors for `switch` open there too, since a Switch 2 plays Switch games.
- `title_id: "*"`: generic editor for every game on the platform (`platform: "*"` for every console), listed
  separately. Its `detect` decides whether a save fits.
- `platform: "nds"` / `"gba"`: title id is `00000000` + the game code as hex (`BPEE` is `0000000042504545`).
- `api_version`: raised only when a change breaks existing scripts. Older numbers keep working; newer ones are
  refused and marked in repositories. `st.api_version` is the app's number.
- `icon`: PNG or JPEG, 64 KB at most. `game_data`: read access to the game's files; LayeredFS mods
  (`atmosphere/contents/<id>/romfs`, `luma/titles/<id>/romfs`) are read in place of the game's own files.
- `dependencies`: libraries (or other editors) whose Lua modules `require` can load. Installing the editor offers
  to install them from the user's repositories.
- `full_memory`: on Switch in album mode, the editor screen offers to relaunch from a game with full memory.
- Any other file in the folder (JSON tables, pictures, binary data) ships with the editor; read it with
  `st.data(path)`.

PC games have no title id of their own, so pick one. The Steam app id as 16 hex digits avoids clashes
(1903340 is `00000000001D0AEC`); any 16 hex digits work for a game not on Steam:

```json
{"platform": "pc", "title_id": "00000000001D0AEC", "name": "Clair Obscur: Expedition 33"}
```

The user adds the save in Settings and picks the game from the list of games that editors name.

`main.lua` defines:

- `detect(save)`: true, or `false, "reason"`
- `build(ui, save)`: the screen, run again after every change
- `before_save(save)`: fix checksums and sizes
- `save_version(save)`: optional, the save format version as text, checked against `save_versions`

```lua
function build(ui, save)
    local file = save:file("save.dat")
    ui:page("Player", function(page)
        page:int{ label = "Gold", bind = file:field(0x08, "u32"), max = 999999, step = 100,
                  actions = { { label = "Max", run = function() file:set(0x08, "u32", 999999) end } } }
        page:dropdown{ label = "Class", bind = file:field(0x0E, "u8"), options = { "Knight", "Mage" } }
        local dlc = file:flag(0x0D, 1)
        page:toggle{ label = "Expansion", bind = dlc }
        if dlc:get() then page:int{ label = "Expansion level", bind = file:field(0x30, "u8") } end
    end)
end
```

| Widget | Notes |
|---|---|
| `int`, `float` | `min`, `max`, `step`, `format = "hex"` |
| `text` | length from `file:text(offset, length, encoding)` or `max_length` |
| `toggle` | booleans, bits, or numbers with `on`/`off` values |
| `dropdown`, `segmented`, `tristate` | `options`: `{"a", "b"}`, `{{value=, label=}}` or `{[id] = "label"}` |
| `multiselect` | `bits = {[0] = "Fire", [3] = "Ice"}` |
| `button` | `run`; its writes are one undo step |
| `label`, `note`, `warning`, `separator` | read only |
| `image` | `data` (PNG, JPEG, TGA, BMP) or `pixels`, `width`, `height`, `format` (`rgba8`, `bgra8`, `rgb565`) |
| `section(title or {title=, actions=, collapsed=}, fn)` | group |
| `popup({label=}, fn)` | panel |
| `page(title, fn)` | side bar at top level, inline when nested |
| `ui:state(name, default)` | UI-only value, usable as `bind` |

Every widget takes `label`, `key`, `help`, `readonly`, `on_change` and `actions`. Bindings:
`file:field(offset, type[, endian])`, `file:flag(offset, bit)`, `file:text(offset, length[, encoding])`,
`st.bind(get, set)`. Bit numbers can go past 7: `file:flag(0x100, 137)` is bit 1 of byte 0x111.

Repeated records:

```lua
local Hero = st.struct{ {"level", "u8"}, {"_", "pad", 1}, {"hp", "u16"}, {"name", "utf16", 8},
                        {"stats", "u8", count = 4}, {"pos", Vector}, {"flags", "bits", 16}, {"exp", "u32", at = 0x20} }
for i, hero in ipairs(Hero:array(file, 0x400, 30)) do
    page:int{ label = "Level " .. i, bind = hero.level }
end
```

Fields are bindings (`hero.stats[2]`, `hero.flags[5]`, nested `hero.pos.x`). `Hero.size` is the record size,
`st.struct(spec, {endian = "big", size = 0x40})` sets the byte order or pads the size.

### Lua API

Offsets start at 0. Endian is `"little"`/`"le"` or `"big"`/`"be"`. Binary data is a Lua string.

| Call | |
|---|---|
| `st.platform.id`, `.name` | Console |
| `st.game.title_id`, `.name`, `.version`, `.platform`, `.save_kind` | Game and save (`account`, `device`, `extdata`, `ds-card`) |
| `st.game.dlc`, `st.game.has_dlc(id)` | Installed add-ons |
| `st.game.version_is(pattern)`, `st.version_matches(pattern, version)` | Version checks |
| `st.editor.id`, `.name`, `.version` | Running editor |
| `save:files()`, `:has(name)`, `:file(name)` | Save contents |
| `file:u8` ... `file:f64(offset[, endian])`, `file:get`, `file:set(offset, type, value[, endian])` | Numbers |
| `file:bit`, `file:setBit(offset, bit, value)` | Bits |
| `file:bytes(offset, length)`, `file:setBytes(offset, data)`, `file:find(data[, from])` | Bytes |
| `file:str`, `file:setStr(offset, length, text[, encoding])` | `utf8`, `utf16`, `utf16le`, `utf16be` |
| `file:splice(offset, length, data)`, `file:content()`, `file:setContent(data)`, `file:size()` | Resizing |
| `file:revision()` | Changes whenever the content does (edits, undo), for caching decoded data |
| `st.transaction(label, fn)` | One undo step, rolled back on error |
| `st.hash.crc32/crc16/adler32/murmur3/md5/sha1/sha256(data)`, `st.hash.hmac_sha256(key, data)` | Hashes |
| `st.zlib`, `st.deflate`, `st.gzip`, `st.zstd`: `.compress(data[, level])`, `.decompress(data)` | Compression |
| `st.crypto.aes_encrypt/aes_decrypt(mode, key, data[, iv])` | `ecb`, `cbc`, `ctr`; no padding |
| `st.crypto.aes_cmac(key, data)`, `st.crypto.xor(data, key)`, `st.hash.hmac_sha1(key, data)` | |
| `st.crypto.pbkdf2(hash, password, salt, iterations, length)` | `sha1` or `sha256` |
| `st.format.sarc/byml/msbt(data)` | Nintendo archives and messages |
| `st.hex`, `st.unhex`, `st.json.decode/encode`, `st.json.null` | |
| `require(name)` | `name.lua` from the editor (`a.b` is `a/b.lua`), then its dependencies, then `_lib` |
| `st.zip.read(data)`, `st.zip.write(entries)` | Zip archives as `{ {name =, data =}, ... }` |
| `st.lzstring.compress_base64(text)`, `.decompress_base64(text)` | lz-string, as used by RPG Maker MV |
| `require("st.gvas")` | Unreal saves: `open(file)` handles zlib, gzip and chunked compression, `parse(file)` gives a property tree, `bind(file, node)` edits a value |
| `require("st.es3")` | Easy Save 3 (Unity): `open(data[, password])` gives `{text, encrypted, gzip}`, `encode(text[, password, {gzip = true}])` |
| `require("st.memfile")` | `view(file, unpack, pack)`: a file-like view of packed data; edits are packed back |
| `require("st.cartridge")` | GBA/DS images: `size(file)` without an emulator footer (DeSmuME), `fits(file, sizes...)` |
| `st.data(path)`, `st.labels(path)` | Editor files; `labels` tries `<dir>/<lang>/<file>` first |
| `st.game_data.read(path[, optional])`, `st.game_data.list(dir)` | Game files, with `"game_data": true` |
| `print(...)`, `st.warn(...)` | Editor log (- button) |

`string.pack`/`string.unpack` are available; `io`, `os`, `debug`, `load` and `package` are not. Scripts have
memory and instruction limits and no network access.

### Libraries

A package with `"kind": "library"` holds Lua modules for other editors and needs no `games` or `main.lua`.
[savetinker-editors](https://github.com/mrissaoussama/savetinker-editors) has `community.json-tree` (JSON kept
byte for byte) and `community.save-formats` (`formats.ini`, `formats.gmmap`, `formats.msgpack`, `formats.protobuf`,
`formats.nrbf`, `formats.pickle`, `formats.godot`, and `formats.treeview` / `formats.editor` to show any of them).

## Save files

GBA and DS saves (`.sav`, `.srm`, `.sa1`, `.dsv`, `.fla`, `.eep`, `.sra`) in the folders set in Settings appear
as games when a ROM with the same name sits next to them or one folder up (TWiLight Menu++ keeps saves in
`saves/`). Editors see them as `save.bin`; `st.cartridge` handles emulator footers.

Added saves keep their file names. A folder opens with every file in it. Until it is linked to a game, an added
save opens only with editors that take any game.

Files are read when an editor first asks for them once a save is over 8 MB, and only edited files are written.
Backups are made before the first write, and writing stops if the SD card lacks room for them. Restoring writes
every file before removing extra ones; on 3DS it also clears the save's secure value so the game accepts it.

## Repositories

A repository is a `repo.json` anywhere on the web; `savetinker-cli pack` writes it.

```json
{
  "name": "My Editors",
  "editors": [
    {
      "id": "author.game-name",
      "name": "Game Name Editor",
      "version": "1.0.0",
      "api_version": 1,
      "games": [{"platform": "switch", "title_id": "0100ABCD00000000"}],
      "dependencies": ["author.shared-lib"],
      "download": "editors/game-name-1.0.0.zip",
      "sha256": "...",
      "size": 12345
    }
  ]
}
```

Relative `download` links resolve against the `repo.json` URL. Repositories and downloads must use https, and
an editor without a `sha256` cannot be installed. Libraries are listed like editors, with
`"kind": "library"` and no `games`.

## Credits

Bundled libraries and their licenses: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). Changes: [CHANGELOG.md](CHANGELOG.md).

## License

Copyright (C) 2026 mrissaoussama. SaveTinker is free software under the
[GNU General Public License, version 3 or later](LICENSE).

Editors and libraries that SaveTinker downloads and runs are not part of the app and are not covered by its
license; each is under whatever terms its author gives it.
