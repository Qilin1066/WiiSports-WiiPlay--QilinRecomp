// The console's settings (sc.cpp) and WiiConnect24 offline (nwc24.cpp), called by name over
// synthetic guest memory, with the log read back: what the games are told, and what is said.
#include "boot.hpp"
#include "sc.hpp"
#include "sdk.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/report.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <random>
#include <string>

namespace rt = qilin::rt;
namespace fs = std::filesystem;
namespace {
fs::path folder;
}
namespace qilin::host {
fs::path user_folder() { return folder; }
}  // namespace qilin::host

int main() {
    const fs::path root = fs::temp_directory_path() / ("rp-console-test-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(std::random_device{}()));
    std::error_code ec;
    fs::create_directories(root, ec);
    folder = root;
    const fs::path log_path = root / "test.log";
    std::FILE* log_file = rt::open_file(log_path, "w+b");
    if (!log_file) {
        std::fprintf(stderr, "FAIL can't open the test's log %s\n", log_path.string().c_str());
        return 1;
    }
    rt::set_log_file(log_file);
    long log_read = 0;
    // What was logged since the last look.
    const auto logged = [&] {
        std::fflush(log_file);
        std::fseek(log_file, log_read, SEEK_SET);
        std::string text;
        char buf[4096];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, log_file)) > 0;) text.append(buf, n);
        log_read = std::ftell(log_file);
        std::fseek(log_file, 0, SEEK_END);
        return text;
    };

    rt::init({{}, {}});
    // The tests' game is Wii Play (languages 1, 3, 4); every SDK function at a made-up address.
    rp::set_symbol_lookup([](std::string_view) { return 0x80000004u; });
    auto cpu = rt::new_cpu();
    int failures = 0;
    const auto check = [&](bool ok, const char* what) {
        std::printf("%s %s\n", ok ? "ok" : "FAIL", what);
        if (!ok) ++failures;
    };
    const auto call = [&](const char* name, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0) {
        cpu.r[3] = a, cpu.r[4] = b, cpu.r[5] = c;
        for (const auto list : {rp::sc_replacements(), rp::nwc24_replacements()})
            for (const auto& replacement : list)
                if (std::strcmp(name, replacement.name) == 0) {
                    replacement.fn(cpu);
                    return cpu.r[3];
                }
        std::fprintf(stderr, "unknown test replacement: %s\n", name);
        ++failures;
        return 0xDEADDEADu;
    };
    constexpr uint32_t out = 0x80100000, text = 0x80100100, msg = 0x80100800;

    // ---- SC ----
    rp::set_console(3, false, 0);
    check(call("SCGetLanguage") == 3 && call("SCGetAspectRatio") == 0 && call("SCGetSoundMode") == 0,
          "the settings' language (on the disc), 4:3 and mono");
    check(logged().find("isn't on this disc") == std::string::npos, "a language the disc has: nothing said");
    rp::set_console(2, true, 1);
    check(call("SCGetLanguage") == 1 && call("SCGetAspectRatio") == 1 && call("SCGetSoundMode") == 1,
          "German, not on a USA disc: English; 16:9 and stereo");
    check(logged().find("console: language 2 (German) isn't on this disc: the game is in English") != std::string::npos,
          "the language not on the disc is said in the log");
    check(call("SCGetProductArea") == rp::kProductAreaUsa && call("SCGetProgressiveMode") == 1 && call("SCGetEuRgb60Mode") == 0,
          "a USA console, progressive scan, no PAL 60");
    rt::poke32(out, 0x12345678u);
    check(call("SCGetCounterBias", out) == 1 && rt::peek32(out) == 0, "the clock's bias: none, and TRUE");
    call("SCSetWpadSpeakerVolume", 200);
    check(call("SCGetWpadSpeakerVolume") == 127, "the speaker's volume is kept, at most 127");
    call("SCSetWpadSpeakerVolume", 0x58);
    call("SCSetWpadMotorMode", 0);
    check(call("SCGetWpadMotorMode") == 0 && !rp::console_settings().rumble, "rumble turned off is kept");
    call("SCSetWpadMotorMode", 1);
    check(call("SCGetWpadMotorMode") == 1, "and on again");
    check(call("SCGetEULA") == 0 && call("SCGetSimpleAddressRegionIdHi", out) == 0, "WiiConnect24's terms and address: none");
    // MPLS.MOVIE, in the data folder: not seen, then seen. A folder it can't be written to: said.
    check(call("SCGetMplsMoviePlay") == 0 && !rp::mpls_movie_seen(), "the MotionPlus movie isn't seen yet");
    rp::set_mpls_movie_seen();
    check(call("SCGetMplsMoviePlay") == 1 && rp::mpls_movie_seen(), "marked seen, it stays seen");
    check(logged().find("can't mark it seen") == std::string::npos, "nothing said when it's marked");
    folder = root / "missing" / "folder";
    rp::set_mpls_movie_seen();
    check(logged().find("MotionPlus movie: can't mark it seen") != std::string::npos, "a mark that can't be written is said in the log");
    // (Still seen for this run and the restart it is marked for: the game asked for the movie again
    // after its restart, and restarted again, for ever.)
    check(rp::mpls_movie_seen() && call("SCGetMplsMoviePlay") == 1, "and seen all the same until the program ends");
    folder = root;

    // ---- WiiConnect24 ----
    check(call("NWC24SuspendScheduler") == 0 && call("NWC24SuspendScheduler") == 1 && call("NWC24ResumeScheduler") == 2 &&
              call("NWC24ResumeScheduler") == 1 && call("NWC24ResumeScheduler") == 0,
          "the scheduler's suspends are counted, and resumed one at a time");
    check(call("NWC24IsMsgLibOpened") == 0 && call("NWC24OpenLib") == 0 && call("NWC24IsMsgLibOpened") == 1 &&
              call("NWC24CloseLib") == 0 && call("NWC24IsMsgLibOpened") == 0,
          "the message library opens and closes");
    check(call("NWC24GetMyUserId", out) == 0 && (uint64_t{rt::peek32(out)} << 32 | rt::peek32(out + 4)) == 1234567890123456ull,
          "the console's Wii number");
    // A letter in UTF-16: "Bonne fête" (U+00EA), a line break, an emoji (a surrogate pair), a lone high
    // surrogate at the end, then the terminator. Logged on one line in UTF-8.
    const uint16_t letter[] = {'B', 'o', 'n', 'n', 'e', ' ', 'f', 0x00EA, 't', 'e', '\n', 0xD83D, 0xDE00, '!', 0xD800, 0};
    for (size_t i = 0; i < std::size(letter); ++i) rt::poke16(text + static_cast<uint32_t>(i) * 2, letter[i]);
    check(call("NWC24InitMsgObj", msg, 1) == 0 && call("NWC24SetMsgText", msg, text, sizeof letter) == 0 &&
              call("NWC24CommitMsg", msg) == 0, "a letter is accepted");
    const std::string said = logged();
    check(said.find("isn't kept): Bonne f\xC3\xAAte \xF0\x9F\x98\x80!\xEF\xBF\xBD\n") != std::string::npos ||
              said.find("isn't kept): Bonne f\xC3\xAAte \xF0\x9F\x98\x80!\xEF\xBF\xBD\r\n") != std::string::npos,
          "the letter's text is logged in UTF-8, on one line");
    check(call("NWC24Check", 0) == static_cast<uint32_t>(-39) && call("NWC24GetErrorCode") == 0xFFFE55ADu &&
              call("NWC24_DlTaskInit") == static_cast<uint32_t>(-39),
          "WiiConnect24 is off: the check and the downloads say so, with the error code");

    rt::set_log_file(nullptr);
    std::fclose(log_file);
    fs::remove_all(root, ec);
    if (failures) std::fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
