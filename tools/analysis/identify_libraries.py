#!/usr/bin/env python3
"""Find the libraries in one of the three games' main.dol, where each starts
and ends, and what happens to each (the library plan, data/<ID>/plan.tsv).

Every function `qilin cfg` finds gets a library:

  * Wii Sports and Wii Play: from their decompilations' splits
    (third_party/ogws, third_party/rhae: exactly these builds), as
    game_symbols.py does. No evidence is needed.
  * Wii Sports Resort (no decomp): each piece of evidence below labels some
    functions, and the text is then cut into contiguous segments, one library
    each:
      1. Code (--ref): a function with the same size and the same code, with
         addresses masked out, as one of Wii Sports' or Wii Play's
         (game_symbols.py's lists) is in that function's library.
      2. Size sequences against the decomps (Rhythm Heaven Fever's 2008 SDK
         first, then Wii Sports' and Wii Play's), library by library: runs of
         three equal sizes vote a window into place, difflib aligns inside it,
         and each library keeps its largest cluster of anchors.
      3. C++ RTTI: each vtable starts with a pointer to its class's type info,
         whose first word points at the class name. nw4r::, EGG:: and the HOME
         Button Menu's homebutton:: and nw4hbm:: name their library; other
         classes take the library they are in in Wii Sports or Wii Play.
      4. SDK version banners ("<< RVL_SDK - NCD ..."): each library's init
         function loads its __XXXVersion pointer, which names the library.
      5. A few strings that name their library (file names in asserts, device
         paths, the debugger stub's banner).
    Between two labelled functions of different libraries, the boundary goes
    where the unlabelled functions' calls agree best (each prefers the side
    its callers and callees are on).

`.init` is split the same way for all three: the debugger stub's code and
vectors, the start-up code, and the EABI runtime's memcpy, __fill_mem, memset.
Narrower exceptions (EXCEPTIONS: by function name, so they hold in each game)
override the library they sit in.

Usage:
  identify_libraries.py --qilin build/qilin --game sports --dol <disc>/sys/main.dol
      [--plan-out data/RSPE01/plan.tsv] [--names-out symbols-sports.txt] [--ref list=main.dol ...]

Prints the library table (Markdown) and the checks. The names file is derived
from the game binary: keep it out of git.
"""
import argparse
import bisect
import collections
import difflib
import json
import hashlib
from pathlib import Path
import os
import re
import struct
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import game_symbols as gs  # noqa: E402
import games  # noqa: E402

ROOT = games.ROOT
NEAR = 0x4000  # callers this close are the same client module
GAME = "Game"

# The decomps whose size sequences are evidence for a game without its own, nearest SDK first.
SIZE_DECOMPS = [os.path.join(ROOT, "third_party", "rhf", "SOME01"),
                os.path.join(ROOT, "third_party", "ogws", "RSPE01_01"),
                os.path.join(ROOT, "third_party", "rhae", "RHAE01_01")]

# What each library is and what happens to it. lift: recompiled with the game; replace: native at its
# API (rp/src); drop: never runs. docs/code-analysis.md gives the reasons at length.
LIBS = {
    ".init: OS start-up": ("replace", "the runtime starts the game"),
    ".init: EABI runtime (memcpy, __fill_mem, memset)": ("lift", ""),
    ".init: debugger stub and interrupt vectors": ("drop", "MetroTRK's entry, and templates it copies to low memory"),
    "Runtime": ("lift", "EABI runtime: save/restore helpers, C++ support"),
    "MSL": ("lift", "EABI MSL (C library)"),
    "MetroTRK": ("drop", "debugger stub"),
    "NdevExi2A": ("drop", "development-kit link"),
    "NW4R": ("lift", "NintendoWare for Revolution: ut, ef, math, snd, g3d, lyt"),
    "EGG": ("lift", "Nintendo's EGG framework, under the RP engine"),
    "RP": ("lift", "the RP engine (RPKernel, RPSystem, RPGraphics, RPAudio, RPUtility)"),
    GAME: ("lift", "the game's own code"),
    "HBM": ("lift", "HOME Button Menu (homebuttonMiniLib, with its own nw4hbm)"),
    "RFL": ("lift", "RVLFaceLibrary (Miis); its database comes through the replaced NAND"),
    "RVL/AI": ("lift", "its DMA and registers are emulated, with the DSP"),
    "RVL/ARC": ("lift", "U8 archives"),
    "RVL/AX": ("lift", "NW4R's sound player drives it unchanged; the DSP runs its microcode at a high level"),
    "RVL/AXFX": ("lift", "reverb, chorus, delay on the CPU"),
    "RVL/BASE": ("replace", "CPU registers: HID, MMCR ..."),
    "RVL/BTE": ("replace", "Bluetooth stack under WPAD: unused once WPAD is"),
    "RVL/CNT": ("lift", "NAND content files: code over ESP and NAND, both replaced"),
    "RVL/CX": ("lift", "decompression, pure code"),
    "RVL/DB": ("replace", "debugger hooks: no debugger"),
    "RVL/DSP": ("lift", "the mailboxes and the task protocol are emulated"),
    "RVL/DVD": ("replace", "disc reads from the extracted files"),
    "RVL/ESP": ("replace", "e-ticket services (IOS)"),
    "RVL/EUART": ("replace", "USB debug serial port over EXI: no such hardware"),
    "RVL/EXI": ("replace", ""),
    "RVL/FS": ("replace", "IOS file system, under NAND"),
    "RVL/GX": ("lift", "its command stream is the boundary: the runtime decodes the FIFO"),
    "RVL/IPC": ("replace", "IOS calls"),
    "RVL/KPAD": ("lift", "Wii Remote processing (pointer, acceleration, MotionPlus) over WPAD's data"),
    "RVL/MEM": ("lift", "heaps"),
    "RVL/MTX": ("lift", ""),
    "RVL/NAND": ("replace", "saves and the Mii database on the host"),
    "RVL/NCD": ("replace", "network configuration (IOS): answers as a console offline"),
    "RVL/NET": ("lift", "two helpers (the calendar, a version string)"),
    "RVL/NWC24": ("replace", "WiiConnect24 (IOS): answers as a console with WiiConnect24 off"),
    "RVL/OS": ("replace", ""),
    "RVL/PAD": ("replace", "GameCube controller"),
    "RVL/SC": ("replace", "console settings"),
    "RVL/SI": ("replace", ""),
    "RVL/TPL": ("lift", "texture files"),
    "RVL/USB": ("replace", "under the Bluetooth stack: unused once WPAD is"),
    "RVL/VF": ("lift", "a FAT file system in NAND files: code over NAND, which is replaced"),
    "RVL/VI": ("replace", ""),
    "RVL/WENC": ("lift", "Wii Remote speaker ADPCM encoder, pure code"),
    "RVL/WPAD": ("replace", "Wii Remote (with MotionPlus and the Nunchuk)"),
    "RVL/WUD": ("replace", "Wii Remote device management under WPAD: unused once WPAD is"),
}


