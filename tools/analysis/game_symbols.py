#!/usr/bin/env python3
"""Name every function of one of the three games and say which library it is in.

Writes `ADDRESS SIZE NAME LIBRARY` per function (hex address and size, the
function as `qilin cfg` finds it), for the other scripts and for reading the
code:

  * Wii Sports and Wii Play: their decompilations (third_party/ogws,
    third_party/rhae) are of exactly these builds, so a decomp symbol at a
    function's start names it, and the decomp's splits (which source file each
    address range is) give its library. Code the splits don't cover (Wii
    Play's game code) takes the library on both sides of it, or the game's.
  * Any game: a function still unnamed takes the name of a function of another
    game (--ref, a list this script wrote) with the same size and the same
    code, compared with addresses masked out (code_hash), when exactly one
    name has that code. With no decomp (Wii Sports Resort) the library comes
    with the name, and tools/analysis/identify_libraries.py --game resort
    cuts the text into libraries from these and its other evidence.

Usage:
  game_symbols.py --qilin build/qilin --game sports --dol <disc>/sys/main.dol -o symbols-sports.txt [--ref other.txt ...]

The output is derived from the game binary: keep it out of git.
"""
import argparse
import bisect
import collections
import hashlib
import json
import os
import re
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import games  # noqa: E402

SYMBOL = re.compile(r"^(\S+) = (\.init|\.text):0x([0-9A-Fa-f]+); // type:function size:0x([0-9A-Fa-f]+)")
SPLIT_TEXT = re.compile(r"^\s+(\.init|\.text)\s+start:0x([0-9A-Fa-f]+) end:0x([0-9A-Fa-f]+)")
UNNAMED = re.compile(r"^(fn|func|gap|lbl|sub)_[0-9A-Fa-f_]+(text)?$|^gap_")
GAME = "Game"


def library_of_unit(unit):
    """A decomp source file's library, in the names the symbol lists use."""
    p = unit.split("/")
    top = p[0]
    if top == "revolution":
        if p[1].startswith("NdevExi2A"):
            return "NdevExi2A"
        return "HBM" if p[1] == "hbm" else "RVL/" + p[1].upper()
    if top == "nw4r":
        return "NW4R/" + p[1]
    if top == "egg":
        return "EGG/" + p[1]
    if top == "NdevExi2A":
        return "NdevExi2A"
    if top in ("MSL", "MSL_C") or unit.startswith("PowerPC_EABI_Support/MSL"):
        return "MSL"
    if top == "runtime" or unit.startswith("PowerPC_EABI_Support/Runtime"):
        return "Runtime"
    if top == "MetroTRK" or unit.startswith("PowerPC_EABI_Support/MetroTRK"):
        return "MetroTRK"
    if top in ("RVLFaceLib", "RVLFaceLibrary"):
        return "RFL"
    if top == "homebuttonMiniLib":
        return "HBM"
    if top == "Pack" and len(p) > 2:
        if p[1] in ("RPSports", "RPParty", "RPResort"):
            return GAME
        return "RP/" + p[1][2:]  # RPKernel -> RP/Kernel
    if unit in ("main.cpp", "Pack/main.cpp"):
        return GAME
    return "?" + unit


def load_decomp(path):
    names = {}
    for line in open(os.path.join(path, "symbols.txt")):
        m = SYMBOL.match(line)
        if m:
            names[int(m[3], 16)] = (m[1], int(m[4], 16))
    units, unit = [], None
    for line in open(os.path.join(path, "splits.txt")):
        if line[:1] not in ("", " ", "\t") and line.rstrip().endswith(":") and not line.startswith("Sections"):
            unit = line.rstrip()[:-1]
        m = SPLIT_TEXT.match(line)
        if m and unit:
            units.append((int(m[2], 16), int(m[3], 16), library_of_unit(unit)))
    units.sort()
    return names, units


