# Writing editors

An editor is a folder with `manifest.json` and Lua files. Start from
[savetinker-editor-template](https://github.com/mrissaoussama/savetinker-editor-template), or mark fields in the
hex editor (Y menu) on the console and install the draft from **Create an editor** on the game screen.

## manifest.json

```json
{
  "id": "author.game-name",
  "name": "Game Name Editor",
  "description": "Gold, items and unlocks.",
  "version": "1.0.0",
  "api_version": 1,
  "authors": ["you"],
  "source": "https://github.com/...",
  "icon": "icon.png",
  "dependencies": ["author.shared-lib", {"id": "community.json-tree", "version": ">=1.0.0"}],
  "games": [
    {"platform": "switch", "title_id": "0100ABCD00000000", "name": "Game", "versions": [">=1.0.0"], "save_versions": ["3", "4"]},
    {"platform": "3ds", "title_id": "0004000000123400"}
  ]
}
```

| Key | |
|---|---|
| `id` | Lower case letters, digits, `.`, `-`, `_`. |
| `name`, `version` | Required. `version` is `major.minor.patch`. |
| `description`, `authors` | Shown in the app and copied into `repo.json`. |
| `source` | Link to the code. Missing: validate warns. |
| `update_url` | Stored and written back by `pack`; the app does not use it yet. |
| `entry` | Script to run. Default `main.lua`. Must stay inside the folder. |
| `kind` | `editor` (default) or `library`. |
| `api_version` | Raised only on breaking changes. Newer than the app's `st.api_version`: refused on install, listed as "needs a newer SaveTinker" in repositories. |
| `icon` | `.png`, `.jpg` or `.jpeg` (any case), 64 KB max. Validate errors on either. |
| `game_data` | Read access to the game's files. LayeredFS mods are read in place of the originals. |
| `full_memory` | Switch album mode: offers to relaunch through a game with full memory. |
| `dependencies` | Libraries or editors whose modules `require` can load. Offered for install with the editor. |
| `games[].platform` | `switch`, `switch2`, `3ds`, `nds`, `gba`, `pc` or `*`. Anything else is a validate error. `switch` editors also open on Switch 2. |
| `games[].title_id` | 16 hex digits. `"*"` (with platform `"*"` or a real one) makes a generic editor, and `detect` decides. NDS/GBA: `00000000` + game code in hex (`BPEE` → `0000000042504545`). PC: ideally the Steam app id (1903340 → `00000000001D0AEC`). |
| `games[].name` | Game name in the editor's game list and in the list of supported games. Also `st.game.name` in `savetinker-cli run`. |
| `games[].versions` | `*`, `1.2.0`, `>=`, `>`, `<=`, `<` or `1.0.0 - 1.2.0`. Other versions open after a warning. |
| `games[].save_versions` | Same patterns, matched against `save_version(save)`. |

Other files in the folder ship with the editor. Read them with `st.data(path)`.

## main.lua

| Function | |
|---|---|
| `detect(save)` | `true`, or `false, "reason"` (the reason is shown). |
| `build(ui, save)` | Builds the screen. Runs again after every change. |
| `before_save(save)` | Fix checksums and sizes. |
| `save_version(save)` | Optional. Format version as text. |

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
| `int`, `float` | `min`, `max`, `step`, `format = "hex"`. Bound to `file:field`, `min`/`max` default to the type's range (`u16`: 0-65535; 64-bit types: none). |
| `text` | `max_length`, default from `file:text`. Counted in UTF-16 units. |
| `toggle` | Booleans, bits, or numbers. `on`/`off` set the written values; giving either defaults the other (`on = 1`, `off = 0`). Numbers without them use 1/0. |
| `dropdown` | `options`, see below. |
| `segmented` | `states` or `options`. |
| `tristate` | `states` or `options`, exactly 3. Default `{[0] = "Off", [1] = "On", [2] = "Mixed"}`. |
| `multiselect` | `bits = {[0] = "Fire", [3] = "Ice"}` (or `options`). Bits 0-63. `on_change` gets the whole mask. |
| `list` | Values that can be added, changed and removed. See [Lists](#lists). |
| `button` | `run`. One undo step. |
| `label` | `value` (no `bind` needed), `format = "hex"`. |
| `note(text)`, `warning(text)` | A string or `{text = ...}`. |
| `separator()` | |
| `image` | `data` (PNG, JPEG, TGA, BMP), or `pixels`, `width`, `height`, `format` (`rgba8`, `bgra8`, `rgb565`). |
| `section(title, fn)` | Group. `title` or `{title =, key =, help =, collapsed =, actions =}`. |
| `popup(label, fn)` | Panel. `label` or `{label =, key =, build = fn}`. |
| `page(title, fn)` | Sidebar entry at top level, inline link when nested. `title` or `{title =, key =}`. |
| `ui:state(name, default)` | UI-only value with `get()`/`set(v)`, usable as `bind`. |

All value widgets take `label`, `key`, `help`, `readonly`, `bind`, `on_change` and `actions`.

| Option | |
|---|---|
| `key` | Stable id. Without it the id comes from the label and position, so focus and state can jump when the layout changes. |
| `on_change(value)` | Runs after the write, in the same undo step, with the new value. |
| `actions` | `{ {label =, run = fn}, ... }`, opened with Y. |

### Option lists

| Form | Values |
|---|---|
| `{"a", "b"}` | 0, 1, ... |
| `{ {value = 3, label = "c"}, ... }` | As given. Entries without `value` get their position - 1. |
| `{[0] = "a", [5] = "b"}`, `{[7] = "x"}`, string keys | The keys. |
| `{[1] = "a", [2] = "b"}` | **0, 1**: keys exactly 1..n make it a plain list. |
| `st.map{[1] = "a", [2] = "b"}` | 1, 2. `st.labels` results are marked this way already. |

### Lists

```lua
page:list{ label = "Characters", options = st.map{ [1] = "Ryu", [2] = "Luke" }, unique = true, custom = true,
           bind = st.bind(function() return readIds(file) end, function(ids) writeIds(file, ids) end) }
```

`get()` returns the whole list as a table, `set(values)` gets the whole new one. `get()` also runs on the file as it was
loaded (for the review and "Reset to loaded value"), so look offsets up inside it instead of keeping them.

| Option | |
|---|---|
| `item` | `"int"` (default), `"float"` or `"text"`. |
| `options` | Names of the known values: adding picks from them. Without it, values are typed. |
| `custom = true` | With `options`: other values can be typed too. |
| `unique = true` | Refuses a value that is already in the list. |
| `max_items` | Most values the list can hold. |
| `min`, `max`, `format`, `max_length` | Apply to each value. |

Since 0.6.0. `if page.list then` tells whether the app has it.

## Bindings

| Call | |
|---|---|
| `file:field(offset, type[, endian])` | Number. |
| `file:flag(offset, bit)` | Boolean. Bits go past 7: `file:flag(0x100, 137)` is bit 1 of byte 0x111. |
| `file:text(offset, length[, encoding])` | String. Text longer than the field is an error. |
| `st.bind(get, set)` | Any value: `get()` returns it, `set(v)` writes it. |
| `binding:get()`, `binding:set(v)` | Read or write directly. |

## Records

```lua
local Vec3 = st.struct{ {"x", "f32"}, {"y", "f32"}, {"z", "f32"} }
local Hero = st.struct{ {"level", "u8"}, {"_", "pad", 1}, {"hp", "u16", endian = "big"}, {"name", "utf16", 8},
                        {"stats", "u8", count = 4}, {"pos", Vec3}, {"flags", "bits", 16}, {"key", "bytes", 4},
                        {"exp", "u32", at = 0x30} }
for i, hero in ipairs(Hero:array(file, 0x400, 30)) do
    page:int{ label = "Level " .. i, bind = hero.level }
end
```

| | |
|---|---|
| Field types | Number types, `utf8`/`utf16`/`utf16le`/`utf16be` (length in units), `bytes` (length), `pad`, `bits` (count), another struct. |
| Field options | `count` (array), `at` (offset), `endian` (per field). |
| `st.struct(spec, {endian =, size =})` | Default byte order, padded size. |
| `Hero.size` | Record size. |
| `Hero:at(file, offset)` | One record. |
| `Hero:array(file, offset, count[, stride])` | List of records. |
| `Hero:names()` | Field names in order, without `pad`. |

Fields are bindings (`hero.stats[2]`, `hero.flags[5]`, `hero.pos.x`), except nested structs (records) and `bits`
(a table of bindings indexed from 0).

## Lua API

Offsets start at 0. Endian: `"little"`/`"le"` or `"big"`/`"be"`. Binary data is a Lua string.

### Context

| Value | |
|---|---|
| `st.api_version` | Editor API version of the app. |
| `st.platform.id`, `.name` | `id` is `switch` on Switch 2 too (it runs Switch games); `name` says `Nintendo Switch 2`. |
| `st.game.title_id`, `.name`, `.version`, `.platform`, `.save_kind` | `save_kind`: `account`, `device`, `extdata`, `ds-card`, ... |
| `st.game.dlc` | Installed add-on ids, 16 upper-case hex digits. |
| `st.game.has_dlc(id)` | See below. |
| `st.game.version_is(pattern)`, `st.version_matches(pattern, version)` | Version checks. |
| `st.editor.id`, `.name`, `.version` | Running editor. |
| `st.lang` | UI language code (`en`, `fr`, ...). |
| `st.save` | The save, same as the `save` argument. |

`st.game.has_dlc(id)`, `id` in hex, any case:

| `id` | Matches |
|---|---|
| 16 digits | That exact id. |
| 1-4 digits | DLC index: the low 12 bits of `id` against the last 3 digits of each owned id. On Switch `"1001"`, `"001"` and `"1"` all match `0100ABCD00001001`. |
| 5-15 digits | Owned ids ending with `id`. |
| Not hex | Error. |

### Files

| Call | |
|---|---|
| `save:files()`, `save:has(name)`, `save:file(name)` | Save contents. |
| `file:name()`, `file:size()` | |
| `file:endian([e])` | Default byte order of this handle: `little` until changed. Returns the order, or the handle when setting. Each `save:file()` call gives a new handle. |
| `file:u8` `u16` `u32` `u64` `s8` `s16` `s32` `s64` `f32` `f64(offset[, endian])` | Read. |
| `file:get(offset, type[, endian])`, `file:set(offset, type, value[, endian])` | Types: the above plus `i8`-`i64` (= `s8`-`s64`), `float` (= `f32`), `double` (= `f64`). Out-of-range values are an error. |
| `file:bit(offset, bit)`, `file:setBit(offset, bit, on)` | |
| `file:bytes(offset, length)`, `file:setBytes(offset, data)`, `file:find(data[, from])` | `find` returns the offset or nil. |
| `file:str(offset, length[, encoding])` | Stops at the first 0. |
| `file:setStr(offset, length, text[, encoding])` | Zero-pads; longer text is an error. |
| `file:splice(offset, length, data)`, `file:content()`, `file:setContent(data)` | Resize or replace. |
| `file:revision()` | Changes with the content (edits, undo, original view). Key caches on it. |
| `st.transaction(label, fn)` | One undo step, rolled back on error. |

Encodings: `utf8` (default; length in bytes), `utf16` (handle's byte order), `utf16le`, `utf16be` (length in
16-bit units; a character above U+FFFF takes 2).

### Data and logging

| Call | |
|---|---|
| `st.data(path[, optional])` | Editor file. Missing: error, or nil when `optional`. |
| `st.labels(path)` | JSON object from `st.data`, numeric keys as integers, marked with `st.map`. Tries `<dir>/<st.lang>/<file>` first. |
| `st.map(t)` | Marks `t` so option lists use its keys as values. Returns `t`. |
| `st.options(map)` | `{ {value =, label =}, ... }` sorted by value. |
| `st.game_data.read(path[, optional])` | Game file (`"game_data": true`). Missing: error, or nil when `optional`. Max 32 MB. |
| `st.game_data.read(path, {offset = o, length = n, optional = b})` | Only that part, for files of any size. Stops at the end of the file. |
| `st.game_data.list([dir])` | `{ {name =, size =, directory =}, ... }` |
| `print(...)`, `st.log(...)` | Editor log (- button). |
| `st.warn(...)` | Warning in the log. |

### Utilities

| Call | Returns |
|---|---|
| `st.hash.crc32(data[, seed = 0])` | Integer. |
| `st.hash.crc16(data[, init = 0xFFFF])` | Integer, CRC-16/CCITT. |
| `st.hash.adler32(data)` | Integer. |
| `st.hash.murmur3(data[, seed = 0])` | Integer, 32-bit. |
| `st.hash.md5/sha1/sha256(data)`, `.hmac_sha1/hmac_sha256(key, data)` | Raw bytes (`st.hex` for text). |
| `st.zlib`, `st.deflate`, `st.gzip`: `.compress(data[, level = 6])`, `.decompress(data)` | `st.deflate.decompress(data, {dictionary = d})` for preset dictionaries. |
| `.decompress(data, {prefix = n})`, `.decompress(data, {offset = o, length = n})` | Only that part of the inflated data, for saves larger than the script memory limit. |
| `.patch(packed, offset, bytes[, level = 6])`, `.patch(packed, {{offset, bytes}, ...}[, level])` → packed | Inflates, writes each piece and deflates again, outside the script's memory. The last result stays inflated, so patching it again skips the inflate. |
| `st.zstd.compress(data[, level = 3])`, `.decompress(data[, {dict, ...}])` | |
| `st.crypto.aes_encrypt/aes_decrypt(mode, key, data[, iv])` | `ecb`, `cbc`, `ctr`. No padding. |
| `st.crypto.aes_cmac(key, data)`, `st.crypto.xor(data, key)` | Raw bytes. |
| `st.crypto.pbkdf2(hash, password, salt, iterations, length)` | `sha1` or `sha256`, raw bytes. |
| `st.format.sarc(data)` | `{[name] = data}` |
| `st.format.byml(data)` | Lua tables. |
| `st.format.msbt(data[, raw])` | `{[label] = text}`; `raw = true` keeps control tags. |
| `st.hex(data)`, `st.unhex(text)` | Lower-case hex. |
| `st.json.decode(text)`, `st.json.encode(value[, pretty])`, `st.json.null` | Keys 1..n encode as an array, string keys as an object, an empty table as `{}`. |
| `st.zip.read(data)`, `st.zip.write(entries)` | Entries: `{ {name =, data =}, ... }` |
| `st.lzstring.compress_base64(text)`, `.decompress_base64(text)` | RPG Maker MV. |

Decompression output (zlib, deflate, gzip, zstd, zip) is capped at 128 MB.

### Modules

`require(name)` loads `name.lua` (`a.b` → `a/b.lua`) from the editor, then its dependencies, then `_lib`.
`_lib` is `editors/_lib` in the app's data folder (for the CLI: `_lib` next to the editor folder), for modules
shared by hand-installed editors. Names starting with `st.` are built in:

| Module | |
|---|---|
| `st.gvas` | Unreal: `open(file)` → file or view + packing name, `parse(file)` → property tree, `bind(file, node)`. |
| `st.es3` | Easy Save 3: `open(data[, password])` → `{text =, encrypted =, gzip =}`, `decode(data[, password])` → text, `encrypted(data)`, `encode(text[, password, {gzip = true}])`. Default ES3 password: `"password"`. |
| `st.memfile` | `view(file, unpack, pack[, label])`: edit packed data with the file API. `new(data[, label])`: plain bytes. |
| `st.cartridge` | GBA/DS: `size(file)` without emulator footer, `footer(file)` → `"desmume"` or nil, `fits(file, sizes...)`. |

`st.memfile` views: `unpack(raw)` → data or nil, reason; `pack(data, raw)` → raw. Views are cached per file name
and label, so give each packing its own label. `View:setStr` errors on long text like `file:setStr`;
`View:text` bindings cut long text at a character boundary instead.

### Sandbox

| | |
|---|---|
| Libraries | `string`, `table`, `math`, `utf8`, `coroutine`, base. `string.pack`/`unpack` work. |
| Removed | `dofile`, `loadfile`, `load`, `collectgarbage`, `string.dump`. No `io`, `os`, `debug`, `package`, network. |
| Memory | 64 MB per editor. |
| Instructions | 200 million per call (`build`, a button, a write). |

## Packages

| Limit | |
|---|---|
| Files | 512 |
| File size | 16 MB |
| Package size | 32 MB |

A package with `"kind": "library"` holds Lua modules for other editors and needs no `games` or `main.lua`.
savetinker-editors has `community.json-tree` and `community.save-formats` (INI, ds_map, MessagePack, protobuf,
BinaryFormatter, pickle, Godot, and a tree view).

## Save files

- GBA/DS saves (`.sav`, `.srm`, `.sa1`, `.dsv`, `.fla`, `.eep`, `.sra`) appear as `save.bin`.
- Added saves keep their file names. Until linked to a game, they open only with generic editors.
- Saves over 8 MB load each file only when the editor asks for it. Only edited files are written.

## Repositories

A repository is a `repo.json` served over https, written by `savetinker-cli pack`. Zips go to
`editors/<id>-<version>.zip`; `pack` does not delete old ones.

```json
{
  "name": "My Editors",
  "maintainer": "you",
  "homepage": "https://github.com/you/editors",
  "description": "Editors for ...",
  "api_version": 1,
  "platforms": ["switch", "3ds"],
  "editors": [
    {
      "id": "author.game-name",
      "name": "Game Name Editor",
      "description": "Gold and items.",
      "version": "1.0.0",
      "api_version": 1,
      "authors": ["you"],
      "source": "https://github.com/...",
      "games": [{"platform": "switch", "title_id": "0100ABCD00000000"}],
      "dependencies": ["author.shared-lib"],
      "download": "editors/author.game-name-1.0.0.zip",
      "sha256": "...",
      "size": 12345,
      "changelog": "Fixed gold.",
      "updated": "2026-01-31"
    }
  ],
  "libraries": [
    {"id": "author.shared-lib", "name": "Shared", "version": "1.0.0", "kind": "library", "download": "...", "sha256": "..."}
  ]
}
```

| Key | |
|---|---|
| `name` | Required. |
| `maintainer`, `homepage`, `description` | Shown in the Repositories tab. |
| `platforms` | Filled in from the games. |
| `editors[]`, `libraries[]` | Libraries need `"kind": "library"` and are kept apart because older apps reject entries without games. |
| `download` | Relative paths resolve against the `repo.json` URL. |
| `sha256`, `size` | Entries without `sha256` cannot be installed. |
| `changelog`, `updated` | Free text, shown with the entry. `pack` keeps them while the version is unchanged. |

An entry that fails to parse is skipped; the rest of the repository still loads.
