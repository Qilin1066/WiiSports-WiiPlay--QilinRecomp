# Wii Sports decompilation (ogws): symbols and splits

From [kiwi515/ogws](https://github.com/kiwi515/ogws) (also doldecomp/ogws) at commit `27fa94a593096eed7442efc4e70981fd52025b9c`, a work-in-progress matching decompilation of Wii Sports. Licence: **CC0 1.0** (`LICENSE`).

`RSPE01_01/` is its configuration for the US release, revision 1 (main.dol SHA-1 `8bb422971b88b5551a37de98db69557df7b46637`, `build.sha1`): exactly the build this project lifts.

| File | What |
|---|---|
| `RSPE01_01/symbols.txt` | Every symbol of the build: name, section, address, type, size (14,122 functions, 7,553 of them named) |
| `RSPE01_01/splits.txt` | Which address ranges belong to which source file; they cover all of the text |
| `RSPE01_01/config.yml`, `build.sha1` | The decomp's build configuration and the hash it checks |

`tools/analysis/game_symbols.py` names Wii Sports' functions from these by address, and gives each its library from the splits; through code comparison the names reach Wii Play and Wii Sports Resort too. The files are unchanged copies; update them by copying the decomp's `config/RSPE01_01/` again and noting the new commit here.