def group(lib):
    """The library a symbol list's library is cut as: the SDK by library, the rest whole."""
    if lib is None or lib == "-":
        return None
    if lib.startswith(("NW4R/", "EGG/", "RP/")):
        return lib.split("/")[0]
    if lib.startswith(".init"):
        return lib
    return lib if lib in LIBS else None


# For the call evidence, a library and the one only it calls count as one: MetroTRK reaches
# the development kit through NdevExi2A.
CALL_GROUP = {"NdevExi2A": "MetroTRK"}

BANNERS = {"HBM": "HBM", "RFL": "RFL"}

# Whole strings that name their library.
STRINGS = [
    ("MetroTRK for Revolution", "MetroTRK"),
    ("MetroTRK Option", "MetroTRK"),
    ("GCN_Mem_Alloc.c", "Runtime"),
    ("arc.c", "RVL/ARC"),
    ("ARCInitHandle", "RVL/ARC"),
    ("TPL.c", "RVL/TPL"),
    ("DBExceptionDestination", "RVL/DB"),
    ("DSP is booting task", "RVL/DSP"),
    ("(doTransactionCallback)", "RVL/ESP"),
    ("/shared2/test2/nanderr.log", "RVL/NAND"),
    ("Illegal status is detected at %s()", "RVL/NAND"),
    ("BTA_HH", "RVL/BTE"),
    ("bta_hh", "RVL/BTE"),
]

# Narrower ranges that override the library they sit in, by function name (first and last function
# of the range, in address order): each resolves in every game whose names include them.
EXCEPTIONS = [
    # Code with no hardware access whose exact behaviour matters more than a native version: the
    # heap allocator decides the game's memory layout.
    ("DLInsert", "OSAllocFromMEM1ArenaLo", "lift",
     "revolution/os: OSAlloc (heaps) and OSArena (arena bounds), no hardware access"),
    ("__init_user", "exit", "lift", "revolution/os: __init_user, __init_cpp and exit (the EABI's constructors and destructors)"),
    # MSL's console output goes to the debugger too, after the UART: that one MetroTRK function is
    # reached in normal running, so it's replaced (by nothing); stdin's read procedure likewise.
    ("__TRK_write_console", "__TRK_write_console", "replace", "MetroTRK: __TRK_write_console, called by MSL's __write_console"),
    ("__read_console", "__read_console", "replace", "MetroTRK: __read_console (stdin's read procedure)"),
    # GX is lifted whole but for its position-matrix loader: native, writing the same bytes, so the
    # recorder knows who loaded each matrix (pictures between frames, rp/src/mtxtag.cpp).
    ("GXLoadPosMtxImm", "GXLoadPosMtxImm", "replace",
     "revolution/gx: GXLoadPosMtxImm, natively with a tag for pictures between frames (mtxtag.cpp)"),
    ("NETGetUniversalCalendar", "NETGetUniversalCalendar", "replace",
     "RVL/NET: NETGetUniversalCalendar uses the local calendar while offline", ("sports", "play")),
    # Wii Sports Resort links the Balance Board library's dummy (each function `li r3,0; blr`: no
    # board) just after WPAD's first functions, as Punch-Out!! linked the real one: pure code, lifted.
    ("WBCSetupCalibration", "WBCGetTGCWeight", "lift", "revolution/wbc: the Balance Board library's dummy (every call answers 0)",
     ("resort",)),
]

PRIVILEGED = {"rfi", "mfmsr", "mtmsr", "mtsr", "mtsrin", "mfsr", "mfsrin", "tlbie", "tlbsync", "dcbi"}


