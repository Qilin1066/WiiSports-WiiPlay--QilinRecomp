#!/usr/bin/env python3
"""Write recomp/src/sdk_fingerprints.inc: what qilin's SDK matcher (recomp/src/
sdk_match.cpp) finds each SDK function the runtime uses by, in any build of the
games, at lift time.

rp/src/sdk_symbols.inc (tools/analysis/sdk_symbols.py) says where each SDK
function and variable sits in each supported build. This script turns that
table into shapes: for every function of every supported build, the length
and a 64-bit hash of its code with the relocated fields masked out (as
sdk_symbols.py masks them: branch targets, the low halves of addresses,
small-data offsets), and, for a function whose shape isn't unique in its own
build (a one-instruction stub, a function linked twice), its distance from
the nearest unique functions before and after it. No code is copied: only
lengths, hashes and distances.

`qilin lift` (and `qilin sdk`) then finds each function in the main.dol it is
given by those shapes, the game's own builds' first: a shape found exactly
once is the function; one next to a found function is checked where the
distance says. A build whose main.dol is a supported one (by SHA-256) must
come out exactly as the table says (pinned); any other build of the game is
taken unchecked, and lifting stops naming each function it can't find.

Also written: the table itself as pins (each supported build's addresses, for
that check), the variables' recipes (sdk_symbols.py's VARIABLES), and the
builds described without a disc to check them on (DESCRIBED below), whose
addresses come from a decompilation's symbol map and are checked against what
the shapes find when such a disc is lifted.

  python tools/analysis/sdk_fingerprints.py --qilin <qilin> \\
      --dol RSPE01=<disc>/sys/main.dol --dol RHAE01=<disc>/sys/main.dol --dol RZTE01=<disc>/sys/main.dol \\
      --dol RSPP01=<disc>/sys/main.dol [-o recomp/src/sdk_fingerprints.inc]

Each main.dol must be its supported build (the SHA-256 in tools/analysis/games.py). The builds pinned
beside the table's columns (PINNED: Wii Sports' European disc) are pinned where the columns' shapes find
their SDK (`qilin sdk`).
"""
import argparse
import bisect
import hashlib
import json
import pathlib
import re
import struct
import subprocess
import tempfile

import numpy  # (the hashes of every window of the text, at once)

import games as games_py
import sdk_symbols

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent

# The supported builds, in the table's column order (rp/src/sdk_symbols.inc, rp/src/sdk.hpp's kColumns).
BUILDS = [games_py.GAMES["sports"], games_py.GAMES["play"], games_py.GAMES["resort"]]
# Builds described from a decompilation's symbol map, with no disc here to check them on (RSPE01_00: ogws
# config/RSPE01_00 at commit 27fa94a593096eed7442efc4e70981fd52025b9c, the commit RSPE01_01 is from, CC0):
# (disc ID, revision, main.dol's SHA-1 from the decomp's build.sha1, the decomp's config folder,
# the source to name). Their SDK addresses are the map's, by name, for the names the
# column of `like` (a supported build of the same game) has from its own map.
DESCRIBED = [
    ("RSPE01", 0, "affe3e260e4ebf99f13ef291c9504de1bd0bb7ec", ROOT / "third_party/ogws/RSPE01_00",
     "ogws RSPE01_00 symbols.txt", "sports"),
]
# Builds supported from their own disc beside the table's columns: played here, then pinned by their main.dol's
# SHA-256 (games.py key, the source to name). Their pins are where the columns' shapes find each function and
# variable in that main.dol (`qilin sdk`, all of the game's rows, none astray), checked by playing the game; they add
# no shapes, so what the shapes find in every other build is unchanged.
PINNED = [
    ("sports_eur", "Wii Sports (Europe) revision 1: its SDK by the shapes, played"),
    ("resort_eur", "Wii Sports Resort (Europe) revision 1: its SDK by the shapes, played"),
]
HASH_BASE = 0x100000001B3  # the polynomial hash's base (sdk_match.cpp's kBase)
MASK64 = (1 << 64) - 1
MIN_SEARCH_WORDS = 4  # shorter shapes are found only next to a found function (sdk_match.cpp's kMinSearchWords)


def read_table():
    text = (ROOT / "rp/src/sdk_symbols.inc").read_text()
    rows = []
    for m in re.finditer(r'\{"(\w+)", \{((?:0x[0-9A-F]{8}u(?:, )?)+)\}\},', text):
        rows.append((m.group(1), [int(x[2:10], 16) for x in m.group(2).split(", ")]))
    if not rows:
        raise SystemExit("rp/src/sdk_symbols.inc: no rows")
    return rows


def poly(words):
    h = 0
    for w in words:
        h = (h * HASH_BASE + w) & MASK64
    return h


