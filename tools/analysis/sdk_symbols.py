#!/usr/bin/env python3
"""Write rp/src/sdk_symbols.inc: where each SDK function and variable the
runtime replaces or reads sits in each game's main.dol.

Wii Sports (RSPE01 rev 1) has a symbol map: the ogws decompilation's
config/RSPE01_01/symbols.txt and splits.txt (github.com/kiwi515/ogws, CC0),
for exactly this main.dol (SHA-1 8bb42297...). Wii Play links byte-for-byte
the same SDK builds, and Wii Sports Resort a 2009 SDK, so their addresses are
found by matching each of Wii Sports' SDK functions against their code with
the relocated fields masked out (branch targets, the low halves of addresses,
small-data offsets): a pattern found exactly once is that function, and a
function next to a matched one in the same object is checked where the
distance from it says. What isn't found is 0 in the table (for Resort, most
functions that changed in the newer SDK: its own symbol map fills them).

Variables come from the code that uses them (see VARIABLES below).

  python tools/analysis/sdk_symbols.py --ogws <folder with ogws symbols.txt and splits.txt> \\
      --sports <disc>/sys/main.dol --play <disc>/sys/main.dol --resort <disc>/sys/main.dol \\
      [-o rp/src/sdk_symbols.inc]
"""
import argparse
import bisect
import pathlib
import re
import struct

ROOT = pathlib.Path(__file__).resolve().parent.parent.parent