def is_float(m):
    return m.startswith(("f", "lf", "stf", "ps_", "psq_")) or m in ("mffs", "mtfsf", "mtfsfi", "mtfsb0", "mtfsb1")


# ---------------------------------------------------------------- inputs

class Dol(gs.Dol):
    def u32(self, a):
        for _, off, addr, size in self.sections:
            if addr <= a <= addr + size - 4:
                return struct.unpack(">I", self.data[off + a - addr:off + a - addr + 4])[0]
        return None

    def data_words(self):
        for text, off, addr, size in self.sections:
            if text:
                continue
            for k in range(0, size - 3, 4):
                yield addr + k, struct.unpack(">I", self.data[off + k:off + k + 4])[0]

    def in_text(self, a):
        return any(t and addr <= a < addr + size for t, _, addr, size in self.sections)

    def string(self, a, whole=True):
        """The C string at a data address, if printable; with whole, only if it starts there."""
        for text, off, addr, size in self.sections:
            if text or not addr <= a < addr + size:
                continue
            i = off + a - addr
            if whole and a > addr and self.data[i - 1] != 0:
                return None
            b = self.data[i:i + 200].split(b"\0")[0]
            if len(b) >= 2 and all(32 <= c < 127 or c in (9, 10) for c in b):
                return b.decode()
        return None


def run(cmd):
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode not in (0, 3):  # coverage exits 3 while words are unknown
        sys.exit(f"{' '.join(cmd)} failed: {r.stderr}")
    return r.stdout


def load_sizes(path):
    """A decomp's functions by library, in link order: {library: [(size, name)]}."""
    names, units = gs.load_decomp(path)
    starts = [u[0] for u in units]
    by_lib = collections.defaultdict(list)
    for a in sorted(names):
        name, size = names[a]
        i = bisect.bisect_right(starts, a) - 1
        if i < 0 or not units[i][0] <= a < units[i][1]:
            continue
        lib = units[i][2]
        if lib in LIBS or group(lib):
            by_lib[lib].append((size, None if gs.UNNAMED.match(name) else name))
    return by_lib


# ---------------------------------------------------------------- evidence

