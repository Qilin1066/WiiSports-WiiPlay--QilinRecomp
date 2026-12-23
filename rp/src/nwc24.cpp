// WiiConnect24 (revolution/nwc24), as a console that is not online answers
// it. The games use it for one thing: RPSysNWC24Manager posts a letter to the
// Wii Message Board (the day's results, a Mii's birthday), optionally with a
// Mii (RFLCommitNWC24Msg). On a console the board is local and works offline;
// here each letter is kept as a text file in the data folder's message-board
// folder (its sender, date and text), with its Mii beside it as a .mii file,
// and written to the log. The scheduler (the background download task) has
// nothing to suspend.
//
// NWC24_OK is 0; every call here succeeds, as on a console whose message
// board has room.
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <system_error>

#include "boot.hpp"
#include "sdk.hpp"
#include "qilin/host/paths.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"

namespace rp {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

constexpr uint32_t kOk = 0;
// The console's WiiConnect24 user ID (the "Wii number" its Wii Menu shows): any
// fixed 16 digits; the letters are addressed to it.
constexpr uint64_t kUserId = 1234567890123456ull;
constexpr uint32_t kFaceBytes = 74;  // an RFLCharData: what NWC24SetMsgFaceData copies, and a .mii file holds

bool g_open = false;
uint32_t g_suspended = 0;
// What the game set, by guest address, read when the letter is committed: the library keeps the
// pointers it is given until then (the game's buffers stay alive through NWC24CommitMsg).
struct Letter {
    uint32_t text = 0, size = 0;   // UTF-16 (big-endian) text, its size in bytes
    uint32_t name = 0, chars = 0;  // the sender's name in UTF-16 (NWC24SetMsgAltName), its length in characters
    uint32_t face = 0;             // a Mii (RFLCharData), or 0
    uint16_t year = 0;             // the board's date (NWC24SetMsgMBRegDate), or 0
    uint8_t month = 0, day = 0;
};
std::map<uint32_t, Letter> g_letters;  // by NWC24MsgObj address

void ok(Cpu& c) { c.r[3] = kOk; }

// UTF-16 text in UTF-8, up to `bytes` bytes (2048 at most) or its terminator: a Mii's name or a word
// with an accent (the French and Spanish text) as written, not "?". A lone surrogate is U+FFFD.
// `lines`: its line breaks kept (the letter's file); else on one line (the log).
std::string utf8_of(uint32_t text, uint32_t bytes, bool lines) {
    std::string out;
    const auto put = [&](uint32_t cp) {
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | cp >> 6), out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | cp >> 12), out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | cp >> 18), out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)), out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    };
    if (!text) return out;
    const uint32_t end = bytes < 2048 ? bytes : 2048;
    for (uint32_t i = 0; i + 1 < end; i += 2) {
        const uint32_t ch = rt::peek16(text + i);
        if (ch == 0) break;
        if (ch == '\r' && lines) {
            continue;  // (a CR LF pair is one break)
        } else if (ch == '\n' || ch == '\r' || ch == '\t') {
            out += lines ? static_cast<char>(ch) : ' ';
        } else if (ch < 0x20 || ch == 0x7F) {
            out += '?';  // (no control characters in the log or the file)
        } else if (ch >= 0xD800 && ch < 0xDC00 && i + 3 < end) {
            const uint32_t low = rt::peek16(text + i + 2);
            if (low >= 0xDC00 && low < 0xE000) put(0x10000 + ((ch - 0xD800) << 10) + (low - 0xDC00)), i += 2;
            else put(0xFFFD);
        } else {
            put(ch >= 0xD800 && ch < 0xE000 ? 0xFFFD : ch);
        }
    }
    return out;
}