class Dol:
    def __init__(self, path):
        self.data = open(path, "rb").read()
        d = self.data
        self.sections = []
        for i in range(18):
            off, addr, size = (struct.unpack(">I", d[o + 4 * i:o + 4 * i + 4])[0] for o in (0, 0x48, 0x90))
            if size:
                self.sections.append((i < 7, off, addr, size))
        self.sha256 = hashlib.sha256(d).hexdigest()

    def words(self, lo, hi):
        for text, off, addr, size in self.sections:
            if addr <= lo and hi <= addr + size:
                return struct.unpack(f">{(hi - lo) // 4}I", self.data[off + lo - addr:off + hi - addr])
        raise ValueError(f"{lo:08X}-{hi:08X} isn't in one section")


# D-form instructions whose 16-bit field can be an address (or an offset that moves between builds).
D_FORM = set(range(32, 56)) | {14, 15, 24, 25}
PSQ = {56, 57, 60, 61}
# Functions shorter than this (a getter, `li r3,1; blr`) are the same code under many names: none is ported.
MIN_PORT = 0x10


def code_hash(words):
    """The function's code with what the linker or a struct layout decides masked: unconditional branch
    targets, and the 16-bit field of address-forming and memory instructions (but stack
    offsets from r1 and small constants loaded with li). Same hash, same code at another address."""
    h = hashlib.sha1()
    for w in words:
        op, ra = w >> 26, (w >> 16) & 31
        if op == 18:
            w &= 0xFC000003  # b, bl: a tail call's or call's target is the linker's
        elif op == 16 and w & 2:
            w &= 0xFFFF0003
        elif op in D_FORM and not (ra == 1 or (op == 14 and ra == 0)):
            w &= 0xFFFF0000
        elif op in PSQ and ra != 1:
            w &= 0xFFFFF000
        h.update(struct.pack(">I", w))
    return h.hexdigest()[:16]


def cfg_functions(qilin, dol_path, cache=None):
    if cache and os.path.exists(cache):
        cfg = json.load(open(cache))
    else:
        with tempfile.TemporaryDirectory() as tmp:
            out = cache or os.path.join(tmp, "cfg.json")
            r = subprocess.run([qilin, "cfg", dol_path, "--json", out], capture_output=True, text=True)
            if r.returncode != 0:
                sys.exit(f"qilin cfg failed: {r.stderr}")
            cfg = json.load(open(out))
    return sorted((int(f["start"], 16), int(f["end"], 16)) for f in cfg["functions"])


