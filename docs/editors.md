# Writing editors

An editor is a folder with `manifest.json` and Lua files. Start from
[savetinker-editor-template](https://github.com/mrissaoussama/savetinker-editor-template), or mark fields in the
hex editor (Y menu) on the console and install the draft from **Create an editor** on the game screen.

## manifest.json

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

| Key | |
|---|---|
| `versions` | `*`, `1.2.0`, `>=`, `>`, `<=`, `<` or `1.0.0 - 1.2.0`. Other versions open after a warning. |
| `save_versions` | Same patterns, matched against `save_version(save)`. |
| `platform` | `switch`, `switch2`, `3ds`, `nds`, `gba`, `pc` or `*`. `switch` editors also open on Switch 2. |
| `title_id` | `"*"` makes a generic editor for the platform, and `detect` decides. NDS/GBA: `00000000` + game code in hex (`BPEE` → `0000000042504545`). PC: any 16 hex digits, ideally the Steam app id (1903340 → `00000000001D0AEC`). |
| `api_version` | Raised only on breaking changes. Newer than the app's `st.api_version` is refused. |
| `icon` | PNG or JPEG, 64 KB max. |
| `game_data` | Read access to the game's files. LayeredFS mods are read in place of the originals. |
| `dependencies` | Libraries or editors whose modules `require` can load. Offered for install with the editor. |
| `full_memory` | Switch album mode: offers to relaunch from a game with full memory. |

Other files in the folder ship with the editor. Read them with `st.data(path)`.

## main.lua

- `detect(save)`: `true`, or `false, "reason"`
- `build(ui, save)`: builds the screen, runs again after every change
- `before_save(save)`: fix checksums and sizes
- `save_version(save)`: optional, format version as text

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

## Widgets

| Widget | Options |
|---|---|
| `int`, `float` | `min`, `max`, `step`, `format = "hex"` |
| `text` | `max_length`, or the length from `file:text` |
| `toggle` | booleans, bits, or numbers with `on`/`off` |
| `dropdown`, `segmented`, `tristate` | `options`: `{"a", "b"}`, `{{value=, label=}}` or `{[id] = "label"}` |
| `multiselect` | `bits = {[0] = "Fire", [3] = "Ice"}` |
| `button` | `run`, one undo step |
| `label`, `note`, `warning`, `separator` | read only |
| `image` | `data` (PNG, JPEG, TGA, BMP), or `pixels`, `width`, `height`, `format` (`rgba8`, `bgra8`, `rgb565`) |
| `section(title or {title=, actions=, collapsed=}, fn)` | group |
| `popup({label=}, fn)` | panel |
| `page(title, fn)` | sidebar entry at top level, inline when nested |
| `ui:state(name, default)` | UI-only value, usable as `bind` |

All widgets take `label`, `key`, `help`, `readonly`, `on_change` and `actions`.

Bindings: `file:field(offset, type[, endian])`, `file:flag(offset, bit)`, `file:text(offset, length[, encoding])`,
`st.bind(get, set)`. Bits can go past 7: `file:flag(0x100, 137)` is bit 1 of byte 0x111.

## Records

```lua
local Hero = st.struct{ {"level", "u8"}, {"_", "pad", 1}, {"hp", "u16"}, {"name", "utf16", 8},
                        {"stats", "u8", count = 4}, {"pos", Vector}, {"flags", "bits", 16}, {"exp", "u32", at = 0x20} }
for i, hero in ipairs(Hero:array(file, 0x400, 30)) do
    page:int{ label = "Level " .. i, bind = hero.level }
end
```

Fields are bindings (`hero.stats[2]`, `hero.flags[5]`, `hero.pos.x`). `Hero.size` is the record size.
`st.struct(spec, {endian = "big", size = 0x40})` sets byte order or pads the size.

## Lua API

Offsets start at 0. Endian: `"little"`/`"le"` or `"big"`/`"be"`. Binary data is a Lua string.

| Call | Notes |
|---|---|
| `st.platform.id`, `.name` | Console |
| `st.game.title_id`, `.name`, `.version`, `.platform`, `.save_kind` | `save_kind`: `account`, `device`, `extdata`, `ds-card` |
| `st.game.dlc`, `st.game.has_dlc(id)` | Installed add-ons |
| `st.game.version_is(pattern)`, `st.version_matches(pattern, version)` | Version checks |
| `st.editor.id`, `.name`, `.version` | Running editor |
| `save:files()`, `:has(name)`, `:file(name)` | Save contents |
| `file:u8` … `file:f64(offset[, endian])`, `file:get`, `file:set(offset, type, value[, endian])` | Numbers |
| `file:bit`, `file:setBit(offset, bit, value)` | Bits |
| `file:bytes(offset, length)`, `file:setBytes(offset, data)`, `file:find(data[, from])` | Bytes |
| `file:str`, `file:setStr(offset, length, text[, encoding])` | `utf8`, `utf16`, `utf16le`, `utf16be` |
| `file:splice(offset, length, data)`, `file:content()`, `file:setContent(data)`, `file:size()` | Resizing |
| `file:revision()` | Changes with the content, for caching decoded data |
| `st.transaction(label, fn)` | One undo step, rolled back on error |
| `st.hash.crc32/crc16/adler32/murmur3/md5/sha1/sha256(data)`, `.hmac_sha1/hmac_sha256(key, data)` | Hashes |
| `st.zlib`, `st.deflate`, `st.gzip`, `st.zstd`: `.compress(data[, level])`, `.decompress(data)` | `st.deflate.decompress(data, {dictionary = d})` for preset dictionaries |
| `st.crypto.aes_encrypt/aes_decrypt(mode, key, data[, iv])` | `ecb`, `cbc`, `ctr`, no padding |
| `st.crypto.aes_cmac(key, data)`, `st.crypto.xor(data, key)` | |
| `st.crypto.pbkdf2(hash, password, salt, iterations, length)` | `sha1` or `sha256` |
| `st.format.sarc/byml/msbt(data)` | Nintendo archives and messages |
| `st.hex`, `st.unhex`, `st.json.decode/encode`, `st.json.null` | |
| `st.zip.read(data)`, `st.zip.write(entries)` | Entries: `{ {name =, data =}, ... }` |
| `st.lzstring.compress_base64(text)`, `.decompress_base64(text)` | RPG Maker MV |
| `require(name)` | Editor's `name.lua` (`a.b` → `a/b.lua`), then dependencies, then `_lib` |
| `require("st.gvas")` | Unreal: `open(file)`, `parse(file)` → property tree, `bind(file, node)` |
| `require("st.es3")` | Easy Save 3: `open(data[, password])` → `{text, encrypted, gzip}`, `encode(text[, password, {gzip = true}])` |
| `require("st.memfile")` | `view(file, unpack, pack)`: edit packed data as a file |
| `require("st.cartridge")` | GBA/DS: `size(file)` without emulator footer, `fits(file, sizes...)` |
| `st.data(path)`, `st.labels(path)` | Editor files. `labels` tries `<dir>/<lang>/<file>` first |
| `st.game_data.read(path[, optional])`, `st.game_data.list(dir)` | Game files (`"game_data": true`) |
| `print(...)`, `st.warn(...)` | Editor log (- button) |

`string.pack`/`string.unpack` are available. `io`, `os`, `debug`, `load` and `package` are not. Scripts have
memory and instruction limits and no network.

## Save files

- GBA/DS saves (`.sav`, `.srm`, `.sa1`, `.dsv`, `.fla`, `.eep`, `.sra`) appear as `save.bin`.
- Added saves keep their file names. Until linked to a game, they open only with generic editors.
- Saves over 8 MB load each file only when the editor asks for it. Only edited files are written.

## Libraries

A package with `"kind": "library"` holds Lua modules for other editors and needs no `games` or `main.lua`.
savetinker-editors has `community.json-tree` and `community.save-formats` (INI, ds_map, MessagePack, protobuf,
BinaryFormatter, pickle, Godot, and a tree view).

## Repositories

A repository is a `repo.json` served over https, written by `savetinker-cli pack`.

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

Relative `download` paths resolve against the `repo.json` URL. Entries without `sha256` cannot be installed.