# The functions the runtime replaces or calls (rp/src/*.cpp), by their SDK names.
FUNCTIONS = """
DBInit OSInit OSRegisterVersion OSGetConsoleType InitializeUART WriteUARTN __TRK_write_console OSPanic
OSSetErrorHandler PPCSync PPCHalt PPCMfhid2 PPCMthid2 PPCMfwpar PPCMtwpar OSDisableInterrupts OSEnableInterrupts
OSRestoreInterrupts DCEnable DCInvalidateRange DCFlushRange DCStoreRange DCFlushRangeNoSync DCStoreRangeNoSync
DCZeroRange ICInvalidateRange ICFlashInvalidate ICEnable OSGetPhysicalMem2Size OSGetConsoleSimulatedMem1Size
OSGetConsoleSimulatedMem2Size OSSetResetCallback OSSetPowerCallback LCEnable LCDisable LCLoadBlocks LCStoreBlocks
LCStoreData LCQueueLength LCQueueWait __OSSetInterruptHandler __OSGetInterruptHandler __OSMaskInterrupts
__OSUnmaskInterrupts OSSetCurrentContext OSClearContext OSRegisterShutdownFunction OSGetTime OSGetTick
OSTicksToCalendarTime OSCalendarTimeToTicks OSReturnToMenu OSReturnToDataManager OSShutdownSystem OSRestart
OSGetResetCode OSGetFontEncode OSInitFont OSGetFontTexture OSGetFontWidth
OSGetMEM1ArenaLo OSGetMEM1ArenaHi OSGetMEM2ArenaLo OSGetMEM2ArenaHi __OSThreadInit
OSGetCurrentThread OSCreateThread OSResumeThread OSSuspendThread OSYieldThread OSExitThread OSCancelThread
OSJoinThread OSDetachThread OSIsThreadTerminated OSSetThreadPriority OSGetThreadPriority OSSetSwitchThreadCallback
OSSleepThread OSWakeupThread OSInitThreadQueue OSSleepTicks OSInitMutex OSLockMutex OSUnlockMutex OSTryLockMutex
OSInitCond OSWaitCond OSSignalCond OSInitMessageQueue OSSendMessage OSReceiveMessage OSJamMessage OSCreateAlarm
OSSetAlarm OSSetPeriodicAlarm OSCancelAlarm OSSetAlarmUserData OSGetAlarmUserData
DVDInit DVDConvertPathToEntrynum DVDFastOpen DVDOpen DVDClose DVDReadPrio DVDReadAsyncPrio DVDCancel
DVDCancelAsync DVDGetCommandBlockStatus DVDGetDriveStatus DVDSetAutoInvalidation DVDChangeDir DVDGetCurrentDir
NANDInit NANDCreate NANDPrivateCreate NANDPrivateCreateAsync NANDCreateAsync NANDDelete NANDPrivateDelete
NANDDeleteAsync NANDPrivateDeleteAsync NANDRead NANDReadAsync NANDWrite NANDWriteAsync NANDSeek NANDSeekAsync
NANDCreateDir NANDPrivateCreateDir NANDCreateDirAsync NANDPrivateCreateDirAsync NANDMove NANDGetLength
NANDGetLengthAsync NANDSetUserData NANDGetUserData NANDOpen NANDPrivateOpen NANDOpenAsync NANDPrivateOpenAsync
NANDClose NANDCloseAsync NANDSafeOpen NANDSafeClose NANDPrivateSafeOpenAsync NANDSafeCloseAsync NANDChangeDir
NANDChangeDirAsync NANDGetCurrentDir NANDGetHomeDir NANDGetType NANDPrivateGetTypeAsync NANDCheck NANDCheckAsync
NANDInitBanner NANDGetStatus NANDPrivateGetStatusAsync
SCInit SCCheckStatus SCGetAspectRatio SCGetEuRgb60Mode SCGetLanguage SCGetProgressiveMode SCGetSoundMode
SCGetProductArea SCGetDisplayOffsetH SCGetIdleMode SCGetScreenSaverMode SCGetCounterBias SCGetBtDpdSensibility
SCGetWpadMotorMode SCSetWpadMotorMode SCGetWpadSensorBarPosition SCGetWpadSpeakerVolume SCSetWpadSpeakerVolume
SCGetBtDeviceInfoArray SCSetBtDeviceInfoArray SCFlushAsync
VIInit VISetPreRetraceCallback VISetPostRetraceCallback VIWaitForRetrace VIConfigure VIFlush VISetNextFrameBuffer
VIGetCurrentFrameBuffer VISetBlack VIGetRetraceCount VIGetTvFormat VIGetScanMode VIGetDTVStatus VISetTrapFilter
VIResetDimmingCount VIEnableDimming
NWC24OpenLib NWC24CloseLib NWC24GetMyUserId NWC24InitMsgObj NWC24SetMsgToId NWC24SetMsgText NWC24SetMsgFaceData
NWC24SetMsgAltName NWC24SetMsgMBNoReply NWC24SetMsgMBRegDate NWC24CommitMsg NWC24SuspendScheduler
NWC24ResumeScheduler NWC24IsMsgLibOpened
SIGetType ESP_ReadContentFile ESP_SeekContentFile PADControlMotor DVDCheckDiskAsync OSExecl
WPADInit WPADStartSimpleSync WPADStopSimpleSync WPADStartFastSimpleSync WPADSetSimpleSyncCallback
WPADRegisterAllocator WPADGetStatus WPADGetRadioSensitivity WPADGetSensorBarPosition WPADGetAccGravityUnit
WPADDisconnect WPADProbe WPADSetSamplingCallback WPADSetConnectCallback WPADSetExtensionCallback WPADGetDataFormat
WPADSetDataFormat WPADGetInfoAsync WPADControlMotor WPADEnableMotor WPADIsMotorEnabled WPADSaveConfig WPADRead
WPADIsSpeakerEnabled WPADControlSpeaker WPADGetSpeakerVolume WPADSetSpeakerVolume WPADCanSendStreamData
WPADSendStreamData WPADGetDpdSensitivity WPADIsDpdEnabled WPADGetDpdFormat WPADControlDpd WPADControlBLC
WPADWriteExtReg WPADReadExtReg WPADIsUsedCallbackByKPAD WPADGetAddress WPADGetWorkMemorySize
WPADSetClearDeviceCallback WPADStartClearDevice WPADSetSensorBarPower WPADReadFaceData
""".split()