def read_list(path):
    out = []
    for line in open(path):
        if line.startswith("#") or not line.strip():
            continue
        a, s, name, lib = line.split()[:4]
        out.append((int(a, 16), int(s, 16), name, lib))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--qilin", required=True)
    ap.add_argument("--game", required=True, choices=list(games.GAMES))
    ap.add_argument("--dol", required=True)
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("--ref", nargs="*", default=[], help="(list, main.dol) pairs: list=dol, to port names by code")
    ap.add_argument("--cfg-cache", help="keep qilin cfg's JSON here (and reuse it)")
    ap.add_argument("--hashes-out", help="also write each function's code hash (for --ref of another game)")
    args = ap.parse_args()
    g = games.game(args.game)
    dol = Dol(args.dol)
    if dol.sha256 != g["sha256"]:
        sys.exit(f"{args.dol} isn't {g['title']} ({g['id']} revision {g['revision']}): SHA-256 {dol.sha256}")
    funcs = cfg_functions(args.qilin, args.dol, args.cfg_cache)
    hashes = {s: code_hash(dol.words(s, e)) for s, e in funcs}

    names, libs, how = {}, {}, collections.Counter()
    disagree = []
    if g["decomp"]:
        dnames, units = load_decomp(g["decomp"])
        starts = [u[0] for u in units]
        for s, e in funcs:
            if s in dnames:
                n, size = dnames[s]
                if size != e - s:
                    disagree.append((s, e - s, size, n))
                if not UNNAMED.match(n):
                    names[s] = n
                    how["decomp"] += 1
            i = bisect.bisect_right(starts, s) - 1
            if i >= 0 and units[i][0] <= s < units[i][1]:
                libs[s] = units[i][2]
        # Code outside the splits: the library on both sides of it; after the last split, the game.
        order = [s for s, _ in funcs]
        known = [k for k, s in enumerate(order) if s in libs]
        for a, b in zip(known, known[1:]):
            fill = libs[order[a]] if libs[order[a]] == libs[order[b]] else None
            for k in range(a + 1, b):
                libs[order[k]] = fill or libs[order[a]]
                how["library from the neighbours" if fill else "library from the one before"] += 1
        for k in range(known[-1] + 1, len(order)):
            if order[k] >= units[-1][1]:
                libs[order[k]] = GAME
        decomp_only = sorted(set(dnames) - set(order))
        cfg_only = [s for s in order if s not in dnames]
    else:
        decomp_only = cfg_only = []

    # Names (and, without a decomp, libraries) by code from the other games.
    by_code = collections.defaultdict(set)
    for ref in args.ref:
        lst, ref_dol = ref.split("=", 1)
        rd = Dol(ref_dol)
        for a, size, name, lib in read_list(lst):
            if not name.startswith("fn_"):
                by_code[(size, code_hash(rd.words(a, a + size)))].add((name, lib))
    for s, e in funcs:
        if s in names or e - s < MIN_PORT:
            continue
        cands = by_code.get((e - s, hashes[s]))
        if cands and len({n for n, _ in cands}) == 1:
            n, lib = next(iter(cands))
            names[s] = n
            how["by code"] += 1
            if s not in libs:
                libs[s] = lib
        elif cands:
            how["ambiguous by code"] += 1
            if s not in libs and len({lib for _, lib in cands}) == 1:
                libs[s] = next(iter(cands))[1]

    with open(args.out, "w", newline="\n") as f:
        f.write(f"# {g['title']}, disc {g['id']} revision {g['revision']}: every function qilin cfg finds.\n"
                f"# Written by tools/analysis/game_symbols.py (derived from the game: keep out of git).\n"
                f"# ADDRESS SIZE NAME LIBRARY (hex address and size; fn_<address> where nothing names it;\n"
                f"# library '-' where only identify_libraries.py's cut decides it)\n")
        for s, e in funcs:
            f.write(f"{s:08X} {e - s:X} {names.get(s, f'fn_{s:08X}')} {libs.get(s, '-')}\n")
    if args.hashes_out:
        with open(args.hashes_out, "w", newline="\n") as f:
            for s, e in funcs:
                f.write(f"{s:08X} {e - s:X} {hashes[s]}\n")

    total = len(funcs)
    print(f"{g['title']}: {total} functions, {len(names)} named ({', '.join(f'{k} {v}' for k, v in how.items())}), "
          f"{sum(1 for s, _ in funcs if s in libs)} with a library")
    if g["decomp"]:
        print(f"decomp: {len(decomp_only)} function starts qilin doesn't find, {len(cfg_only)} qilin finds that the decomp hasn't, "
              f"{len(disagree)} of different size")
        for s in decomp_only[:40]:
            print(f"  decomp only {s:08X} {dnames[s][0]} size {dnames[s][1]:X}")
        for s in cfg_only[:40]:
            print(f"  qilin only  {s:08X}")
        for s, ours, theirs, n in disagree[:40]:
            print(f"  size        {s:08X} qilin {ours:X} decomp {theirs:X} {n}")
    lib_count = collections.Counter(libs.get(s, "-") for s, _ in funcs)
    print("libraries: " + ", ".join(f"{k} {v}" for k, v in sorted(lib_count.items())))
    return 0


if __name__ == "__main__":
    sys.exit(main())