class Text:
    """A main.dol's text sections as masked words, with prefix hashes for any window."""

    def __init__(self, dol):
        self.sections = []
        for a, size, off in dol.text():
            n = size // 4
            prefix = [0] * (n + 1)
            for i, w in enumerate(struct.unpack(">%dI" % n, dol.raw[off:off + n * 4])):
                prefix[i + 1] = (prefix[i] * HASH_BASE + sdk_symbols.mask_word(w)) & MASK64
            self.sections.append((a, n, prefix, numpy.array(prefix, dtype=numpy.uint64)))

    def at(self, addr, n):
        for a, count, prefix, _ in self.sections:
            if a <= addr and addr + 4 * n <= a + 4 * count:
                i = (addr - a) // 4
                return (prefix[i + n] - prefix[i] * pow(HASH_BASE, n, 1 << 64)) & MASK64
        return None

    def count(self, n, h):
        """How many windows of n words hash to h (numpy's uint64 wraps as the hash does)."""
        hits = 0
        p = numpy.uint64(pow(HASH_BASE, n, 1 << 64))
        for a, count, _, prefix in self.sections:
            if n <= count:
                with numpy.errstate(over="ignore"):
                    hits += int(numpy.count_nonzero(prefix[n:] - prefix[:count - n + 1] * p == numpy.uint64(h)))
        return hits