# Variables: (name, function, how). "pair:N": the Nth address built by a lis/addi pair
# in the function, in the order the pairs complete. "pair-after:WORD:N": the same,
# counting from the instruction WORD. "sda": the first r13-relative access in it.
VARIABLES = [
    ("DefaultThread", "__OSThreadInit", "pair:0"),
    ("_stack_addr", "__OSThreadInit", "pair:1"),   # the main stack's top (its OSThread's stackBase)
    ("_stack_end", "__OSThreadInit", "pair:2"),    # its end
    ("__ArenaLo", "OSInit", "pair-after:8064310C:0"),  # MEM1's arena start with no debugger
    ("__OSArenaLo", "OSGetMEM1ArenaLo", "sda"),
    ("__OSArenaHi", "OSGetMEM1ArenaHi", "sda"),
    ("s_mem2ArenaLo", "OSGetMEM2ArenaLo", "sda"),
    ("s_mem2ArenaHi", "OSGetMEM2ArenaHi", "sda"),
]


class Dol:
    def __init__(self, path):
        self.raw = pathlib.Path(path).read_bytes()
        h = self.raw
        offs = struct.unpack(">18I", h[0:72])
        addrs = struct.unpack(">18I", h[72:144])
        sizes = struct.unpack(">18I", h[144:216])
        self.sections = [(addrs[i], sizes[i], offs[i], i < 7) for i in range(18) if sizes[i]]
        # r13 as __init_registers sets it: its first lis r13 / ori r13, in .init
        self.sda = 0
        a, s, o, t = self.sections[0]
        for i in range(o, o + s - 4, 4):
            w, lo = struct.unpack(">II", h[i:i + 8])
            if w >> 16 == 0x3DA0 and lo >> 16 == 0x61AD:
                self.sda = ((w & 0xFFFF) << 16) | (lo & 0xFFFF)
                break

    def read(self, addr, n):
        for a, s, o, t in self.sections:
            if a <= addr and addr + n <= a + s:
                return self.raw[o + addr - a:o + addr - a + n]
        return None

    def u32(self, addr):
        b = self.read(addr, 4)
        return struct.unpack(">I", b)[0] if b else None

    def text(self):
        return [(a, s, o) for a, s, o, t in self.sections if t]


def mask_word(w):
    op = w >> 26
    ra = (w >> 16) & 31
    if op == 18:
        return w & 0xFC000003
    if op in (12, 13, 14, 15, 24, 25):
        return w if op == 14 and ra == 0 else w & 0xFFFF0000
    if 32 <= op <= 55:
        return w if ra == 1 else w & 0xFFFF0000
    if op in (56, 57, 60, 61):
        return w if ra == 1 else w & 0xFFFFF000
    return w


def masked(blob):
    n = len(blob) // 4
    return struct.pack(">%dI" % n, *[mask_word(w) for w in struct.unpack(">%dI" % n, blob[:n * 4])])


def load_ogws(folder):
    folder = pathlib.Path(folder)
    objs, cur = [], None
    for line in (folder / "splits.txt").read_text().splitlines():
        s = line.strip()
        if line and not line[0].isspace() and s.endswith(":") and s != "Sections:":
            cur = s[:-1]
        m = re.match(r"\s+\.(?:text|init)\s+start:0x([0-9A-F]+) end:0x([0-9A-F]+)", line)
        if m and cur:
            objs.append((int(m.group(1), 16), int(m.group(2), 16), cur))
    objs.sort()
    starts = [o[0] for o in objs]

    def obj_of(a):
        i = bisect.bisect_right(starts, a) - 1
        return objs[i][2] if i >= 0 and objs[i][0] <= a < objs[i][1] else "?"

    funcs = []
    for line in (folder / "symbols.txt").read_text().splitlines():
        m = re.match(r"(\S+) = \.(?:text|init):0x([0-9A-F]+); // type:function size:0x([0-9A-F]+)", line)
        if m:
            a = int(m.group(2), 16)
            o = obj_of(a)
            if o.startswith(("revolution/", "RVLFaceLib/", "homebuttonMiniLib/", "MSL/", "MetroTRK/", "runtime")):
                funcs.append((a, int(m.group(3), 16), m.group(1), o))
    funcs.sort()
    return funcs


