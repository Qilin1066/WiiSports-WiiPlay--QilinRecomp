#!/usr/bin/env python3
"""Where each of the runtime's replacements sits in one of the three games, and which
replaced functions the game needs that the runtime doesn't have yet.

The runtime binds a replacement to an address ({0x8xxxxxxx, "name", fn} in rp/src,
written for the base it was seeded from). For each such entry this finds the function
of the same name in the game's symbol list (game_symbols.py / identify_libraries.py
--names-out), or else the one with the same code as the base's function at that
address (--base-dol), and says whether the game's code is the same as the base's:

  same      the same instructions (addresses, branch targets and memory offsets masked)
  layout    the same instructions but other memory offsets (a structure or a global moved)
  differs   other code: the replacement must be checked against this one

Then it lists the functions in the plan's replace ranges that lifted code calls and
that no entry names: the ones still to write (or to answer generically).

  replacement_map.py --game sports --symbols symbols-sports.txt --cfg cfg.json --dol main.dol
      [--base-dol punchout/main.dol --base-cfg punchout-cfg.json]

The output is derived from the games: keep it out of git.
"""
import argparse
import collections
import glob
import hashlib
import json
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import game_symbols as gs  # noqa: E402
import games  # noqa: E402


def layout_hash(words):
    """code_hash, keeping memory offsets from registers other than the small-data bases and lis results."""
    h = hashlib.sha1()
    lis = set()
    for w in words:
        op, rd, ra = w >> 26, (w >> 21) & 31, (w >> 16) & 31
        if op == 18:
            w &= 0xFC000003
        elif op == 15 and ra == 0:
            w &= 0xFFFF0000
            lis.add(rd)
            h.update(struct.pack(">I", w))
            continue
        elif op in gs.D_FORM and (ra in (2, 13) or ra in lis):
            w &= 0xFFFF0000
        h.update(struct.pack(">I", w))
        if op not in (36, 37, 38, 39, 44, 45, 47, 52, 53, 54, 55):
            lis.discard(rd)
    return h.hexdigest()[:16]


def compare(a_words, b_words):
    if len(a_words) == len(b_words) and gs.code_hash(a_words) == gs.code_hash(b_words):
        return "same" if layout_hash(a_words) == layout_hash(b_words) else "layout"
    return f"differs ({len(a_words) * 4:#x} -> {len(b_words) * 4:#x} bytes)"


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--game", required=True, choices=list(games.GAMES))
    ap.add_argument("--symbols", required=True)
    ap.add_argument("--cfg", required=True, help="qilin cfg --json of the game")
    ap.add_argument("--dol", required=True)
    ap.add_argument("--base-dol", help="main.dol of the build the replacements' addresses are for")
    ap.add_argument("--base-cfg", help="qilin cfg --json of that build")
    ap.add_argument("--sources", default=os.path.join(games.ROOT, "rp", "src"))
    args = ap.parse_args()
    g = games.game(args.game)
    dol = gs.Dol(args.dol)
    syms = gs.read_list(args.symbols)
    by_name = collections.defaultdict(list)
    by_code = collections.defaultdict(list)
    for a, size, name, lib in syms:
        by_name[name.rstrip("?")].append((a, size))
        if size >= gs.MIN_PORT:
            by_code[(size, gs.code_hash(dol.words(a, a + size)))].append((a, size, name))
    entries = {}
    for src in sorted(glob.glob(os.path.join(args.sources, "*.cpp"))):
        for addr, name in re.findall(r'\{0x(8[0-9A-Fa-f]{7})u?,\s*"([^"]+)"', open(src, encoding="utf-8").read()):
            entries[int(addr, 16)] = (name, os.path.basename(src))
    base, base_end = None, {}
    if args.base_dol and args.base_cfg:
        base = gs.Dol(args.base_dol)
        base_end = {int(f["start"], 16): int(f["end"], 16) for f in json.load(open(args.base_cfg))["functions"]}

    print(f"# {g['title']}: the runtime's replacements (rp/src) in this game")
    print("# base address, entry name, source, game address, game name, code against the base")
    found = set()
    for addr in sorted(entries):
        name, src = entries[addr]
        key = name.split(" ")[0]
        bw = base.words(addr, base_end[addr]) if base and addr in base_end else None
        hit, how = None, ""
        if len(by_name.get(key, [])) == 1:
            hit, how = by_name[key][0], "name"
        elif bw is not None and len(by_code.get((len(bw) * 4, gs.code_hash(bw)), [])) == 1:
            a, size, n = by_code[(len(bw) * 4, gs.code_hash(bw))][0]
            hit, how = (a, size), f"code ({n})"
        if not hit:
            print(f"{addr:08X}\t{name}\t{src}\t-\t-\tnot found")
            continue
        found.add(hit[0])
        a, size = hit
        verdict = compare(bw, dol.words(a, a + size)) if bw is not None else "?"
        print(f"{addr:08X}\t{name}\t{src}\t{a:08X}\tby {how}\t{verdict}")

    # Replaced functions lifted code calls that no entry covers.
    plan = []
    for line in open(g["plan"]):
        if line.startswith("#") or not line.strip():
            continue
        s, e, kind, lib = line.rstrip("\n").split("\t")
        plan.append((int(s, 16), int(e, 16), kind, lib))

    def decide(x):
        best = None
        for s, e, kind, lib in plan:
            if s <= x < e and (best is None or e - s < best[1] - best[0]):
                best = (s, e, kind, lib)
        return best[2:] if best else ("lift", "")
    names = {a: n for a, _, n, _ in syms}
    called = collections.defaultdict(set)
    for f in json.load(open(args.cfg))["functions"]:
        caller = int(f["start"], 16)
        if decide(caller)[0] != "lift":
            continue
        for t in f.get("calls", []) + f.get("tails", []):
            t = int(t, 16)
            if decide(t)[0] == "replace" and t not in found:
                called[t].add(caller)
    print()
    print(f"# Replaced functions lifted code calls that no entry covers: {len(called)}")
    by_lib = collections.defaultdict(list)
    for t in sorted(called):
        by_lib[decide(t)[1]].append(t)
    for lib, ts in sorted(by_lib.items()):
        print(f"## {lib}: {len(ts)}")
        for t in ts:
            print(f"{t:08X}\t{names.get(t, '?')}\tcalled from {len(called[t])} functions")
    return 0


if __name__ == "__main__":
    sys.exit(main())
