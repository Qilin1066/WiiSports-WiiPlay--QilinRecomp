#!/usr/bin/env python3
"""Find calls from lifted code that would stop the game: into replaced
functions with no replacement, and into dropped code.

A function in a "replace" range of the library plan runs only if rp/src
provides it (a {0x8xxxxxxx, "name", fn} entry); otherwise the call stops the
game with an error naming it. This lists every such function that lifted code
calls directly, with its callers, so they can be written before the game gets
there. Calls through function pointers aren't in the call graph; with --dol,
the pointers themselves are checked: every function whose address lifted code
builds (lis with addi or ori), and every function a data word points at, in
libraries other than those given with --internal (libraries whose tables only
their own replaced code reads). Lifted code calling dropped code (which isn't translated at all) is
reported too: such a function needs a replace range in the plan
(identify_libraries.py's overrides) and a replacement.

  qilin cfg <main.dol> --json cfg.json
  tools/analysis/check_replacements.py cfg.json --game sports|play|resort [--dol main.dol] [--coverage coverage.txt]

The narrowest plan range holding an address decides it, as in qilin lift.
With --coverage and --dol, check that every unknown word from `qilin coverage
--list` is accounted for by the plan or a known embedded data range. Exit
status 1 for an uncovered target or word.
"""
import argparse
import hashlib
import json
import os
import pathlib
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import games  # noqa: E402

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cfg", help="qilin cfg --json output")
    ap.add_argument("--game", required=True, choices=list(games.GAMES))
    ap.add_argument("--plan", help="the plan (default: the game's, data/<ID>/plan.tsv)")
    ap.add_argument("--sources", default=str(ROOT / "rp/src"))
    ap.add_argument("--dol", help="main.dol: also check function pointers (addresses built by lifted code, data words)")
    ap.add_argument("--coverage", type=pathlib.Path, help="qilin coverage --list output: check unknown words against the plan")
    ap.add_argument("--internal", action="append",
                    default=["RVL/BTE", "RVL/WUD", "RVL/USB", "RVL/WPAD", "RVL/OS", "RVL/VI", "RVL/NAND", "RVL/DVD",
                             "RVL/NWC24", "RVL/NCD", ".init"],
                    help="a library (prefix) whose data tables only its own replaced code reads")
    args = ap.parse_args()
    game = games.game(args.game)
    args.plan = args.plan or game["plan"]
    if args.coverage:
        if not args.dol:
            ap.error("--coverage requires --dol")
        with open(args.dol, "rb") as dol:
            if hashlib.sha256(dol.read()).hexdigest() != game["sha256"]:
                ap.error("--coverage requires the supported revision of the selected game")

    plan = []
    for line in open(args.plan):
        if line.startswith("#") or not line.strip():
            continue
        start, end, kind, library = line.rstrip("\n").split("\t")
        plan.append((int(start, 16), int(end, 16), kind, library))

    def decide(address):
        best = None
        for start, end, kind, library in plan:
            if start <= address < end and (best is None or end - start < best[1] - best[0]):
                best = (start, end, kind, library)
        return (best[2], best[3]) if best else ("lift", "")

    provided = set()
    for source in pathlib.Path(args.sources).glob("*.cpp"):
        provided.update(int(m, 16) for m in re.findall(r"\{0x(8[0-9A-Fa-f]{7})u?,\s*\"", source.read_text()))
    # Replacements by the SDK's name ({"name", fn} in an Hle table), at
    # the game's addresses from sdk_symbols.inc.
    column = ["sports", "play", "resort"].index(args.game)
    addresses = {}
    for name, *cols in re.findall(r'\{"(\w+)",\s*\{(0x[0-9A-Fa-f]+)u?,\s*(0x[0-9A-Fa-f]+)u?,\s*(0x[0-9A-Fa-f]+)u?\}\}',
                                  (pathlib.Path(args.sources) / "sdk_symbols.inc").read_text()):
        addresses[name] = int(cols[column], 16)
    wrong = []
    # mtxtag::replacements takes the native matrix loader's address from the game's description.
    description = (ROOT / "rp/games" / f"{game['id']}.cpp").read_text(encoding="utf-8")
    for loader in re.findall(r"\.gx_load_pos_mtx_imm\s*=\s*0x([0-9A-Fa-f]+)", description):
        address = int(loader, 16)
        if address:
            provided.add(address)
            if decide(address)[0] != "replace":
                wrong.append(f"  {address:08X}  GXLoadPosMtxImm (game description): {decide(address)[0]}: {decide(address)[1]}")
    for source in sorted(pathlib.Path(args.sources).glob("*.cpp")):
        for table in re.findall(r"(?:const|constexpr) Hle \w+\[\] = \{(.*?)\n\};", source.read_text(), re.S):
            for name in re.findall(r'\{"(\w+)",', table):
                a = addresses.get(name, 0)
                if not a:
                    continue  # not in this game
                provided.add(a)
                if decide(a)[0] != "replace":
                    wrong.append(f"  {a:08X}  {name} ({source.name}): {decide(a)[0]}: {decide(a)[1]}")
    if wrong:
        print(f"{len(wrong)} replacements are at addresses the plan doesn't replace")
        print("\n".join(wrong))

    missing = {}
    for f in json.load(open(args.cfg))["functions"]:
        caller = int(f["start"], 16)
        if decide(caller)[0] != "lift":
            continue
        targets = f.get("calls", []) + f.get("tails", [])
        if "falls_into" in f:
            targets.append(f["falls_into"])
        for callee in (int(c, 16) for c in targets):
            kind, library = decide(callee)
            if (kind == "replace" and callee not in provided) or kind == "drop":
                missing.setdefault(callee, (f"{kind}: {library}", set()))[1].add(caller)

    print(f"{len(provided)} replacements provided; {len(missing)} functions called by lifted code are dropped or have none")
    for callee, (library, callers) in sorted(missing.items()):
        print(f"  {callee:08X}  {library}: called from {' '.join(f'{c:08X}' for c in sorted(callers))}")
    pointed = check_pointers(args, decide, provided) if args.dol else {}
    unknown = []
    if args.coverage:
        coverage = args.coverage.read_text(encoding="utf-8")
        counts = [int(n) for n in re.findall(r"^text\d+ .*\bunknown (\d+) ", coverage, re.M)]
        spans = [(int(lo, 16), int(hi, 16)) for lo, hi in re.findall(r"^  ([0-9A-F]{8})-([0-9A-F]{8}) \(\d+ words\)$", coverage, re.M)]
        if not counts or sum(counts) != sum((hi - lo) // 4 for lo, hi in spans):
            ap.error("--coverage requires the complete output of qilin coverage --list")
        # The boot ROM/BSS tables and debugger string live in text sections but hold data (docs/dol-analysis.md).
        embedded_data = {word for lo, hi in game["text_data"] for word in range(lo, hi, 4)}
        unknown = [address for lo, hi in spans for address in range(lo, hi, 4)
                   if address not in embedded_data and decide(address)[0] == "lift"]
        print(f"{len(unknown)} of {sum(counts)} unknown words are unaccounted for")
        for address in unknown:
            print(f"  {address:08X}  lift: {decide(address)[1]}")
    return 1 if missing or pointed or wrong or unknown else 0


def check_pointers(args, decide, provided):
    import bisect
    import struct
    dol = open(args.dol, "rb").read()
    sections = []
    for i in range(18):
        offset, address, size = (struct.unpack_from(">I", dol, base + 4 * i)[0] for base in (0, 0x48, 0x90))
        if size:
            sections.append((address, size, offset, i < 7))
    functions = sorted((int(f["start"], 16), int(f["end"], 16)) for f in json.load(open(args.cfg))["functions"])
    starts = [s for s, _ in functions]
    start_set = set(starts)

    def owner(a):
        i = bisect.bisect_right(starts, a) - 1
        return functions[i][0] if i >= 0 and functions[i][0] <= a < functions[i][1] else None

    def unanswered(v):
        kind, library = decide(v)
        return v in start_set and ((kind == "replace" and v not in provided) or kind == "drop")

    found = {}
    for address, size, offset, text in sections:
        high = {}
        for o in range(0, size - 3, 4):
            a, w = address + o, struct.unpack_from(">I", dol, offset + o)[0]
            if not text:
                if unanswered(w) and not any(decide(w)[1].startswith(lib) for lib in args.internal) and not decide(w)[1].startswith("MetroTRK"):
                    found.setdefault(w, []).append(f"data {a:08X}")
                continue
            op = w >> 26
            if op == 15 and (w >> 16) & 31 == 0:
                high[(w >> 21) & 31] = ((w & 0xFFFF) << 16, a)
            elif op in (14, 24):
                ra = (w >> 16) & 31 if op == 14 else (w >> 21) & 31
                imm = (w & 0xFFFF) - (0x10000 if op == 14 and w & 0x8000 else 0)
                if ra in high and a - high[ra][1] <= 64:
                    v = (high[ra][0] + imm) & 0xFFFFFFFF
                    by = owner(a)
                    if unanswered(v) and by is not None and decide(by)[0] == "lift":
                        found.setdefault(v, []).append(f"code {a:08X}")
    print(f"{len(found)} functions lifted code or data points at are dropped or have no replacement")
    for v, where in sorted(found.items()):
        print(f"  {v:08X}  {decide(v)[0]}: {decide(v)[1]}: {' '.join(where[:6])}")
    return found


if __name__ == "__main__":
    sys.exit(main())
