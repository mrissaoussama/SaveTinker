# Changelog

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