def match(funcs, ref, dol):
    """name -> address in `dol`, for the functions found."""
    texts = [(a, masked(dol.raw[o:o + s])) for a, s, o in dol.text()]

    def find_all(pat):
        hits = []
        for a, blob in texts:
            i = blob.find(pat)
            while i >= 0:
                if i % 4 == 0:
                    hits.append(a + i)
                i = blob.find(pat, i + 4)
        return hits

    def at(addr, n):
        b = dol.read(addr, n)
        return masked(b) if b and len(b) == n else None

    pats, found = {}, {}
    for a, size, name, o in funcs:
        b = ref.read(a, size)
        if not b or size < 4:
            continue
        pats[a] = masked(b)
        if size >= 16:
            hits = find_all(pats[a])
            if len(hits) == 1:
                found[a] = hits[0]
    changed = True
    while changed:
        changed = False
        for i, (a, size, name, o) in enumerate(funcs):
            if a in found or a not in pats:
                continue
            for j in (i - 1, i + 1):
                if 0 <= j < len(funcs) and funcs[j][0] in found and funcs[j][3] == o:
                    guess = found[funcs[j][0]] + (a - funcs[j][0])
                    if at(guess, size) == pats[a]:
                        found[a] = guess
                        changed = True
                        break
    names = {}
    for a, size, name, o in funcs:
        if a in found and name not in names:
            names[name] = found[a]
    return names


def variable(dol, start, how):
    """Evaluate a recipe on the function at `start`."""
    hi = {}
    pairs = []
    counting = not how.startswith("pair-after:")
    if how.startswith("pair-after:"):
        _, word, n = how.split(":")
        word, n = int(word, 16), int(n)
    elif how.startswith("pair:"):
        n = int(how.split(":")[1])
    for a in range(start, start + 0x800, 4):
        w = dol.u32(a)
        if w is None or w == 0x4E800020:  # blr: the function's end
            break
        op, rd, ra, imm = w >> 26, (w >> 21) & 31, (w >> 16) & 31, w & 0xFFFF
        simm = imm - 0x10000 if imm & 0x8000 else imm
        if how == "sda" and 32 <= op <= 47 and ra == 13:
            return (dol.sda + simm) & 0xFFFFFFFF
        if not counting:
            counting = w == word
            continue
        if op == 15 and ra == 0:
            hi[rd] = imm << 16
        elif op == 14 and ra in hi and ra != 0:
            pairs.append((hi.pop(ra) + simm) & 0xFFFFFFFF)
            if len(pairs) > n:
                return pairs[n]
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--ogws", required=True)
    ap.add_argument("--sports", required=True)
    ap.add_argument("--play", required=True)
    ap.add_argument("--resort", required=True)
    ap.add_argument("-o", default=str(ROOT / "rp/src/sdk_symbols.inc"))
    args = ap.parse_args()

    funcs = load_ogws(args.ogws)
    sports = Dol(args.sports)
    games = {"sports": {f[2]: f[0] for f in reversed(funcs)}}
    dols = {"sports": sports, "play": Dol(args.play), "resort": Dol(args.resort)}
    for g in ("play", "resort"):
        games[g] = match(funcs, sports, dols[g])
    out = ["// Generated by tools/analysis/sdk_symbols.py: where each SDK function and variable the",
           "// runtime uses sits in each game (Wii Sports from the ogws symbol map, CC0; Wii Play and",
           "// Wii Sports Resort by matching Wii Sports' code). 0: not in that game, or not found.",
           "// name, Wii Sports (RSPE01 rev 1), Wii Play (RHAE01 rev 1), Wii Sports Resort (RZTE01 rev 1)"]
    missing = {g: [] for g in games}
    for name in FUNCTIONS:
        row = []
        for g in ("sports", "play", "resort"):
            a = games[g].get(name, 0)
            if not a:
                missing[g].append(name)
            row.append(a)
        out.append('{"%s", {0x%08Xu, 0x%08Xu, 0x%08Xu}},' % (name, *row))
    for var, fn, how in VARIABLES:
        row = []
        for g in ("sports", "play", "resort"):
            start = games[g].get(fn, 0)
            row.append(variable(dols[g], start, how) if start else 0)
        out.append('{"%s", {0x%08Xu, 0x%08Xu, 0x%08Xu}},' % (var, *row))
    pathlib.Path(args.o).write_text("\n".join(out) + "\n", newline="\n")
    for g, names in missing.items():
        print(f"{g}: {len(FUNCTIONS) - len(names)} of {len(FUNCTIONS)} functions; not found: {' '.join(names)}")


if __name__ == "__main__":
    main()
