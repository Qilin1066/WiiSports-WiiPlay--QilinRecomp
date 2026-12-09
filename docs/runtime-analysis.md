# Runtime analysis: hardware access, exceptions, timing (roadmap step 1)

What the runtime has to provide beyond the replaced libraries' APIs, found in each game's code before any of it runs. Each of the three games (`RSPE01`, `RHAE01`, `RZTE01`) is analysed on its own `main.dol`; what is found becomes that game's description (`rp/games/<id>.cpp`, `docs/runtime.md`) and library plan (`data/<id>/plan.tsv`).

## Hardware access

`tools/analysis/hardware_access.py` traces the base register of every load, store and cache-block instruction back through its function (`lis`, `addi`, `ori`, register copies, and loads of a pointer variable whose initial value is in the DOL) and classifies the addresses it can resolve:

```sh
python3 tools/analysis/hardware_access.py --qilin build/qilin --dol path/to/main.dol [--list]
```

| Class | Addresses |
|---|---|
| wgpipe | `0xCC008000`: the GX write-gather pipe (the command FIFO) |
| hw-legacy | `0xCC000000`–`0xCC00FFFF` otherwise: CP, PE, VI, PI, MI, DSP, DI, SI, EXI, AI |
| hw-wii | `0xCD000000`–`0xCD00FFFF`: Hollywood (IPC, GPIO, the Wii's DI/SI/EXI/AI …) |
| mem1-unc / mem2-unc | `0xC0000000`–`0xC17FFFFF`, `0xD0000000`–`0xD3FFFFFF`: MEM1 and MEM2 through their uncached mirrors |
| locked | `0xE0000000`–`0xE0003FFF`: the locked cache |
| lowmem | `0x80000000`–`0x80003FFF`: the OS's globals and the boot information |

Accesses are counted by library of the plan. What it decides for the runtime: a hardware register or mirror touched by lifted code needs native handling; one touched only by replaced or dropped libraries needs none. The trace can't see an address passed in from a caller or computed at run time (`OSPhysicalToUncached`, a FIFO base from `GXInit`): during bring-up every access to a mirror or a hardware register traps with its address. CodeWarrior inlines GX's vertex macros into game code as stores to the write-gather pipe, so lifted code writing `0xCC008000` is expected, and the command-stream decoder handles it.

## C++ exceptions

Whether a game can throw: whether its EABI runtime links `__throw` and an unwinder, and whether any code has `extab`/`extabindex` entries. Without both, the tables are dead data and lifted code needs no unwinding support (`__init_cpp_exceptions` stays lifted and registers its fragment as before).

## Frame timing

What to read in each game's code: how its buffer swap waits for the retrace (every retrace, every second one, or not at all), how its video set-up picks the render mode and refresh rate from the console's settings, and whether gameplay advances per frame or by a measured time step. The runtime retraces at 60 Hz (NTSC, the USA discs' mode), or at the display's refresh when that is a whole multiple of 60 (up to eight times); pictures between frames (`enhancements.md`, B) rest on the game drawing once per retrace.
