# Wii Play decompilation (Rhae): symbols and splits

From [akiramusic000/Rhae](https://github.com/akiramusic000/Rhae) at commit `182cf1a172a944a088fd69b1cd84e3d0c21e0bd5`, a work-in-progress decompilation of Wii Play. Licence: **CC0 1.0** (`LICENSE`).

`RHAE01_01/` is its configuration for the US release, revision 1 (main.dol SHA-1 `0da5e7e51135219f580ad011d1b635bc83569bb9`, `build.sha1`): exactly the build this project lifts.

| File | What |
|---|---|
| `RHAE01_01/symbols.txt` | Every symbol of the build: name, section, address, type, size (13,067 functions, 7,190 of them named) |
| `RHAE01_01/splits.txt` | Which address ranges belong to which source file: the libraries and the RP engine, not yet the game's own code (from `801C28DC`) |
| `RHAE01_01/config.yml`, `build.sha1` | The decomp's build configuration and the hash it checks |

`tools/analysis/game_symbols.py` names Wii Play's functions from these by address, and gives each its library from the splits. The files are unchanged copies; update them by copying the decomp's `config/RHAE01_01/` again and noting the new commit here.
