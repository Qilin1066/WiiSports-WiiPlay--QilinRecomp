# Wii Sports decompilation (ogws): symbols and splits

From [kiwi515/ogws](https://github.com/kiwi515/ogws) (also doldecomp/ogws) at commit `27fa94a593096eed7442efc4e70981fd52025b9c`, a work-in-progress matching decompilation of Wii Sports. Licence: **CC0 1.0** (`LICENSE`).

`RSPE01_01/` is its configuration for the US release, revision 1 (main.dol SHA-1 `8bb422971b88b5551a37de98db69557df7b46637`, `build.sha1`): exactly the build this project lifts.

`RSPE01_00/` is its configuration for the US release, revision 0 (main.dol SHA-1 `affe3e260e4ebf99f13ef291c9504de1bd0bb7ec`, `build.sha1`), from the same commit and under the same CC0 licence: a build this project has never played, described from these files (`rp/games/RSPE01_00.cpp`; its SDK shapes' provenance in `tools/analysis/sdk_fingerprints.py`), so that `qilin identify` and `qilin sdk` can name it. It can't be built until it has a library plan of its own (`data/RSPE01_00/plan.tsv`).

| File | What |
|---|---|
| `RSPE01_01/symbols.txt` | Every symbol of the build: name, section, address, type, size (14,122 functions, 7,553 of them named) |
| `RSPE01_01/splits.txt` | Which address ranges belong to which source file; they cover all of the text |
| `RSPE01_01/config.yml`, `build.sha1` | The decomp's build configuration and the hash it checks |
| `RSPE01_00/symbols.txt`, `splits.txt`, `config.yml`, `build.sha1` | The same for revision 0 (13,804 functions, about 2,800 of them named) |

`tools/analysis/game_symbols.py` names Wii Sports' functions from these by address, and gives each its library from the splits; through code comparison the names reach Wii Play and Wii Sports Resort too. The files are unchanged copies; update them by copying the decomp's `config/RSPE01_01/` and `config/RSPE01_00/` again and noting the new commit here.