def size_matches(funcs, by_lib):
    """{function index: (library, decomp name)} from anchored size matches."""
    sizes = [e - s for s, e in funcs]
    index = collections.defaultdict(list)
    for i in range(len(sizes) - 2):
        index[tuple(sizes[i:i + 3])].append(i)
    out = {}
    for lib, fs in by_lib.items():
        s = [size for size, _ in fs]
        votes = collections.Counter()
        for i in range(len(s) - 2):
            hits = index.get(tuple(s[i:i + 3]), [])
            if len(hits) <= 8:
                for p in hits:
                    votes[p - i] += 1
        good = [(o, v) for o, v in votes.items() if v >= 2]
        if not good:
            continue
        offsets = sorted(o for o, v in good for _ in range(v))
        median = offsets[len(offsets) // 2]
        keep = [o for o, _ in good if abs(o - median) <= len(s) * 1.5 + 20]
        lo, hi = max(0, min(keep) - 20), min(len(sizes), max(keep) + len(s) + 20)
        matcher = difflib.SequenceMatcher(None, s, sizes[lo:hi], autojunk=False)
        anchors = []
        for block in matcher.get_matching_blocks():
            if block.size >= 3:
                anchors += [(lo + block.b + k, fs[block.a + k][1]) for k in range(block.size)]
        anchors.sort()
        clusters, cur = [], []
        for x in anchors:
            if cur and x[0] - cur[-1][0] > 200:
                clusters.append(cur)
                cur = []
            cur.append(x)
        if cur:
            clusters.append(cur)
        for i, name in (max(clusters, key=len) if clusters else []):
            out.setdefault(i, (lib, name))
    return out


def rtti_classes(dol, funcs):
    """[(function index, class name)] for every virtual function of every class with type info."""
    starts = {s: i for i, (s, _) in enumerate(funcs)}
    words = dict(dol.data_words())
    referenced = collections.defaultdict(list)
    for a, v in words.items():
        referenced[v].append(a)
    out = []
    for ti, name_ptr in words.items():
        name = dol.string(name_ptr, whole=False)
        if not name or not re.match(r"^[A-Za-z_][A-Za-z0-9_:<>, *&]*$", name):
            continue
        for vt in referenced.get(ti, []):
            k = vt + 8
            if not dol.in_text(words.get(k, 0) or 0):
                continue
            while dol.in_text(words.get(k, 0) or 0):
                f = words[k]
                if f in starts:
                    out.append((starts[f], name))
                k += 4
    return out


def class_library(name, learned):
    if name.startswith("nw4r::"):
        return "NW4R"
    if name.startswith("EGG::"):
        return "EGG"
    if name.startswith(("homebutton::", "nw4hbm::")):
        return "HBM"
    return learned.get(name)


def string_refs(funcs, insns, dol, r2, r13):
    """{function index: [whole strings it builds the address of]}."""
    def sx(v):
        return v - 0x10000 if v & 0x8000 else v
    out = collections.defaultdict(list)
    for i, (s, e) in enumerate(funcs):
        hi = {}
        for a in range(s, e, 4):
            w = insns.get(a, (0, ""))[0]
            op, rd, ra, imm = w >> 26, (w >> 21) & 31, (w >> 16) & 31, w & 0xFFFF
            if op == 15 and ra == 0:
                hi[rd] = imm << 16
                continue
            value = None
            if op == 14 and ra in hi:
                value = (hi[ra] + sx(imm)) & 0xFFFFFFFF
            elif op == 24 and rd in hi:  # ori rA, rS, uimm: rS is in the rD field
                value = hi[rd] | imm
            elif op in (14, 32) and ra in (2, 13):  # addi or lwz from a small-data base
                base = (r2 if ra == 2 else r13) + sx(imm)
                value = base if op == 14 else dol.u32(base)
            if value is not None:
                text = dol.string(value)
                if text:
                    out[i].append(text)
            # Whatever this writes no longer holds a lis's value (stores and branches write no GPR).
            if op not in STORES and op not in (16, 18, 19, 11, 10, 3):
                hi.pop(rd, None)
                if op in (20, 21, 23, 24, 25, 26, 27, 28, 29, 31):  # rotates, logical immediates, X-form: rA too
                    hi.pop(ra, None)
    return out


STORES = set(range(36, 40)) | {44, 45, 47} | set(range(52, 56)) | {60, 61}


def small_data_bases(insns, entry):
    regs = {}
    for a in range(entry, entry + 0x400, 4):
        w = insns.get(a, (0, ""))[0]
        op, rd, ra, imm = w >> 26, (w >> 21) & 31, (w >> 16) & 31, w & 0xFFFF
        if op == 15 and ra == 0 and rd in (2, 13):
            regs[rd] = imm << 16
        elif op == 24 and rd == ra and ra in (2, 13) and ra in regs:
            regs[ra] |= imm
    if 2 not in regs or 13 not in regs:
        sys.exit("couldn't find _SDA_BASE_ and _SDA2_BASE_ in __start")
    return regs[2], regs[13]


# ---------------------------------------------------------------- segmentation

def segment(funcs, seeds, source, edges, calls, first_text):
    """Cut the functions into contiguous runs, one library each. Returns the label of
    every function, and for each boundary between labelled functions how many
    positions the call evidence leaves open.

    A function in a gap leans towards the side its callers and callees outside
    the gap are on; on a tie, towards the side whose functions are called from
    the same client code (callers within NEAR bytes of each other: a library
    is used by a module, not by one function)."""
    callers = collections.defaultdict(set)
    for i, targets in calls.items():
        for t in targets:
            callers[t].add(i)
    n = len(funcs)
    label = [None] * n
    for i, lib in seeds.items():
        label[i] = lib
    if label[first_text] is None:
        label[first_text] = GAME
    # Drop short runs of size or code labels inside another library's labels: coincidences
    # (small functions the same in two libraries, or sizes that happen to line up).
    idx = [i for i in range(n) if label[i]]
    runs = []
    for i in idx:
        if runs and label[runs[-1][-1]] == label[i]:
            runs[-1].append(i)
        else:
            runs.append([i])
    for k in range(1, len(runs) - 1):
        r = runs[k]
        before, after, this = label[runs[k - 1][0]], label[runs[k + 1][0]], label[r[0]]
        sdk = [(x or "").startswith("RVL/") or x in ("MetroTRK", "NdevExi2A") for x in (before, after, this)]
        island = sdk[2] and not sdk[0] and not sdk[1]  # SDK or debugger code amid the engine and the game
        if len(r) <= (8 if island else 3) and all(source.get(i) in ("size", "code") for i in r) and \
                (before == after != this or island):
            for i in r:
                label[i] = None
    boundaries = []
    assigned = list(label)
    for _ in range(3):  # recompute splits with the previous round's labels
        boundaries = []
        idx = [i for i in range(n) if label[i]]
        nxt = list(label)
        for a, b in zip(idx, idx[1:]):
            left, right = label[a], label[b]
            gap = range(a + 1, b)
            if left == right:
                for m in gap:
                    nxt[m] = left
                continue

            near = {}
            for lib in (left, right):
                near[lib] = sorted(funcs[c][0] for t in range(n) if assigned[t] == lib and not a < t < b
                                   for c in callers[t] if not a < c < b and assigned[c] != lib)

            def used_near(c, lib):
                users = near[lib]
                k = bisect.bisect_left(users, funcs[c][0] - NEAR)
                return k < len(users) and users[k] <= funcs[c][0] + NEAR

            def affinity(m, lib):
                direct = sum(1 for o in edges[m] if not a < o < b and CALL_GROUP.get(assigned[o], assigned[o]) == lib)
                shared = sum(1 for c in callers[m] if not a < c < b and used_near(c, lib))
                return (direct, shared)
            pre = [(0, 0)]
            for m in gap:
                x = affinity(m, left)
                pre.append((pre[-1][0] + x[0], pre[-1][1] + x[1]))
            suf = [(0, 0)]
            for m in reversed(gap):
                x = affinity(m, right)
                suf.append((suf[-1][0] + x[0], suf[-1][1] + x[1]))
            suf.reverse()
            scores = [(pre[k][0] + suf[k][0], pre[k][1] + suf[k][1]) for k in range(len(gap) + 1)]
            best = max(scores)
            ks = [k for k, v in enumerate(scores) if v == best]
            # A tie: libraries stay as small as the evidence allows next to the game's code;
            # between two libraries, the middle of the tied positions.
            if left == GAME:
                k = ks[-1]
            elif right == GAME:
                k = ks[0]
            else:
                k = ks[len(ks) // 2]
            split = a + 1 + k
            boundaries.append((funcs[split][0] if split < n else funcs[-1][1], left, right, len(ks) - 1))
            for m in gap:
                nxt[m] = left if m < split else right
        for i in range(idx[-1] + 1, n):
            nxt[i] = label[idx[-1]]
        assigned = nxt
    return assigned, boundaries


# ---------------------------------------------------------------- main

def alternate_game(g, dol_path, dol):
    """Read the identity that the lifter will use for an extracted release."""
    sys_dir = Path(dol_path).parent
    boot = (sys_dir / "boot.bin").read_bytes()[:8]
    if len(boot) != 8 or not re.fullmatch(rb"[A-Z0-9]{6}", boot[:6]):
        raise SystemExit("sys/boot.bin has no disc ID")
    disc_id = boot[:6].decode("ascii")
    if disc_id[:3] != g["id"][:3] or disc_id[4:] != g["id"][4:]:
        raise SystemExit(f"{disc_id} is not a region or revision of {g['title']}")
    revision = boot[7]
    disc_header = sys_dir.parent / "disc" / "header.bin"
    if disc_header.is_file():
        with disc_header.open("rb") as source:
            header = source.read(8)
        if len(header) == 8 and header[:6] == boot[:6]:
            revision = header[7]

    variant = dict(g, id=disc_id, revision=revision)
    if dol.sha256 != g["sha256"]:
        # Maps for the reference executable cannot name addresses in this executable.
        variant.update(sha256=dol.sha256, decomp=None, like=None)
        if disc_id == "RSPE01" and revision == 0 and hashlib.sha1(dol.data).hexdigest() == "affe3e260e4ebf99f13ef291c9504de1bd0bb7ec":
            variant["decomp"] = os.path.join(games.ROOT, "third_party", "ogws", "RSPE01_00")
    return variant


def analyse(qilin, dol_path, game, refs=(), like_dol=None, *, alternate=False):
    """Everything the library table is built from, for this script and the others in tools/analysis."""
    g = games.game(game)
    dol = Dol(dol_path)
    if alternate:
        g = alternate_game(g, dol_path, dol)
    elif dol.sha256 != g["sha256"]:
        sys.exit(f"{dol_path} isn't {g['title']} ({g['id']} revision {g['revision']}): SHA-256 {dol.sha256}")
    with tempfile.TemporaryDirectory() as tmp:
        cfg_path = os.path.join(tmp, "cfg.json")
        run([qilin, "cfg", dol_path, "--json", cfg_path])
        cfg = json.load(open(cfg_path))
        listing = os.path.join(tmp, "insns.txt")
        run([qilin, "insns", dol_path, "-o", listing])
        insns = {}
        for line in open(listing):
            p = line.split(None, 2)
            text = p[2].strip() if len(p) > 2 else ""
            insns[int(p[0], 16)] = (int(p[1], 16), text.split()[0] if text else "", text)
    coverage = run([qilin, "coverage", dol_path, "--list"])
    unknown = [(int(m[1], 16), int(m[2], 16)) for m in re.finditer(r"^\s+([0-9A-F]{8})-([0-9A-F]{8})", coverage, re.M)]

    fdefs = sorted(cfg["functions"], key=lambda f: int(f["start"], 16))
    funcs = [(int(f["start"], 16), int(f["end"], 16)) for f in fdefs]
    pos = {s: i for i, (s, _) in enumerate(funcs)}
    edges = collections.defaultdict(set)
    calls = collections.defaultdict(set)
    for i, f in enumerate(fdefs):
        for t in f.get("calls", []) + f.get("tails", []):
            j = pos.get(int(t, 16))
            if j is not None and j != i:
                edges[i].add(j)
                edges[j].add(i)
                calls[i].add(j)
    text_sections = sorted((addr, addr + size) for t, _, addr, size in dol.sections if t)
    init_end = text_sections[0][1]
    first_text = next(i for i, (s, _) in enumerate(funcs) if s >= init_end)

    names, fine, seeds, source = {}, {}, {}, {}
    how = collections.Counter()
    # Code: names and libraries from the other games' lists.
    by_code = collections.defaultdict(set)
    learned = collections.defaultdict(collections.Counter)  # class name -> its library in the other games
    for ref in refs:
        lst, ref_dol_path = ref.split("=", 1)
        rd = Dol(ref_dol_path)
        rlist = gs.read_list(lst)
        for a, size, name, lib in rlist:
            if not name.startswith("fn_"):
                by_code[(size, gs.code_hash(rd.words(a, a + size)))].add((name, lib))
        rfuncs = [(a, a + size) for a, size, _, _ in rlist]
        rlibs = [lib for _, _, _, lib in rlist]
        for i, cls in rtti_classes(rd, rfuncs):
            if group(rlibs[i]):
                learned[cls][group(rlibs[i])] += 1
    learned = {c: n.most_common(1)[0][0] for c, n in learned.items() if len(n) == 1}

    if g.get("like"):
        # Another region's build of a game with a decomp: its functions aligned with the decomp's build
        # (`like`), by size and masked code, in order; each takes its counterpart's library and name.
        if not like_dol:
            sys.exit(f"{g['title']} is described through {g['like']}'s build: give its main.dol with --like-dol")
        ref = analyse(qilin, like_dol, g["like"])
        labels, how["carried"], unmatched = carry_labels(dol, funcs, ref, names, fine)
        boundaries = []
        for lo, hi, lib in unmatched:
            print(f"note: {hi - lo} functions at {funcs[lo][0]:08X}-{funcs[hi - 1][1]:08X} have no counterpart in "
                  f"{ref['game']['id']}: {lib}")
    elif g["decomp"]:
        dnames, units = gs.load_decomp(g["decomp"])
        ustarts = [u[0] for u in units]
        libs = {}
        for i, (s, e) in enumerate(funcs):
            if s in dnames and not gs.UNNAMED.match(dnames[s][0]):
                names[i] = dnames[s][0]
            k = bisect.bisect_right(ustarts, s) - 1
            if k >= 0 and units[k][0] <= s < units[k][1]:
                libs[i] = units[k][2]
        known = sorted(libs)
        for a, b in zip(known, known[1:]):
            for k in range(a + 1, b):
                libs[k] = libs[a]  # code between source files: the library before (or on both sides)
        for k in range(known[-1] + 1, len(funcs)):
            libs[k] = GAME if funcs[k][0] >= units[-1][1] else libs[known[-1]]
        for i, lib in libs.items():
            fine[i] = lib
        labels = [group(libs.get(i)) or GAME for i in range(len(funcs))]
        boundaries = []
        how["decomp"] = len(names)
        for i, (s, e) in enumerate(funcs):  # names the decomp hasn't yet, by code
            if i not in names and e - s >= gs.MIN_PORT:
                cands = by_code.get((e - s, gs.code_hash(dol.words(s, e))))
                if cands and len({n for n, _ in cands}) == 1:
                    names[i] = next(iter(cands))[0]
                    how["by code"] += 1
    else:
        for i, (s, e) in enumerate(funcs):
            cands = by_code.get((e - s, gs.code_hash(dol.words(s, e))))
            if not cands or e - s < gs.MIN_PORT:
                continue
            if len({n for n, _ in cands}) == 1:
                names[i] = next(iter(cands))[0]
                how["by code"] += 1
            libset = {lib for _, lib in cands}
            if len(libset) == 1 and group(next(iter(libset))):
                lib = next(iter(libset))
                fine[i] = lib
                seeds[i] = group(lib)
                source[i] = "code"
        for path in SIZE_DECOMPS:
            for i, (lib, name) in size_matches(funcs, load_sizes(path)).items():
                if i not in seeds and group(lib):
                    seeds[i] = group(lib)
                    fine.setdefault(i, lib)
                    source[i] = "size"
                if name and i not in names:
                    names[i] = name + "?"  # a guess from sizes alone: confirm by reading the code
                    how["by size sequence"] += 1
        for i, cls in rtti_classes(dol, funcs):
            lib = class_library(cls, learned)
            if lib and source.get(i) != "code":
                seeds[i] = lib
                source[i] = "rtti"
    described = bool(g["decomp"] or g.get("like"))
    r2, r13 = small_data_bases(insns, struct.unpack(">I", dol.data[0xE0:0xE4])[0])
    refs_ = string_refs(funcs, insns, dol, r2, r13)
    banner = re.compile(r"^<< RVL_SDK - (\w+)")
    banner_libs = {}
    for i, texts in refs_.items():
        for t in texts:
            m = banner.match(t)
            if m:
                lib = BANNERS.get(m[1], "RVL/" + m[1])
                banner_libs[i] = lib
                if lib in LIBS and not described:
                    seeds[i] = lib
                    source[i] = "banner"
            for needle, lib in STRINGS:
                if t.startswith(needle) and not described:
                    seeds[i] = lib
                    source[i] = "string"
    if not described:
        labels, boundaries = segment(funcs, {i: v for i, v in seeds.items() if i >= first_text}, source, edges, calls,
                                     first_text)
    else:
        # The decomp's libraries, checked against the banners.
        for i, lib in banner_libs.items():
            if lib in LIBS and labels[i] != lib:
                print(f"CHECK: {funcs[i][0]:08X} loads {lib}'s banner but the decomp puts it in {labels[i]}")

    # .init: the debugger stub's code, its name string and its interrupt vectors (each ends in
    # rfi), then the start-up code; and anywhere in it (at its very start in these games) the
    # EABI runtime's memcpy (a byte copy, forwards or backwards), __fill_mem and memset (0xB4 and
    # 0x30 bytes, in a row), which lifted code calls.
    vectors_end = max((e for s, e in funcs[:first_text]
                       if any(insns.get(a, (0, ""))[1] == "rfi" for a in range(s, e, 4))), default=0)
    for i in range(first_text):
        labels[i] = ".init: debugger stub and interrupt vectors" if funcs[i][0] < vectors_end else ".init: OS start-up"
    runtime = ".init: EABI runtime (memcpy, __fill_mem, memset)"
    for i in range(1, first_text - 1):
        if funcs[i][1] - funcs[i][0] == 0xB4 and funcs[i + 1][1] - funcs[i + 1][0] == 0x30:
            labels[i] = labels[i + 1] = runtime
            mnemonics = [insns.get(a, (0, ""))[1] for a in range(*funcs[i - 1])]
            if "lbzu" in mnemonics and "stbu" in mnemonics:
                labels[i - 1] = runtime

    # Segments.
    segs = []
    for i, (s, e) in enumerate(funcs):
        if segs and segs[-1]["lib"] == labels[i]:
            segs[-1]["end"] = e
            segs[-1]["funcs"].append(i)
        else:
            segs.append({"lib": labels[i], "start": s, "end": e, "funcs": [i]})
    for seg in segs:
        words = fp = ps = priv = 0
        for i in seg["funcs"]:
            s, e = funcs[i]
            for a in range(s, e, 4):
                m = insns.get(a, (0, ""))[1]
                if not m or m.startswith("."):
                    continue
                words += 1
                fp += is_float(m)
                ps += m.startswith(("ps_", "psq_"))
                priv += m in PRIVILEGED
        seg.update(words=words, fp=fp, ps=ps, priv=priv)
        seg["matched"] = sum(1 for i in seg["funcs"] if i in names)
        seg["evidence"] = sum(1 for i in seg["funcs"] if i in seeds)

    # Each function's library for the symbol list: the cut's, refined by the evidence's own (NW4R/g3d
    # rather than NW4R) where both agree.
    symbol_lib = []
    for i in range(len(funcs)):
        lib = labels[i]
        f = fine.get(i)
        if lib.startswith(".init"):  # one word per library in the lists
            lib = "Runtime" if "EABI" in lib else "MetroTRK" if "debugger" in lib else "RVL/OS"
        symbol_lib.append(f if f and group(f) == lib else lib)

    exceptions = []
    by_name = collections.defaultdict(list)
    for i, n in names.items():
        by_name[n.rstrip("?")].append(i)
    for first, last, plan, note, *only in EXCEPTIONS:
        if only and game not in only[0] and g.get("like") not in only[0]:  # (another build: its like's)
            continue
        a, b = by_name.get(first, []), by_name.get(last, [])
        if len(a) == 1 and len(b) == 1 and funcs[a[0]][0] <= funcs[b[0]][0]:
            exceptions.append((funcs[a[0]][0], funcs[b[0]][1], plan, note))
        else:
            exceptions.append((None, None, plan, f"{note} (not found: {first} {len(a)}, {last} {len(b)})"))

    return dict(dol=dol, insns=insns, fdefs=fdefs, funcs=funcs, labels=labels, segs=segs, names=names, seeds=seeds,
                unknown=unknown, boundaries=boundaries, refs=refs_, banner=banner, first_text=first_text, edges=edges,
                calls=calls, symbol_lib=symbol_lib, exceptions=exceptions, how=how, game=g)


def carry_labels(dol, funcs, ref, names, fine):
    """Each function's library from its counterpart in another build of the same game (`ref`, an
    analyse() result): the two lists of functions aligned by size and masked code, in order (difflib).
    A run with no counterpart takes the library around it, or, between two libraries, its
    counterpart run's position by position when the two runs are as long. Fills names and fine; returns
    the labels, how many functions were matched, and the runs left to the library before them."""
    rdol, rfuncs = ref["dol"], ref["funcs"]
    key = lambda d, s, e: (e - s, gs.code_hash(d.words(s, e)))
    mine = [key(dol, s, e) for s, e in funcs]
    theirs = [key(rdol, s, e) for s, e in rfuncs]
    labels = [None] * len(funcs)
    matched = 0
    unmatched = []
    sm = difflib.SequenceMatcher(None, theirs, mine, autojunk=False)
    for op, j1, j2, i1, i2 in sm.get_opcodes():
        if op == "equal" or (op == "replace" and j2 - j1 == i2 - i1):
            for k in range(i2 - i1):
                i, j = i1 + k, j1 + k
                labels[i] = ref["labels"][j]
                if j in ref["names"]:
                    names[i] = ref["names"][j]
                fine[i] = ref["symbol_lib"][j]
            matched += (i2 - i1) if op == "equal" else 0
        elif i2 > i1:
            before = ref["labels"][j1 - 1] if j1 > 0 else None
            after = ref["labels"][j2] if j2 < len(rfuncs) else before
            for i in range(i1, i2):
                labels[i] = before if before == after or j2 == j1 else None
            if before != after and j2 > j1:  # a run whose counterpart is another length, between two libraries
                for i in range(i1, i2):  # each takes its counterpart's by its place in the run
                    labels[i] = ref["labels"][j1 + (i - i1) * (j2 - j1) // (i2 - i1)]
            unmatched.append((i1, i2, labels[i1] if before == after else f"between {before} and {after}"))
    for i in range(len(labels)):
        if labels[i] is None:
            labels[i] = labels[i - 1] if i else GAME
    return labels, matched, unmatched


def segment_of(result, address):
    """The segment holding a text address, or None."""
    for seg in result["segs"]:
        if seg["start"] <= address < seg["end"]:
            return seg
    return None


def describe(lib):
    note = LIBS.get(lib, ("?", ""))[1]
    return f"{lib} ({note})" if note and not lib.startswith(".init") else lib


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--qilin", required=True)
    ap.add_argument("--game", required=True, choices=list(games.GAMES))
    ap.add_argument("--dol", required=True)
    ap.add_argument("--ref", nargs="*", default=[], help="list=main.dol of another game (game_symbols.py's), for names by code")
    ap.add_argument("--like-dol", help="main.dol of the build a game without its own decomp is aligned with (games.py's like)")
    ap.add_argument("--names-out", help="write the symbol list: ADDRESS SIZE NAME LIBRARY (derived from the game: keep out of git)")
    ap.add_argument("--plan-out", help="write the library plan for qilin lift --plan (start, end, plan, library; tab-separated)")
    ap.add_argument("--alternate", action="store_true", help="analyse a different extracted region or revision of this game")
    args = ap.parse_args()
    r = analyse(args.qilin, args.dol, args.game, args.ref, args.like_dol, alternate=args.alternate)
    g = r["game"]
    segs, funcs, names, seeds, unknown, boundaries = r["segs"], r["funcs"], r["names"], r["seeds"], r["unknown"], r["boundaries"]

    problems = 0
    if args.plan_out:
        for lo, _, _, note in r["exceptions"]:
            if lo is None:
                print(f"CHECK: exception not placed: {note}")
                problems += 1

    plan_words = collections.Counter()
    print(f"{g['title']}: {len(funcs)} functions; names: " + ", ".join(f"{k} {v}" for k, v in r["how"].items()))
    print()
    print("| Library | Range | Functions | Named | Words | fp | ps | priv | Plan |")
    print("|---|---|---|---|---|---|---|---|---|")
    for seg in segs:
        plan = LIBS.get(seg["lib"], ("?", ""))
        plan_words[plan[0]] += seg["words"]
        print(f"| {describe(seg['lib'])} | `{seg['start']:08X}`–`{seg['end']:08X}` | {len(seg['funcs']):,} | {seg['matched']:,} | "
              f"{seg['words']:,} | {seg['fp']:,} | {seg['ps']:,} | {seg['priv']} | {plan[0]} |")
    total = sum(plan_words.values())
    print()
    print("Totals: " + ", ".join(f"{k} {v:,} words ({100 * v / total:.0f}%)" for k, v in plan_words.most_common()))
    if not g["decomp"] and not g.get("like"):
        print(f"Evidence: {len(seeds)} labelled functions of {len(funcs)}")
    open_ = [(a, lft, rgt, w) for a, lft, rgt, w in boundaries if w]
    if open_:
        print("Boundaries the calls leave open (positions): " +
              ", ".join(f"{a:08X} {lft}|{rgt} ±{w}" for a, lft, rgt, w in open_))

    for seg in segs:
        plan = LIBS.get(seg["lib"], ("?", ""))[0]
        if plan == "lift" and seg["priv"]:
            print(f"CHECK: {seg['priv']} privileged instructions in lifted {seg['lib']} {seg['start']:08X}-{seg['end']:08X}")
            problems += 1
        for lo, hi in unknown:
            if plan == "lift" and seg["start"] < hi and lo < seg["end"]:
                print(f"CHECK: unknown words {lo:08X}-{hi:08X} in lifted {seg['lib']}")
                problems += 1
        if plan == "?":
            print(f"CHECK: no plan for {seg['lib']}")
            problems += 1
    seen = collections.Counter(seg["lib"] for seg in segs)
    for lib, n in seen.items():
        if n > 1 and not lib.startswith(".init") and LIBS.get(lib, ("?",))[0] != "lift":
            print(f"note: {lib} is in {n} pieces")
    print("checks: " + ("all passed" if not problems else f"{problems} problems"))

    if args.plan_out and (not args.alternate or not problems):
        os.makedirs(os.path.dirname(os.path.abspath(args.plan_out)), exist_ok=True)
        with open(args.plan_out, "w", newline="\n") as f:
            f.write(f"# The library plan for {g['title']} ({g['id']} revision {g['revision']}): which code is lifted,\n"
                    "# replaced or dropped (docs/code-analysis.md).\n"
                    f"# Written by tools/analysis/identify_libraries.py --game {g['key']} --plan-out; read by qilin lift --plan.\n"
                    f"# main.dol SHA-256: {g['sha256']}\n"
                    "# start\tend\tplan\tlibrary\n")
            for seg in segs:
                f.write(f"{seg['start']:08X}\t{seg['end']:08X}\t{LIBS.get(seg['lib'], ('?',))[0]}\t{describe(seg['lib'])}\n")
            f.write("# Exceptions: narrower ranges that override the library they sit in.\n")
            for lo, hi, plan, note in r["exceptions"]:
                if lo is not None:
                    f.write(f"{lo:08X}\t{hi:08X}\t{plan}\t{note}\n")

    if args.names_out:
        with open(args.names_out, "w", newline="\n") as f:
            f.write(f"# {g['title']}, disc {g['id']} revision {g['revision']}: every function qilin cfg finds.\n"
                    f"# Written by tools/analysis/identify_libraries.py --game {g['key']} --names-out (derived from the game:\n"
                    "# keep out of git). ADDRESS SIZE NAME LIBRARY (hex address and size; fn_<address> where nothing names it;\n"
                    "# a name ending in ? is a guess from function sizes alone, to confirm by reading the code)\n")
            for i, (s, e) in enumerate(funcs):
                f.write(f"{s:08X} {e - s:X} {names.get(i, f'fn_{s:08X}')} {r['symbol_lib'][i]}\n")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