def function_extents(qilin, dol_path):
    with tempfile.TemporaryDirectory() as tmp:
        out = pathlib.Path(tmp) / "cfg.json"
        subprocess.run([qilin, "cfg", dol_path, "--json", str(out)], check=True, stdout=subprocess.DEVNULL)
        cfg = json.loads(out.read_text())
    return {int(f["start"], 16): int(f["end"], 16) for f in cfg["functions"]}


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--qilin", required=True, help="the qilin program (for qilin cfg)")
    ap.add_argument("--dol", action="append", default=[], help="ID=main.dol, one for each supported build")
    ap.add_argument("-o", default=str(ROOT / "recomp/src/sdk_fingerprints.inc"))
    args = ap.parse_args()
    paths = dict(d.split("=", 1) for d in args.dol)
    rows = read_table()
    variables = {v[0] for v in sdk_symbols.VARIABLES}

    out = ["// Generated by tools/analysis/sdk_fingerprints.py from rp/src/sdk_symbols.inc and the supported",
           "// builds' main.dol: do not edit. What qilin's SDK matcher (sdk_match.cpp) finds each SDK function",
           "// by: lengths, hashes of masked code and distances, no code. Included with these macros defined:",
           "//   SDK_BUILD(index, id, revision, sha256, sha1, checked, source)",
           "//   SDK_ROW(name, is_variable)                         the table's rows, in order",
           "//   SDK_PIN(build, name, address)                      where a build has it (0: not in it)",
           "//   SDK_SHAPE(build, name, words, hash, before, before_distance, after, after_distance)",
           "//   SDK_VARIABLE(name, function, recipe)               sdk_symbols.py's VARIABLES"]
    for i, g in enumerate(BUILDS):
        out.append('SDK_BUILD(%d, "%s", %d, "%s", "", true, "rp/src/sdk_symbols.inc column %d")'
                   % (i, g["id"], g["revision"], g["sha256"], i))
    for j, (gid, rev, sha1, folder, source, like) in enumerate(DESCRIBED):
        out.append('SDK_BUILD(%d, "%s", %d, "", "%s", false, "%s")' % (len(BUILDS) + j, gid, rev, sha1, source))
    pinned_builds = []
    for k, (key, source) in enumerate(PINNED):
        g = games_py.GAMES[key]
        index = len(BUILDS) + len(DESCRIBED) + k
        pinned_builds.append((index, g, source))
        out.append('SDK_BUILD(%d, "%s", %d, "%s", "", true, "%s")' % (index, g["id"], g["revision"], g["sha256"], source))
    for name, cols in rows:
        out.append('SDK_ROW("%s", %s)' % (name, "true" if name in variables else "false"))
    for i, g in enumerate(BUILDS):
        for name, cols in rows:
            if cols[i]:
                out.append('SDK_PIN(%d, "%s", 0x%08Xu)' % (i, name, cols[i]))
    # The described builds: by name from their symbol map, as sdk_symbols.py takes Wii Sports' column
    # from the ogws map; checked here against the supported build's own map and column.
    for j, (gid, rev, sha1, folder, source, like) in enumerate(DESCRIBED):
        col = BUILDS.index(games_py.GAMES[like])
        ref = {f[2]: f[0] for f in reversed(sdk_symbols.load_ogws(BUILDS[col]["decomp"]))}
        # (By name among all the map's functions: its splits don't cover the SDK yet. A name the map
        # has twice is left to the shapes.)
        symbols, mine, twice = {}, {}, set()
        for line in (pathlib.Path(folder) / "symbols.txt").read_text().splitlines():
            m = re.match(r"(\S+) = \.\w+:0x([0-9A-F]+);( // type:function)?", line)
            if not m:
                continue
            symbols.setdefault(m.group(1), int(m.group(2), 16))
            if m.group(3):
                if m.group(1) in mine:
                    twice.add(m.group(1))
                mine[m.group(1)] = int(m.group(2), 16)
        for name in twice:
            del mine[name]
        for name, cols in rows:
            if not cols[col]:
                continue
            if name in variables:
                a = symbols.get(name, 0)  # (named in the map: a variable sdk_symbols.py finds by its code)
            else:
                if ref.get(name) != cols[col]:
                    continue  # not from the supported build's map: found by its shape on the disc
                a = mine.get(name, 0)
            if a:
                out.append('SDK_PIN(%d, "%s", 0x%08Xu)' % (len(BUILDS) + j, name, a))
    # The pinned builds: what `qilin sdk` finds in their main.dol by the columns' shapes, every row the game has.
    for index, g, source in pinned_builds:
        dol_path = paths.get(g["id"])
        if not dol_path:
            raise SystemExit(f"--dol {g['id']}=<main.dol> is needed")
        sha = hashlib.sha256(pathlib.Path(dol_path).read_bytes()).hexdigest()
        if sha != g["sha256"]:
            raise SystemExit(f"{dol_path} isn't {g['title']}'s supported build (SHA-256 {sha})")
        r = subprocess.run([args.qilin, "sdk", dol_path, "--game", g["id"]], capture_output=True, text=True)
        found = dict((n, int(a, 16)) for n, a in re.findall(r'\{"(\w+)", 0x([0-9A-F]{8})u\},', r.stdout))
        if r.returncode != 0 or len(found) != len(rows):
            raise SystemExit(f"qilin sdk on {dol_path}: {r.stderr.strip()}")
        for name, cols in rows:
            if found[name]:
                out.append('SDK_PIN(%d, "%s", 0x%08Xu)' % (index, name, found[name]))
    for i, g in enumerate(BUILDS):
        dol_path = paths.get(g["id"])
        if not dol_path:
            raise SystemExit(f"--dol {g['id']}=<main.dol> is needed")
        dol = sdk_symbols.Dol(dol_path)
        sha = hashlib.sha256(dol.raw).hexdigest()
        if sha != g["sha256"]:
            raise SystemExit(f"{dol_path} isn't {g['title']}'s supported build (SHA-256 {sha})")
        extents = function_extents(args.qilin, dol_path)
        starts = sorted(extents)
        text = Text(dol)
        shapes = []
        for name, cols in rows:
            a = cols[i]
            if name in variables or not a:
                continue
            end = extents.get(a)
            if end is None:  # (an entry into a function: to the next start)
                end = starts[bisect.bisect_right(starts, a)]
            while end > a + 4 and dol.u32(end - 4) == 0:  # the padding to the next function
                end -= 4
            n = (end - a) // 4
            h = text.at(a, n)
            unique = n >= MIN_SEARCH_WORDS and text.count(n, h) == 1
            shapes.append(dict(name=name, a=a, n=n, h=h, unique=unique))
        anchors = sorted((s["a"], s["name"]) for s in shapes if s["unique"])
        keys = [a for a, _ in anchors]
        for s in shapes:
            before = after = ("", 0)
            if not s["unique"]:
                k = bisect.bisect_left(keys, s["a"])
                if k > 0:
                    before = (anchors[k - 1][1], s["a"] - anchors[k - 1][0])
                k = bisect.bisect_right(keys, s["a"])
                if k < len(anchors):
                    after = (anchors[k][1], anchors[k][0] - s["a"])
                if not before[0] and not after[0]:
                    raise SystemExit(f"{g['id']}: {s['name']} has no unique function near it")
            out.append('SDK_SHAPE(%d, "%s", %d, 0x%016XULL, "%s", 0x%X, "%s", 0x%X)'
                       % (i, s["name"], s["n"], s["h"], before[0], before[1], after[0], after[1]))
        print(f"{g['id']}: {len(shapes)} functions, {sum(s['unique'] for s in shapes)} by their own shape, "
              f"the rest next to one")
    for name, fn, how in sdk_symbols.VARIABLES:
        out.append('SDK_VARIABLE("%s", "%s", "%s")' % (name, fn, how))
    pathlib.Path(args.o).write_text("\n".join(out) + "\n", newline="\n")
    print(f"wrote {args.o}")


if __name__ == "__main__":
    main()