// The letter kept on the board: <data folder>/message-board/<date and time>.txt (" 2", " 3" ... for
// several in one second), and its Mii as the same name's .mii. The path of the text, or empty (said
// in the log) if it can't be written.
std::filesystem::path keep_letter(const Letter& l, const std::string& text, const std::string& from) {
    namespace fs = std::filesystem;
    const fs::path folder = qilin::host::user_folder() / "message-board";
    std::error_code ec;
    fs::create_directories(folder, ec);
    const std::time_t now = std::time(nullptr);
    const std::tm* local = now == std::time_t(-1) ? nullptr : std::localtime(&now);
    char stamp[32] = "letter";
    if (local) std::strftime(stamp, sizeof stamp, "%Y-%m-%d %H.%M.%S", local);
    fs::path file;
    for (unsigned n = 1; n < 1000; ++n) {
        const std::string stem = n == 1 ? std::string(stamp) : std::string(stamp) + " " + std::to_string(n);
        file = folder / qilin::native_path(stem + ".txt");
        if (!fs::exists(file, ec) && !fs::exists(fs::path(file).replace_extension(".mii"), ec)) break;
    }
    char date[32] = "";
    if (l.year && l.month >= 1 && l.month <= 12 && l.day >= 1 && l.day <= 31)
        std::snprintf(date, sizeof date, "%04u-%02u-%02u", unsigned(l.year), unsigned(l.month), unsigned(l.day));
    else if (local)
        std::strftime(date, sizeof date, "%Y-%m-%d", local);
    std::string body = std::string("A letter to the Wii Message Board from ") + game().title + "\n";
    if (!from.empty()) body += "From: " + from + "\n";
    if (*date) body += std::string("Date: ") + date + "\n";
    if (l.face) body += "Mii: " + qilin::utf8_path(fs::path(file).replace_extension(".mii").filename()) + "\n";
    body += "\n" + text + "\n";
    if (!rt::write_file_atomically(file, body)) {
        rt::log("Wii Message Board: the letter can't be kept in %s", qilin::utf8_path(folder).c_str());
        return {};
    }
    if (l.face) {
        const std::string_view mii(reinterpret_cast<const char*>(rt::guest_ptr(l.face)), kFaceBytes);
        if (!rt::write_file_atomically(fs::path(file).replace_extension(".mii"), mii))
            rt::log("Wii Message Board: the letter's Mii can't be kept beside %s", qilin::utf8_path(file).c_str());
    }
    return file;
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
void NWC24SetMsgText(Cpu& c) {  // (msg, text, size in bytes, charset, encoding)
    Letter& l = g_letters[c.r[3]];
    l.text = c.r[4], l.size = c.r[5];
    ok(c);
}
void NWC24SetMsgAltName(Cpu& c) {  // (msg, name, length in characters with the terminator: 35 at most)
    Letter& l = g_letters[c.r[3]];
    l.name = c.r[4], l.chars = c.r[5] > 35 ? 35 : c.r[5];
    ok(c);
}
void NWC24SetMsgFaceData(Cpu& c) {  // (msg, const RFLCharData*)
    g_letters[c.r[3]].face = c.r[4];
    ok(c);
}
void NWC24SetMsgMBRegDate(Cpu& c) {  // (msg, year, month, day)
    Letter& l = g_letters[c.r[3]];
    l.year = static_cast<uint16_t>(c.r[4]), l.month = static_cast<uint8_t>(c.r[5]), l.day = static_cast<uint8_t>(c.r[6]);
    ok(c);
}
void NWC24CommitMsg(Cpu& c) {  // (msg)
    const Letter l = g_letters[c.r[3]];
    g_letters.erase(c.r[3]);
    const std::string from = utf8_of(l.name, 2 * l.chars, false);
    const std::filesystem::path kept = keep_letter(l, utf8_of(l.text, l.size, true), from);
    const std::string text = utf8_of(l.text, l.size, false);
    if (kept.empty())
        rt::log("Wii Message Board: a letter from the game (not kept): %s", text.c_str());
    else
        rt::log("Wii Message Board: a letter from the game%s%s, kept as %s: %s", from.empty() ? "" : ", from ", from.c_str(),
                qilin::utf8_path(kept).c_str(), text.c_str());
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
    {"NWC24SetMsgAltName", NWC24SetMsgAltName},
    {"NWC24SetMsgFaceData", NWC24SetMsgFaceData},
    {"NWC24SetMsgMBNoReply", ok},
    {"NWC24SetMsgMBRegDate", NWC24SetMsgMBRegDate},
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
