// Exercise the actual extracted-disc loader with synthetic FST bytes and no game files.
#include "../src/dvd.cpp"
#include <cstring>
#include <fstream>
#include <stdexcept>
namespace fs = std::filesystem;
namespace { fs::path folder; unsigned failures = 0; }
namespace qilin::rt {
[[noreturn]] void fatal(Cpu*, const char*, ...) { throw std::runtime_error("invalid disc table"); }
void log(const char*, ...) {}
// 4 KB of MEM1 from 80000000, where the test's addresses are (dvd.cpp checks that a read's buffer is
// in guest memory).
uint8_t* guest_base() {
    static uint8_t memory[4096];
    return reinterpret_cast<uint8_t*>(reinterpret_cast<uintptr_t>(memory) - 0x80000000u);
}
}
namespace rp {
// A game no SDK column names (its addresses 0), with its strings set: sdk_address reads the ID.
const Game& game() {
    static const Game selected = [] { Game g{}; g.id = "TEST01"; g.exe = g.title = g.region = g.plan = "test"; return g; }();
    return selected;
}
const fs::path& game_folder() { return folder; }
std::string guest_string(uint32_t, size_t) { return {}; }  // (the paths a game asks for: not asked for here)
std::vector<std::function<void(rt::Cpu&)>> posted;  // the interrupts, run when the test says
std::vector<std::pair<uint32_t, int32_t>> called;    // guest callbacks: (function, result)
void post_interrupt(std::function<void(rt::Cpu&)> work) { posted.push_back(std::move(work)); }
void deliver_interrupts(rt::Cpu&) {}
bool enabled = true, called_enabled = true;  // the interrupts, and as the last callback found them
bool interrupts_enabled() { return enabled; }
void set_interrupts_enabled(bool on) { enabled = on; }
void guest_callback(rt::Cpu&, uint32_t fn, uint32_t a0, uint32_t) { called.emplace_back(fn, static_cast<int32_t>(a0)); called_enabled = enabled; }
// Reads beside the game (the reader thread) only where the test asks: the rest read on its thread.
bool replay_mode = true;
bool replay() { return replay_mode; }
std::function<void()> timer_poll;
void add_timer_source(std::function<void()> poll, std::function<uint64_t()>, bool) { timer_poll = std::move(poll); }
uint64_t time_base() { return 0; }
void wake_idle() {}
void wait_on(rt::Cpu&, uint32_t) {}
void wake_all(rt::Cpu&, uint32_t) {}
bool can_wait() { return false; }
void note_host_wait(HostWait, uint64_t) {}
HostWaitTimer::HostWaitTimer(HostWait kind) : kind_(kind), began_(0) {}
HostWaitTimer::~HostWaitTimer() { note_host_wait(kind_, began_); }
}
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    folder = fs::absolute(argv[1]).lexically_normal();
    if (folder.parent_path() != fs::current_path() || !folder.filename().string().starts_with("dvd-fst-")) return 2;
    fs::create_directories(folder / "sys");
    struct Cleanup { ~Cleanup() { std::error_code ec; fs::remove_all(folder,ec); } } cleanup;
    using Bytes = std::vector<uint8_t>;
    const auto put = [](Bytes& data, size_t at, uint32_t value) {
        for (unsigned k = 0; k < 4; ++k) data[at+k] = uint8_t(value >> (24-8*k));
    };
    const auto fixture = [&](std::string name, bool directory = false) {
        Bytes data(24 + name.size() + 1); data[0] = 1; put(data,8,2);
        data[12] = uint8_t(directory); put(data,20,directory ? 2 : 4);
        std::copy(name.begin(),name.end(),data.begin()+24); return data;
    };
    const auto check = [&](const Bytes& data, bool valid, const char* what) {
        rp::g_fst.clear(); rp::g_by_start.clear(); rp::g_current_dir = 0;
        { std::ofstream file(folder/"sys"/"fst.bin",std::ios::binary|std::ios::trunc);
          file.write(reinterpret_cast<const char*>(data.data()),std::streamsize(data.size())); }
        bool accepted = true;
        try { rp::load_fst(); } catch (const std::runtime_error&) { accepted = false; }
        if (accepted != valid) { std::fprintf(stderr,"FAIL %s\n",what); ++failures; }
    };
    auto data = fixture("file.dat"); check(data,true,"valid file");
    data = fixture("dir",true); check(data,true,"valid directory");
    data = fixture("file.dat"); data[0] = 0; check(data,false,"file root");
    data = fixture("file.dat"); data[12] = 2; check(data,false,"unknown entry type");
    data = fixture("file.dat"); put(data,12,0xffffff); check(data,false,"name offset outside table");
    data = fixture("file.dat"); data.pop_back(); check(data,false,"unterminated name");
    check(fixture(""),false,"empty name");
    for (const char* name : {"..",".","../secret","..\\secret","C:secret","/secret","bad\nname","tail.","tail ","NUL","COM1.txt"})
        check(fixture(name),false,name);
    data = fixture("dir",true); put(data,20,1); check(data,false,"directory ends at itself");
    data = fixture("dir",true); put(data,20,3); check(data,false,"directory ends outside root");
    data = fixture("dir",true); put(data,16,1); check(data,false,"directory names itself as parent");
    data = Bytes(3*12+4); data[0]=1; put(data,8,3); data[12]=1; put(data,20,2); data[24]=1; put(data,28,1); put(data,32,3);
    data[36]='a'; data[38]='b'; put(data,24,0x01000002); check(data,false,"directory names expired sibling as parent");
    // Root -> folder -> file, followed by a root sibling, exercises stack unwinding.
    data = Bytes(4*12+6); data[0]=1; put(data,8,4); data[12]=1; put(data,20,3);
    put(data,24,2); put(data,32,4); put(data,36,4); put(data,44,4);
    data[48]='a'; data[50]='b'; data[52]='c'; check(data,true,"valid nested table and sibling");
    data = Bytes(4*12+6); data[0]=1; put(data,8,4); data[12]=1; put(data,20,3); data[24]=1; put(data,28,1); put(data,32,4);
    put(data,36,4); data[48]='a'; data[50]='b'; data[52]='c'; check(data,false,"child directory escapes parent");

    // A read cancelled with DVDCancelAsync, its block then reading again before the interrupts
    // run: the first read's interrupt must not finish the second (nor call its callback with
    // success after the -3 of the cancel).
    data = fixture("file.dat"); check(data,true,"file for the reads");
    fs::create_directories(folder/"files");
    { std::ofstream file(folder/"files"/"file.dat",std::ios::binary); file.write("ABCD",4); }
    qilin::rt::Cpu cpu;
    constexpr uint32_t fi = 0x80000100u, buffer = 0x80000200u;
    qilin::rt::poke32(fi + 0x30, 0);  // the file's start, as DVDFastOpen leaves it
    const auto read_async = [&](uint32_t callback) {
        cpu.r[3] = fi, cpu.r[4] = buffer, cpu.r[5] = 4, cpu.r[6] = 0, cpu.r[7] = callback, cpu.r[8] = 2;
        rp::DVDReadAsyncPrio(cpu);
    };
    read_async(0x111);
    cpu.r[3] = fi, cpu.r[4] = 0; rp::DVDCancelAsync(cpu);
    read_async(0x222);
    for (size_t i = 0; i < rp::posted.size(); ++i) rp::posted[i](cpu);
    const std::vector<std::pair<uint32_t, int32_t>> want{{0x111, -3}, {0x222, 4}};
    if (rp::called != want) {
        std::fprintf(stderr, "FAIL a cancelled read's interrupt: callbacks");
        for (const auto& [fn, result] : rp::called) std::fprintf(stderr, " %X(%d)", fn, result);
        std::fprintf(stderr, "\n");
        ++failures;
    }
    // DVDCancelAsync of a block with nothing in flight: the SDK calls the callback before it
    // returns, interrupts off.
    rp::called.clear();
    rp::posted.clear();
    cpu.r[3] = fi, cpu.r[4] = 0x333; rp::DVDCancelAsync(cpu);
    if (rp::called != std::vector<std::pair<uint32_t, int32_t>>{{0x333, 0}} || rp::called_enabled || !rp::enabled || !rp::posted.empty()) {
        std::fprintf(stderr, "FAIL DVDCancelAsync of an ended read: its callback not called at once with interrupts off\n");
        ++failures;
    }
    // DVDCancelAsync of the read in flight: the block stays busy, and nobody hears anything, until
    // the interrupt (the drive stopping), which sets it canceled and tells the read -3, then the
    // cancel 0; meanwhile another cancel of it is refused, as the SDK's while Canceling is set.
    rp::called.clear();
    read_async(0x444);
    cpu.r[3] = fi, cpu.r[4] = 0x555; rp::DVDCancelAsync(cpu);
    const uint32_t first = cpu.r[3];
    cpu.r[3] = fi, cpu.r[4] = 0x666; rp::DVDCancelAsync(cpu);
    const uint32_t second = cpu.r[3];
    rp::DVDGetDriveStatus(cpu);
    const uint32_t drive_stopping = cpu.r[3];
    cpu.r[3] = fi; rp::DVDCancel(cpu);
    if (first != 1 || second != 0 || cpu.r[3] != 0xFFFFFFFFu || qilin::rt::peek32(fi + 0x0C) != 1 || !rp::called.empty() ||
        drive_stopping != 1) {
        std::fprintf(stderr, "FAIL DVDCancelAsync of the read in flight: TRUE, busy (block and drive) and nothing told until the interrupt, a second cancel refused\n");
        ++failures;
    }
    for (size_t i = 0; i < rp::posted.size(); ++i) rp::posted[i](cpu);
    rp::posted.clear();
    rp::DVDGetDriveStatus(cpu);
    if (rp::called != std::vector<std::pair<uint32_t, int32_t>>{{0x444, -3}, {0x555, 0}} || qilin::rt::peek32(fi + 0x0C) != 10 ||
        cpu.r[3] != 0) {
        std::fprintf(stderr, "FAIL the cancelled read's interrupt: not canceled, then -3 and 0\n");
        ++failures;
    }
    // DVDCancel of the read in flight: done when it returns, the read told -3, interrupts off.
    rp::called.clear();
    read_async(0x777);
    cpu.r[3] = fi; rp::DVDCancel(cpu);
    const bool told = rp::called == std::vector<std::pair<uint32_t, int32_t>>{{0x777, -3}} && !rp::called_enabled && rp::enabled;
    for (size_t i = 0; i < rp::posted.size(); ++i) rp::posted[i](cpu);
    rp::posted.clear();
    if (cpu.r[3] != 0 || !told || qilin::rt::peek32(fi + 0x0C) != 10 || rp::called.size() != 1) {
        std::fprintf(stderr, "FAIL DVDCancel of the read in flight: not canceled with -3 told before it returns\n");
        ++failures;
    }
    // DVDClose cancels the read in flight as DVDCancel does, and answers TRUE.
    rp::called.clear();
    read_async(0x888);
    cpu.r[3] = fi; rp::DVDClose(cpu);
    const bool closed = rp::called == std::vector<std::pair<uint32_t, int32_t>>{{0x888, -3}} && !rp::called_enabled;
    for (size_t i = 0; i < rp::posted.size(); ++i) rp::posted[i](cpu);
    rp::posted.clear();
    if (cpu.r[3] != 1 || !closed || qilin::rt::peek32(fi + 0x0C) != 10 || rp::called.size() != 1) {
        std::fprintf(stderr, "FAIL DVDClose of a file with a read in flight: the read not cancelled (-3) before it returns\n");
        ++failures;
    }

    // A read rounded up to the drive's 32 bytes past a file's end gets what follows it on the
    // disc: the gap after a.dat's five bytes (zeros), then b.dat, 4-byte aligned after it.
    data = Bytes(4*12 + 24); data[0] = 1; put(data,8,4);
    put(data,16,0x10); put(data,20,5);                  // a.dat at 0x40, 5 bytes
    put(data,24,6); put(data,28,0x12); put(data,32,8);  // b.dat at 0x48, 8 bytes
    put(data,36,12); put(data,40,0x12);   // an empty entry sharing b.dat's offset
    std::memcpy(data.data()+48, "a.dat\0b.dat\0empty.dat", 22);
    check(data,true,"two packed files and an empty alias");
    { std::ofstream file(folder/"files"/"a.dat",std::ios::binary); file.write("AAAAA",5); }
    { std::ofstream file(folder/"files"/"b.dat",std::ios::binary); file.write("BBBBBBBB",8); }
    qilin::rt::poke32(fi + 0x30, 0x10);
    std::memset(qilin::rt::guest_ptr(buffer), 0xEE, 32);
    cpu.r[3] = fi, cpu.r[4] = buffer, cpu.r[5] = 32, cpu.r[6] = 0, cpu.r[7] = 2;
    rp::DVDReadPrio(cpu);
    const std::string want_bytes = std::string("AAAAA") + std::string(3, '\0') + "BBBBBBBB" + std::string(16, '\0');
    if (cpu.r[3] != 32 || std::memcmp(qilin::rt::guest_ptr(buffer), want_bytes.data(), 32) != 0) {
        std::fprintf(stderr, "FAIL a read past a file's end: not the next file's bytes\n");
        ++failures;
    }
    fs::rename(folder / "files", folder / "root");
    check(data, true, "assets under root");
    if (rp::read_file(cpu, 0x12, buffer, 8, 0) != 8 ||
        std::memcmp(qilin::rt::guest_ptr(buffer), "BBBBBBBB", 8) != 0) {
        std::fprintf(stderr, "FAIL reading disc data under root/\n");
        ++failures;
    }
    fs::rename(folder / "root", folder / "files");
    check(data, true, "assets under files again");
    // The requested range is wholly in the padding after a.dat. Its bytes
    // come from b.dat even when the nominal file is not present.
    fs::remove(folder / "files" / "a.dat");
    bool tail_ok = false;
    try {
        tail_ok = rp::read_file(cpu, 0x10, buffer, 8, 8) == 8 &&
                  std::memcmp(qilin::rt::guest_ptr(buffer), "BBBBBBBB", 8) == 0;
    } catch (const std::runtime_error&) {}
    if (!tail_ok) {
        std::fprintf(stderr, "FAIL a padding-only read still needed the nominal file\n");
        ++failures;
    }
    { std::ofstream file(folder / "files" / "a.dat", std::ios::binary); file.write("AAAAA", 5); }

    cpu.r[3] = 1, cpu.r[4] = fi;
    rp::DVDFastOpen(cpu);
    if (cpu.r[3] != 1 || qilin::rt::peek32(fi + 0x20) != 0) {
        std::fprintf(stderr, "FAIL a newly opened file retained the last transfer count\n");
        ++failures;
    }
    qilin::rt::poke32(fi + 0x20, 32);
    cpu.r[3] = fi, cpu.r[4] = buffer, cpu.r[5] = 4, cpu.r[6] = 0, cpu.r[7] = 0, cpu.r[8] = 2;
    rp::DVDReadAsyncPrio(cpu);
    rp::DVDGetDriveStatus(cpu);
    if (cpu.r[3] != 1 || qilin::rt::peek32(fi + 0x20) != 0) {
        std::fprintf(stderr, "FAIL an async read awaiting its interrupt reported stale status or count\n");
        ++failures;
    }
    for (auto& work : rp::posted) work(cpu);
    rp::posted.clear();
    rp::DVDGetDriveStatus(cpu);
    if (cpu.r[3] != 0 || qilin::rt::peek32(fi + 0x20) != 4) {
        std::fprintf(stderr, "FAIL an async read's interrupt did not publish the final status and count\n");
        ++failures;
    }

    // A disconnected storage folder is different from a missing file on an available drive.
    {
        rp::g_open_files.close_all();
        std::error_code moved;
        fs::rename(folder / "files", folder / "detached", moved);
        if (moved) {
            std::fprintf(stderr, "FAIL could not detach fixture folder\n");
            ++failures;
        } else {
            bool waiting_seen = false;
            std::error_code restored;
            std::thread back([&] {
                for (int i = 0; i < 400 && !waiting_seen; ++i) {
                    waiting_seen = rp::disc_folder_away();
                    if (!waiting_seen) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                fs::rename(folder / "detached", folder / "files", restored);
            });
            bool read = false;
            try { read = rp::read_file(cpu, 0x12, buffer, 8, 0) == 8; } catch (const std::runtime_error&) {}
            catch (...) { back.join(); throw; }
            back.join();
            if (!read || !waiting_seen || restored || rp::disc_folder_away() ||
                std::memcmp(qilin::rt::guest_ptr(buffer), "BBBBBBBB", 8) != 0) {
                std::fprintf(stderr, "FAIL a disconnected disc folder did not resume correctly\n");
                ++failures;
            }
        }
    }
    // A file shorter than the disc says (an extraction cut short) stops at once, not after the
    // 6.3 s of tries meant for a drive that stopped answering.
    {
        { std::ofstream file(folder/"files"/"b.dat", std::ios::binary | std::ios::trunc); file.write("BBB", 3); }
        const auto start = std::chrono::steady_clock::now();
        bool failed = false;
        try { (void)rp::read_file(cpu, 0x12, buffer, 8, 0); } catch (const std::runtime_error&) { failed = true; }
        if (!failed || std::chrono::steady_clock::now() - start > std::chrono::seconds(2)) {
            std::fprintf(stderr, "FAIL a disc file cut short was not refused at once\n");
            ++failures;
        }
        { std::ofstream file(folder/"files"/"b.dat", std::ios::binary | std::ios::trunc); file.write("BBBBBBBB", 8); }
    }
    // A missing-file report can be temporarily unwritable. A later read
    // retries logging, and the first successful append marks it as reported.
    fs::remove(folder/"files"/"b.dat");
    const fs::path log = folder/"missing-files.log";
    fs::create_directory(log);
#if defined(_WIN32)
    if (_putenv_s("RP_DEV_MISSING_FILES", log.string().c_str()) != 0) return 2;
#else
    if (setenv("RP_DEV_MISSING_FILES", log.c_str(), 1) != 0) return 2;
#endif
    const auto missing_read = [&] { return rp::read_file(cpu, 0x12, buffer, 8, 0); };
    const bool blocked_read = missing_read() == 8;
    fs::remove(log);
    const bool retry_read = missing_read() == 8;
    const bool duplicate_read = missing_read() == 8;
    std::ifstream report(log);
    std::string line, extra;
    if (!blocked_read || !retry_read || !duplicate_read || !std::getline(report, line) || line != "b.dat" || std::getline(report, extra)) {
        std::fprintf(stderr, "FAIL missing-file report did not retry or was duplicated\n");
        ++failures;
    }
    const fs::path original_folder = folder;
#if defined(_WIN32)
    folder /= "invalid|folder";
#else
    folder /= std::string(5000, 'x');
#endif
    std::error_code status_error;
    (void)fs::status(folder/"files"/"b.dat", status_error);
    if (status_error) {
        bool failed = false;
        try { (void)missing_read(); } catch (const std::runtime_error&) { failed = true; }
        if (!failed) {
            std::fprintf(stderr, "FAIL a filesystem error was treated as a missing disc file\n");
            ++failures;
        }
    }
    folder = original_folder;
    // A name with a letter outside ASCII (Windows-1252 on the disc): read from the file an extractor
    // named in Unicode (Dolphin's "café€.dat"), not through the system's code page (Windows) or as
    // bytes that are no UTF-8 (elsewhere), where it "wasn't there".
    {
        Bytes accented = Bytes(2*12 + 10); accented[0] = 1; put(accented,8,2);
        put(accented,16,0x40); put(accented,20,4);
        std::memcpy(accented.data()+24, "caf\xE9\x80.dat", 10);
        check(accented,true,"a name outside ASCII");
        { std::ofstream file(folder/"files"/qilin::native_path("caf\xC3\xA9\xE2\x82\xAC.dat"),std::ios::binary); file.write("CAFE",4); }
        bool read_ok = false;
        try { read_ok = rp::read_file(cpu, 0x40, buffer, 4, 0) == 4 && std::memcmp(qilin::rt::guest_ptr(buffer), "CAFE", 4) == 0; }
        catch (const std::runtime_error&) {}
        if (!read_ok) {
            std::fprintf(stderr, "FAIL a disc file named outside ASCII isn't read from its Unicode name\n");
            ++failures;
        }
        fs::remove(folder/"files"/qilin::native_path("caf\xC3\xA9\xE2\x82\xAC.dat"));
    }
    // A read beside the game (the reader thread): nothing lands in memory, and the block stays busy,
    // until the game's thread hands the finished read to its interrupt; then the bytes, the count and
    // the callback. One cancelled meanwhile leaves memory as it was.
    {
        check(fixture("file.dat"), true, "file for the reads beside");
        { std::ofstream file(folder/"files"/"file.dat",std::ios::binary|std::ios::trunc); file.write("WXYZ",4); }
        rp::replay_mode = false;
        rp::posted.clear(), rp::called.clear();
        qilin::rt::poke32(fi + 0x30, 0);
        std::memset(qilin::rt::guest_ptr(buffer), 0xEE, 8);
        cpu.r[3] = fi, cpu.r[4] = buffer, cpu.r[5] = 4, cpu.r[6] = 0, cpu.r[7] = 0x555, cpu.r[8] = 2;
        rp::DVDReadAsyncPrio(cpu);
        const bool untouched = *qilin::rt::guest_ptr(buffer) == 0xEE && qilin::rt::peek32(fi + 0x0C) == 1;
        for (int wait = 0; wait < 2000 && rp::posted.empty(); ++wait) {
            if (rp::timer_poll) rp::timer_poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        for (auto& work : rp::posted) work(cpu);
        rp::posted.clear();
        if (!untouched || rp::called != std::vector<std::pair<uint32_t, int32_t>>{{0x555, 4}} ||
            std::memcmp(qilin::rt::guest_ptr(buffer), "WXYZ", 4) != 0 || qilin::rt::peek32(fi + 0x20) != 4) {
            std::fprintf(stderr, "FAIL a read beside the game: written early, or not completed by its interrupt\n");
            ++failures;
        }
        rp::called.clear();
        std::memset(qilin::rt::guest_ptr(buffer), 0xEE, 8);
        cpu.r[3] = fi, cpu.r[4] = buffer, cpu.r[5] = 4, cpu.r[6] = 0, cpu.r[7] = 0x666, cpu.r[8] = 2;
        rp::DVDReadAsyncPrio(cpu);
        cpu.r[3] = fi, cpu.r[4] = 0; rp::DVDCancelAsync(cpu);
        for (int wait = 0; wait < 2000 && rp::g_in_flight.load() > 0; ++wait) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (rp::timer_poll) rp::timer_poll();
        for (size_t i = 0; i < rp::posted.size(); ++i) rp::posted[i](cpu);
        rp::posted.clear();
        if (*qilin::rt::guest_ptr(buffer) != 0xEE || rp::called != std::vector<std::pair<uint32_t, int32_t>>{{0x666, -3}}) {
            std::fprintf(stderr, "FAIL a cancelled read beside the game still wrote memory or completed\n");
            ++failures;
        }
        // The reader's queue, in the console drive's order: the read under way first (a large load,
        // 2: never overtaken), then the waiting ones by priority (a stream's block, 1, before a read
        // of 3 asked for earlier), then in the order asked; reads of one priority finish in the order
        // asked. The reader keeps a file it reads from open: the same file read again isn't opened again.
        {
            Bytes two = Bytes(3*12 + 18); two[0] = 1; put(two,8,3);
            constexpr uint32_t kBig = 16u << 20;
            put(two,16,0x100); put(two,20,kBig);                                   // big.dat at 0x400
            put(two,24,8); put(two,28,(0x400 + kBig) / 4); put(two,32,16);        // small.dat after it
            std::memcpy(two.data()+36, "big.dat\0small.dat", 18);
            check(two, true, "a large and a small file");
            { std::ofstream file(folder/"files"/"big.dat",std::ios::binary); const std::string chunk(1u << 20, 'G'); for (int k = 0; k < 16; ++k) file.write(chunk.data(), std::streamsize(chunk.size())); }
            { std::ofstream file(folder/"files"/"small.dat",std::ios::binary); file.write("SSSSSSSSSSSSSSSS",16); }
            constexpr uint32_t big_fi = 0x80000300u, small_fi = 0x80000340u;
            qilin::rt::poke32(big_fi + 0x30, 0x100), qilin::rt::poke32(small_fi + 0x30, (0x400 + kBig) / 4);
            const auto queue = [&](uint32_t block, uint32_t length, uint32_t prio) {
                cpu.r[3] = block, cpu.r[4] = buffer, cpu.r[5] = length, cpu.r[6] = 0, cpu.r[7] = 0, cpu.r[8] = prio;
                rp::DVDReadAsyncPrio(cpu);
            };
            const auto finished = [&] {  // the blocks in the order the reader finished them
                for (int wait = 0; wait < 5000 && rp::g_in_flight.load() > 0; ++wait) std::this_thread::sleep_for(std::chrono::milliseconds(1));
                std::vector<uint32_t> order;
                const std::lock_guard l(rp::g_jobs_lock);
                for (const auto& j : rp::g_jobs_read) order.push_back(j->block);
                rp::g_jobs_read.clear();
                rp::g_any_read.store(false);
                rp::g_pending_reads.clear();
                return order;
            };
            const uint64_t opens_before = rp::g_open_files.opens();
            queue(big_fi, kBig, 2);
            // (Until the reader opens its file: under way. Spinning: a sleep's least is a millisecond or
            // more on some systems, as long as the 16 MB read from the page cache takes.)
            for (const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                 rp::g_open_files.opens() == opens_before && std::chrono::steady_clock::now() < give_up;)
                std::this_thread::yield();
            queue(big_fi, 16, 3), queue(small_fi, 16, 1);
            const auto ahead = finished();
            queue(big_fi, kBig, 2), queue(small_fi, 16, 2);
            const auto in_order = finished();
            const uint64_t opens = rp::g_open_files.opens() - opens_before;
            if (ahead != std::vector<uint32_t>{big_fi, small_fi, big_fi} || in_order != std::vector<uint32_t>{big_fi, small_fi} || opens != 2) {
                std::fprintf(stderr, "FAIL the reader's queue: the read under way overtaken, or waiting reads not by priority (%zu, %zu), one priority out of order, or files opened again (%llu opens)\n",
                             ahead.size(), in_order.size(), static_cast<unsigned long long>(opens));
                ++failures;
            }
            rp::g_open_files.close_all();  // (so the folder can go)
        }
        rp::replay_mode = true;
    }
    return failures ? 1 : 0;
}
