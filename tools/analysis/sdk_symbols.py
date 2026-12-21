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
distance from it says.

Wii Sports Resort's 2009 SDK changed most functions a little, so for it a
second pass aligns the functions between two found ones: Wii Sports' in order
against Resort's in order (its function list from `qilin cfg --json`), each
pair scored by how alike their masked code is (equal, or at least 60% the
same instructions in order, at sizes within a third of each other), the
alignment keeping order and the best total. What is found that way becomes a
fixed point for the next round. The functions it can't find (new in the 2009
SDK, or rewritten) are in RESORT_READ, found by reading Resort's code; each
must start a function, and must agree with what exact matching finds (it
overrides the alignment's guesses). Wii Play's
few functions that Wii Sports doesn't link are in PLAY_READ. What isn't found
is 0 in the table.

Variables come from the code that uses them (see VARIABLES below).

The table is the supported builds'. Any build is found again at lift time by
the shapes tools/analysis/sdk_fingerprints.py makes from it
(recomp/src/sdk_fingerprints.inc): run that after changing the table
(qilin_sdk_match_test fails until it is).

  python tools/analysis/sdk_symbols.py --ogws third_party/ogws/RSPE01_01 \\
      --sports <disc>/sys/main.dol --play <disc>/sys/main.dol --resort <disc>/sys/main.dol \\
      --resort-cfg <qilin cfg --json of Resort's main.dol> [-o rp/src/sdk_symbols.inc]
"""
import argparse
import bisect
import difflib
import json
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
OSTicksToCalendarTime NETGetUniversalCalendar OSCalendarTimeToTicks OSReturnToMenu OSReturnToDataManager OSShutdownSystem OSRestart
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
WPADSetAutoSleepTime WPADiGetMplsStatus WPADiControlMpls WPADiGetMplsCalibration WPADSetCallbackByKPAD
SCGetMplsMoviePlay
""".split()

# Wii Sports Resort's functions that matching doesn't find, by reading its code:
# what each does, whom it calls and who calls it. A name with an underscore after
# the library's is no SDK name, but says what the function is.
RESORT_READ = {
    "WPAD_WUDSettingBranch": 0x800242D0,  # a one-instruction branch into WUD's settings
    "WPADInit": 0x8001F280, "WPADStartFastSimpleSync": 0x8001F2F0, "WPADStopSimpleSync": 0x8001F300,
    "WPADStartClearDevice": 0x8001F310, "WPADSetSimpleSyncCallback": 0x8001F320,
    "WPADSetClearDeviceCallback": 0x8001F330, "WPADRegisterAllocator": 0x8001F340,
    "WPADGetWorkMemorySize": 0x8001F350, "WPADGetStatus": 0x8001F360, "WPADGetRadioSensitivity": 0x8001F370,
    "WPADGetSensorBarPosition": 0x8001F3C0, "WPADGetAccGravityUnit": 0x80020460, "WPADDisconnect": 0x80020570,
    "WPADSetAutoSleepTime": 0x80020630, "WPADProbe": 0x80020670, "WPADSetSamplingCallback": 0x80020700,
    "WPADSetConnectCallback": 0x80020790, "WPADSetExtensionCallback": 0x80020820, "WPADGetDataFormat": 0x80020880,
    "WPADSetDataFormat": 0x800208D0, "WPADGetInfoAsync": 0x80020A00, "WPADControlMotor": 0x80020C20,
    "WPADEnableMotor": 0x80020CF0, "WPADIsMotorEnabled": 0x80020D30, "WPADSaveConfig": 0x80020F60,
    "WPADRead": 0x80021010, "WPADIsSpeakerEnabled": 0x80021430, "WPADControlSpeaker": 0x80021480,
    "WPADGetSpeakerVolume": 0x80022A80, "WPADSetSpeakerVolume": 0x80022AC0, "WPADCanSendStreamData": 0x80022C50,
    "WPADSendStreamData": 0x80022CE0, "WPADGetDpdSensitivity": 0x80022EF0, "WPADSetSensorBarPower": 0x80022F30,
    "WPADIsDpdEnabled": 0x80022F90, "WPADControlDpd": 0x80023020, "WPADControlBLC": 0x800240A0,
    "WPADiGetMplsStatus": 0x800242E0, "WPADiControlMpls": 0x800254C0, "WPADiGetMplsCalibration": 0x80025830,
    "WPADSetCallbackByKPAD": 0x800261A0, "WPADWriteExtReg": 0x8002D5C0,
    "InitializeUART": 0x8002E010, "OSTicksToCalendarTime": 0x8004F330, "OSReturnToMenu": 0x8004CBB0,
    "OSReturnToDataManager": 0x8004CBF0, "OSExecl": 0x80048DF0, "DVDInit": 0x8009B160,
    "DVDCancel": 0x8009F800, "DVDCheckDiskAsync": 0x8009FA10, "NANDInit": 0x80042900,
    "NANDPrivateSafeOpenAsync": 0x80041800,
    "NANDGetType": 0x80042F10, "NANDPrivateGetTypeAsync": 0x80042F60, "VIConfigure": 0x80057680,
    "SCGetMplsMoviePlay": 0x80054320, "SCGetSimpleAddressRegionIdHi": 0x800544A0, "SCGetEULA": 0x800545D0,
    "__TRK_write_console": 0x8001A888, "WriteUARTN": 0x8002E060,
    "NANDCreate": 0x8003FE20, "NANDPrivateCreate": 0x8003FF30, "NANDPrivateCreateAsync": 0x80040020,
    "NANDCreateDir": 0x80040660, "NANDPrivateCreateDir": 0x80040770, "NANDPrivateCreateDirAsync": 0x80040870,
    # (a two-instruction entry into the function after it, which matching finds)
    "NANDSafeCloseAsync": 0x80041E10,
    "OSFillFPUContext": 0x80047020, "OSGetPhysicalMem1Size": 0x8004B910, "OSProtectRange": 0x8004B9E0,
    "OSReturnToSetting": 0x8004CC30, "OSDisableScheduler": 0x8004DD00, "OSEnableScheduler": 0x8004DD40,
    "NETCalcCRC32": 0x800516D0, "PPCMfmsr": 0x8006BFA0, "PPCMtmsr": 0x8006BFB0,
    # VI: the retraces left before the picture dims (0 once it has)
    "VI_RetracesUntilDimming": 0x800586B0,
    # WiiConnect24: the check before any use, the last error's detail, and the
    # download tasks (the ones with no name here set fields of a task)
    "NWC24Check": 0x800D45A0, "NWC24GetErrorCode": 0x800D47F0, "NWC24_DlTaskInit": 0x800DB930,
    "NWC24SetDlPriority": 0x800DBAD0, "NWC24_DlTaskSetA": 0x800DBB70, "NWC24_DlTaskSetB": 0x800DBCC0,
    "NWC24SetDlUrl": 0x800DBD60, "NWC24_DlTaskSetC": 0x800DBE60, "NWC24_DlTaskSetD": 0x800DBF10,
    "NWC24SetDlCount": 0x800DBFC0, "NWC24DumpDlTask": 0x800DC060, "NWC24GetDlTaskMine": 0x800DC0E0,
    "NWC24UpdateDlTask": 0x800DC600, "NWC24DeleteDlTask": 0x800DC7F0, "NWC24AddDlTask": 0x800DC8F0,
    "NWC24_DlTaskCall": 0x800DCD20, "NWC24GetDlVfPath": 0x800DCD50, "NWC24CreateDlVf": 0x800DCDD0,
    "NWC24SetDlPublicKey": 0x800DCEF0, "NWC24SetDlSecretKey": 0x800DD060,
}
RESORT_ONLY = [n for n in RESORT_READ if n not in FUNCTIONS]
# Wii Play's, by reading its code: functions Wii Sports doesn't link.
PLAY_READ = {"PADControlMotor": 0x800CA884, "DVDCheckDiskAsync": 0x8013DC58}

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


def align(funcs, ref, dol, cfg, found):
    """More of `found` (name -> address in `dol`): between each two functions found, Wii
    Sports' functions in order aligned against `dol`'s (cfg: qilin cfg --json), by
    how alike their masked code is. Rounds until nothing more is found."""
    rfuncs = sorted((int(f["start"], 16), int(f["end"], 16)) for f in cfg["functions"])
    rstarts = [a for a, e in rfuncs]
    sfuncs = [(a, size) for a, size, name, o in funcs]
    sstarts = [a for a, s in sfuncs]

    def words(d, a, n):
        b = d.read(a, n) or b""
        k = len(b) // 4
        w = [mask_word(x) for x in struct.unpack(">%dI" % k, b[:k * 4])]
        while w and w[-1] == 0:  # the padding to the next function
            w.pop()
        return tuple(w)

    def alike(x, y):
        if not x or not y:
            return 0.0
        if x == y:
            return 1.0
        if not 0.75 <= len(y) / len(x) <= 4 / 3:
            return 0.0
        return difflib.SequenceMatcher(None, x, y, autojunk=False).ratio()

    by_addr = {a: found[name] for a, size, name, o in funcs if name in found}
    while True:
        anchors = sorted(by_addr.items())
        new = {}
        for (a0, r0), (a1, r1) in zip(anchors, anchors[1:]):
            if not r0 < r1 or r1 - r0 > 0x8000 or a1 - a0 > 0x8000:
                continue
            s = [f for f in sfuncs[bisect.bisect_right(sstarts, a0):bisect.bisect_left(sstarts, a1)] if f[0] not in by_addr]
            r = [(a, e - a) for a, e in rfuncs[bisect.bisect_right(rstarts, r0):bisect.bisect_left(rstarts, r1)]]
            if not s or not r or len(s) * len(r) > 4000:
                continue
            sw = [words(ref, a, n) for a, n in s]
            rw = [words(dol, a, n) for a, n in r]
            best = [[0.0] * (len(r) + 1) for _ in range(len(s) + 1)]
            move = [[0] * (len(r) + 1) for _ in range(len(s) + 1)]
            for i in range(1, len(s) + 1):
                for j in range(1, len(r) + 1):
                    options = [(best[i - 1][j], 1), (best[i][j - 1], 2)]
                    score = alike(sw[i - 1], rw[j - 1])
                    if score >= 0.6:
                        options.append((best[i - 1][j - 1] + score, 3))
                    best[i][j], move[i][j] = max(options)
            i, j = len(s), len(r)
            while i and j:
                if move[i][j] == 3:
                    new[s[i - 1][0]] = r[j - 1][0]
                    i, j = i - 1, j - 1
                elif move[i][j] == 1:
                    i -= 1
                else:
                    j -= 1
        if not new:
            break
        by_addr.update(new)
    for a, size, name, o in funcs:
        if a in by_addr and name not in found:
            found[name] = by_addr[a]
    return found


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
    ap.add_argument("--resort-cfg", required=True, help="qilin cfg --json of Resort's main.dol")
    ap.add_argument("-o", default=str(ROOT / "rp/src/sdk_symbols.inc"))
    args = ap.parse_args()

    funcs = load_ogws(args.ogws)
    sports = Dol(args.sports)
    games = {"sports": {f[2]: f[0] for f in reversed(funcs)}}
    dols = {"sports": sports, "play": Dol(args.play), "resort": Dol(args.resort)}
    for g in ("play", "resort"):
        games[g] = match(funcs, sports, dols[g])
    cfg = json.loads(pathlib.Path(args.resort_cfg).read_text())
    starts = {int(f["start"], 16) for f in cfg["functions"]}
    exact = dict(games["resort"])
    resort = align(funcs, sports, dols["resort"], cfg, games["resort"])
    for name, a in RESORT_READ.items():
        if a not in starts:
            raise SystemExit(f"RESORT_READ: {name} at {a:08X} starts no function in Resort")
        if exact.get(name, a) != a:
            raise SystemExit(f"RESORT_READ: {name} at {a:08X}, but matching finds it at {exact[name]:08X}")
        resort[name] = a
    for name, a in PLAY_READ.items():
        if games["play"].get(name, a) != a:
            raise SystemExit(f"PLAY_READ: {name} at {a:08X}, but matching finds it at {games['play'][name]:08X}")
        games["play"][name] = a
    names = FUNCTIONS + RESORT_ONLY
    out = ["// Generated by tools/analysis/sdk_symbols.py: where each SDK function and variable the",
           "// runtime uses sits in each game (Wii Sports from the ogws symbol map, CC0; Wii Play and",
           "// Wii Sports Resort by matching Wii Sports' code, and by reading their code for what",
           "// Wii Sports doesn't link and Resort's 2009 SDK changed). 0: not in that game, or not found.",
           "// name, Wii Sports (RSPE01 rev 1), Wii Play (RHAE01 rev 1), Wii Sports Resort (RZTE01 rev 1)"]
    missing = {g: [] for g in games}
    for name in names:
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
    for g, absent in missing.items():
        print(f"{g}: {len(names) - len(absent)} of {len(names)} functions; not found: {' '.join(absent)}")


if __name__ == "__main__":
    main()
