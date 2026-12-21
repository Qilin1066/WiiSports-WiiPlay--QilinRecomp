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

namespace rp {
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

// A letter's UTF-16 text in UTF-8 for the log, on one line, up to 1024 characters: a Mii's name
// or a word with an accent (the French and Spanish text) as written, not "?". A lone surrogate is
// U+FFFD.
std::string letter_text(const Letter& l) {
    std::string text;
    const auto put = [&](uint32_t cp) {
        if (cp < 0x80) {
            text += static_cast<char>(cp);
        } else if (cp < 0x800) {
            text += static_cast<char>(0xC0 | cp >> 6), text += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            text += static_cast<char>(0xE0 | cp >> 12), text += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            text += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            text += static_cast<char>(0xF0 | cp >> 18), text += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            text += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)), text += static_cast<char>(0x80 | (cp & 0x3F));
        }
    };
    const uint32_t end = l.size < 2048 ? l.size : 2048;
    for (uint32_t i = 0; i + 1 < end; i += 2) {
        const uint32_t ch = rt::peek16(l.text + i);
        if (ch == 0) break;
        if (ch == '\n' || ch == '\r' || ch == '\t') {
            text += ' ';
        } else if (ch < 0x20 || ch == 0x7F) {
            text += '?';  // (no control characters in the log)
        } else if (ch >= 0xD800 && ch < 0xDC00 && i + 3 < end) {
            const uint32_t low = rt::peek16(l.text + i + 2);
            if (low >= 0xDC00 && low < 0xE000) put(0x10000 + ((ch - 0xD800) << 10) + (low - 0xDC00)), i += 2;
            else put(0xFFFD);
        } else {
            put(ch >= 0xD800 && ch < 0xE000 ? 0xFFFD : ch);
        }
    }
    return text;
}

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
    const std::string text = letter_text(l);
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

}  // namespace rp
