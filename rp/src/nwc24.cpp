// WiiConnect24 (revolution/nwc24), as a console that is not online answers
// it. The games use it for one thing: RPSysNWC24Manager posts a letter to the
// Wii Message Board (the day's results, a Mii's birthday), optionally with a
// Mii (RFLCommitNWC24Msg). On a console the board is local and works offline;
// there is no board here, so each letter is accepted, written to the log, and
// dropped. The scheduler (the background download task) has nothing to
// suspend.
//
// NWC24_OK is 0; every call here succeeds, as on a console whose message
// board has room.
#include <map>
#include <string>

#include "boot.hpp"
#include "sdk.hpp"

namespace wiiplay {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

constexpr uint32_t kOk = 0;
// The console's WiiConnect24 user ID (the "Wii number" its Wii Menu shows): any
// fixed 16 digits; the letters are addressed to it.
constexpr uint64_t kUserId = 1234567890123456ull;

bool g_open = false;
uint32_t g_suspended = 0;
struct Letter {
    uint32_t text = 0, size = 0;  // UTF-16 (big-endian) text in guest memory, as set
};
std::map<uint32_t, Letter> g_letters;  // by NWC24MsgObj address

void ok(Cpu& c) { c.r[3] = kOk; }

void NWC24SuspendScheduler(Cpu& c) { c.r[3] = g_suspended++; }  // -> how many suspends before (>= 0: done)
void NWC24ResumeScheduler(Cpu& c) { c.r[3] = g_suspended ? g_suspended-- : 0; }
void NWC24OpenLib(Cpu& c) {  // (work)
    g_open = true;
    ok(c);
}
void NWC24CloseLib(Cpu& c) {
    g_open = false;
    ok(c);
}
void NWC24IsMsgLibOpened(Cpu& c) { c.r[3] = g_open; }
void NWC24GetMyUserId(Cpu& c) {  // (u64* id)
    rt::poke32(c.r[3], static_cast<uint32_t>(kUserId >> 32));
    rt::poke32(c.r[3] + 4, static_cast<uint32_t>(kUserId));
    ok(c);
}
void NWC24InitMsgObj(Cpu& c) {  // (msg, type)
    g_letters[c.r[3]] = {};
    ok(c);
}
void NWC24SetMsgText(Cpu& c) {  // (msg, text, size, charset, encoding)
    g_letters[c.r[3]] = {c.r[4], c.r[5]};
    ok(c);
}
void NWC24CommitMsg(Cpu& c) {  // (msg)
    const Letter l = g_letters[c.r[3]];
    g_letters.erase(c.r[3]);
    std::string text;
    for (uint32_t i = 0; i + 1 < l.size && i < 2048; i += 2) {
        const uint16_t ch = rt::peek16(l.text + i);
        if (ch == 0) break;
        text += ch == '\n' ? ' ' : ch < 0x80 ? static_cast<char>(ch) : '?';
    }
    rt::log("Wii Message Board: a letter from the game (there is no board here, so it isn't kept): %s", text.c_str());
    ok(c);
}

// Downloads (Wii Sports Resort's 2009 library): this console has WiiConnect24
// turned off in its settings, so NWC24Check answers as it does then
// (NWC24_ERR_DISABLED, with the detail code its error shows), and so does
// everything about download tasks, which the game reaches only past the check.
constexpr uint32_t kDisabled = static_cast<uint32_t>(-39);
constexpr uint32_t kDisabledDetail = 0xFFFE55ADu;  // -109139
uint32_t g_error = 0;
void NWC24Check(Cpu& c) {  // (what for) -> NWC24_OK or why not
    g_error = kDisabledDetail;
    c.r[3] = kDisabled;
}
void NWC24GetErrorCode(Cpu& c) { c.r[3] = g_error; }
void wc24_off(Cpu& c) { c.r[3] = kDisabled; }

const Hle kReplacements[] = {
    {"NWC24SuspendScheduler", NWC24SuspendScheduler},
    {"NWC24ResumeScheduler", NWC24ResumeScheduler},
    {"NWC24OpenLib", NWC24OpenLib},
    {"NWC24CloseLib", NWC24CloseLib},
    {"NWC24IsMsgLibOpened", NWC24IsMsgLibOpened},
    {"NWC24GetMyUserId", NWC24GetMyUserId},
    {"NWC24InitMsgObj", NWC24InitMsgObj},
    {"NWC24SetMsgToId", ok},
    {"NWC24SetMsgText", NWC24SetMsgText},
    {"NWC24SetMsgAltName", ok},
    {"NWC24SetMsgFaceData", ok},
    {"NWC24SetMsgMBNoReply", ok},
    {"NWC24SetMsgMBRegDate", ok},
    {"NWC24CommitMsg", NWC24CommitMsg},
    // Wii Sports Resort's: NWC24Check first, and a download task (its EGG's
    // download manager) only if it passes.
    {"NWC24Check", NWC24Check},
    {"NWC24GetErrorCode", NWC24GetErrorCode},
    {"NWC24_DlTaskInit", wc24_off},
    {"NWC24SetDlPriority", wc24_off},
    {"NWC24_DlTaskSetA", wc24_off},
    {"NWC24_DlTaskSetB", wc24_off},
    {"NWC24SetDlUrl", wc24_off},
    {"NWC24_DlTaskSetC", wc24_off},
    {"NWC24_DlTaskSetD", wc24_off},
    {"NWC24SetDlCount", wc24_off},
    {"NWC24DumpDlTask", wc24_off},
    {"NWC24GetDlTaskMine", wc24_off},
    {"NWC24UpdateDlTask", wc24_off},
    {"NWC24DeleteDlTask", wc24_off},
    {"NWC24AddDlTask", wc24_off},
    {"NWC24_DlTaskCall", wc24_off},
    {"NWC24GetDlVfPath", wc24_off},
    {"NWC24CreateDlVf", wc24_off},
    {"NWC24SetDlPublicKey", wc24_off},
    {"NWC24SetDlSecretKey", wc24_off},
};

}  // namespace

std::span<const rt::Provided> nwc24_replacements() {
    static const auto list = resolve(kReplacements);
    return list;
}

}  // namespace wiiplay
