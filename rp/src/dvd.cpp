// The DVD library's replacements: the disc's file system from sys/fst.bin,
// file data from the extracted files/ folder.
//
// Guest structures (RVL SDK, dvd.h): a DVDCommandBlock is 0x30 bytes, with its
// state at +0x0C (0 done, 1 busy) and the bytes transferred at +0x20; a
// DVDFileInfo is a command block, then the file's start (in 4-byte units, as
// the Wii's FST stores it) at +0x30, its length at +0x34 and the callback for
// asynchronous reads at +0x38.
#include <cstdlib>
#include <set>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <system_error>
#include <thread>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif
#include <memory>

#include "boot.hpp"
#include "qilin/disc_assets.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "os.hpp"
#include "sdk.hpp"
#include "threads.hpp"
#include "qilin/rt/needed_thread.hpp"

namespace rp {
namespace rt = qilin::rt;
using rt::Cpu;

namespace {

struct Entry {
    bool dir;
    std::string name;
    uint32_t parent;  // dirs: the parent's index; files: the containing dir
    uint32_t start;   // files: offset on the disc / 4; dirs: unused
    uint32_t size;    // files: length; dirs: index after the last entry inside
    std::string path; // relative to files/, with '/'
    std::filesystem::path host;  // path as an extractor names it, under game_folder()/files
};

std::vector<Entry> g_fst;
std::filesystem::path g_fst_folder, g_files_folder;
// More than one host read may notice the drive's disappearance.
std::atomic<unsigned> disc_waiters{0};

bool files_folder_missing() {
    std::error_code error;
    return !g_files_folder.empty() && !std::filesystem::is_directory(g_files_folder, error);
}

bool wait_for_files_folder() {
    if (!files_folder_missing()) return true;
    if (disc_waiters.fetch_add(1) == 0)
        rt::log("DVD: waiting for %s to reconnect", qilin::utf8_path(g_files_folder).c_str());
    // Keep the existing read failure path if a disconnected drive never returns.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    bool available = false;
    do {
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
        available = !files_folder_missing();
    } while (!available && std::chrono::steady_clock::now() < deadline);
    if (disc_waiters.fetch_sub(1) == 1 && available) rt::log("DVD: the disc's folder is back");
    return available;
}

std::map<uint32_t, uint32_t> g_by_start;  // a file's start -> its entry
uint32_t g_current_dir = 0;
bool g_auto_invalidation = true;

uint32_t be32(const std::vector<uint8_t>& d, size_t at) {
    return uint32_t{d[at]} << 24 | uint32_t{d[at + 1]} << 16 | uint32_t{d[at + 2]} << 8 | d[at + 3];
}

// Disc names become host path components. Reject names interpreted as paths or devices.
bool fst_host_name(std::string_view name) {
    if (name.empty() || name == "." || name == ".." || name.back() == '.' || name.back() == ' ') return false;
    for (unsigned char c : name)
        if (c < 0x20 || c == 0x7f || std::string_view("/\\:*?\"<>|").find(char(c)) != std::string_view::npos) return false;
    std::string stem(name.substr(0, name.find('.')));
    for (char& c : stem) if (c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
    if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || stem == "CONIN$" || stem == "CONOUT$") return false;
    return !(stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '1' && stem[3] <= '9');
}

// An FST name as the file an extractor made: the disc's bytes are Windows-1252 (the American and
// European discs this runs), and Dolphin writes them as Unicode names. The name was given to the
// host as bytes: read in the ANSI code page on Windows (a Japanese or Russian system took "é" for
// something else), and as UTF-8 elsewhere, where 0xE9 alone is no character, so a file Dolphin
// named "café.bin" "wasn't there". ASCII names, as all of these games' are, are unchanged.
std::filesystem::path host_name(const std::string& name) {
    if (std::all_of(name.begin(), name.end(), [](char ch) { return static_cast<unsigned char>(ch) < 0x80; })) return name;
    // Windows-1252's 0x80 to 0x9F (the five it leaves out kept as their Latin-1 controls), Latin-1 above.
    static constexpr char16_t kHigh[32] = {u'\u20AC', 0x81, u'\u201A', u'\u0192', u'\u201E', u'\u2026', u'\u2020', u'\u2021',
                                           u'\u02C6', u'\u2030', u'\u0160', u'\u2039', u'\u0152', 0x8D, u'\u017D', 0x8F,
                                           0x90, u'\u2018', u'\u2019', u'\u201C', u'\u201D', u'\u2022', u'\u2013', u'\u2014',
                                           u'\u02DC', u'\u2122', u'\u0161', u'\u203A', u'\u0153', 0x9D, u'\u017E', u'\u0178'};
    std::u16string wide;
    for (const char ch : name) {
        const auto b = static_cast<unsigned char>(ch);
        wide += b >= 0x80 && b < 0xA0 ? kHigh[b - 0x80] : static_cast<char16_t>(b);
    }
    return std::filesystem::path(wide);
}

constexpr uintmax_t kMaxFstSize = (24ull + 64ull) << 20;  // Wii MEM1 and MEM2 combined.

void load_fst() {
    if (!g_fst.empty()) return;
    const auto path = game_folder() / "sys" / "fst.bin";
    std::error_code size_error;
    const uintmax_t size = std::filesystem::file_size(path, size_error);
    if (!size_error && size > kMaxFstSize)
        rt::fatal(nullptr, "the disc's file table %s is larger than Wii memory", qilin::utf8_path(path).c_str());
    std::vector<uint8_t> d;
    if (FILE* f = rt::open_file(path, "rb")) {
        uint8_t buf[65536];
        for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) {
            if (n > kMaxFstSize - d.size()) {
                std::fclose(f);
                rt::fatal(nullptr, "the disc's file table %s is larger than Wii memory", qilin::utf8_path(path).c_str());
            }
            d.insert(d.end(), buf, buf + n);
        }
        const bool complete = std::feof(f) != 0 && std::ferror(f) == 0;
        std::fclose(f);
        if (!complete) rt::fatal(nullptr, "cannot finish reading the disc's file table %s: extract the disc again", qilin::utf8_path(path).c_str());
    }
    if (d.size() < 12) rt::fatal(nullptr, "cannot read the disc's file table %s (missing, or cut short): extract the disc again", qilin::utf8_path(path).c_str());
    if (d[0] != 1 || be32(d, 4) != 0) rt::fatal(nullptr, "%s has an invalid root directory: the disc's copy is damaged, extract the disc again", qilin::utf8_path(path).c_str());
    const uint32_t count = be32(d, 8);
    const size_t strings = size_t{count} * 12;
    if (count == 0 || strings > d.size()) rt::fatal(nullptr, "%s is malformed: the disc's copy is damaged, extract the disc again", qilin::utf8_path(path).c_str());
    g_fst.resize(count);
    // Directories own the entries up to their end index; walk with a stack of them.
    std::vector<uint32_t> dirs{0};
    g_fst[0] = {true, "", 0, 0, count, "", {}};
    for (uint32_t i = 1; i < count; ++i) {
        while (dirs.size() > 1 && i >= g_fst[dirs.back()].size) dirs.pop_back();
        const size_t e = size_t{i} * 12;
        const uint32_t name_at = be32(d, e) & 0xFFFFFFu;
        if (d[e] > 1) rt::fatal(nullptr, "%s: entry %u has an unknown type", qilin::utf8_path(path).c_str(), i);
        if (name_at >= d.size() - strings) rt::fatal(nullptr, "%s: entry %u has a name outside the table", qilin::utf8_path(path).c_str(), i);
        const auto first = d.begin() + static_cast<std::ptrdiff_t>(strings + name_at);
        const auto end = std::find(first, d.end(), uint8_t{0});
        if (end == d.end() || end == first) rt::fatal(nullptr, "%s: entry %u has an empty or unterminated name", qilin::utf8_path(path).c_str(), i);
        std::string name(first, end);
        if (!fst_host_name(name)) rt::fatal(nullptr, "%s: entry %u has an unsafe host file name", qilin::utf8_path(path).c_str(), i);
        Entry& x = g_fst[i];
        x.dir = d[e] != 0;
        x.name = name;
        x.parent = dirs.back();
        x.start = be32(d, e + 4);
        x.size = be32(d, e + 8);
        x.path = g_fst[x.parent].path.empty() ? name : g_fst[x.parent].path + "/" + name;
        x.host = g_fst[x.parent].host / host_name(name);
        if (x.dir) {
            if (be32(d, e + 4) != x.parent || x.size <= i || x.size > g_fst[x.parent].size || dirs.size() >= 128)
                rt::fatal(nullptr, "%s: entry %u has an invalid directory hierarchy", qilin::utf8_path(path).c_str(), i);
            dirs.push_back(i);
        } else {
            // Empty entries and aliases can share an offset with a longer file.
            const auto [entry, added] = g_by_start.try_emplace(x.start, i);
            if (!added && g_fst[entry->second].size <= x.size) entry->second = i;
        }
    }
    g_fst_folder = game_folder();
    g_files_folder = qilin::disc_assets(g_fst_folder);
}

std::filesystem::path disc_file(const std::filesystem::path& child) {
    const auto& folder = game_folder();
    if (folder.native() == g_fst_folder.native()) return g_files_folder / child;
    return qilin::disc_assets(folder) / child;
}

bool same_name(const std::string& a, std::string_view b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return x == y ||
                      std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

// The SDK's lookup: from the current directory, or the root after a leading
// '/'; "." and ".." step in place and up; names compare without case.
int32_t path_to_entry(std::string_view path) {
    uint32_t dir = g_current_dir;
    if (!path.empty() && path[0] == '/') {
        dir = 0;
        path.remove_prefix(1);
    }
    while (!path.empty()) {
        const size_t slash = path.find('/');
        const std::string_view part = path.substr(0, slash);
        path = slash == std::string_view::npos ? std::string_view{} : path.substr(slash + 1);
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            dir = g_fst[dir].parent;
            continue;
        }
        bool found = false;
        for (uint32_t i = dir + 1; i < g_fst[dir].size;) {
            if (same_name(g_fst[i].name, part)) {
                if (!g_fst[i].dir && !path.empty()) return -1;  // a file used as a directory
                dir = i;
                found = true;
                break;
            }
            i = g_fst[i].dir ? g_fst[i].size : i + 1;
        }
        if (!found) return -1;
    }
    return static_cast<int32_t>(dir);
}

// A disc file opened for positional reads, the C runtime's FILE and its buffer left out: one open,
// then each read at its offset straight into the host's buffer (no seek, no 4 KB staging copy), and
// copied into guest memory from there (read_file_to_guest's reason: write-protected texture pages).
// On Windows it is opened shared for writing and deletion as well, so a launcher replacing or
// re-extracting the disc folder, or a backup or antivirus program, isn't refused while a read holds
// the file (_wfopen's default share mode doesn't allow deletion). Reads in place close it as the read
// ends; the reader thread keeps its last few open while it is busy (OpenFiles, below).
class DiscFile {
public:
    explicit DiscFile(const std::filesystem::path& path) {
        if (!rt::valid_file_path(path)) return;
#if defined(_WIN32)
        h_ = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (h_ == INVALID_HANDLE_VALUE) h_ = nullptr;
#else
        do fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
        while (fd_ < 0 && errno == EINTR);
#endif
    }
    ~DiscFile() {
#if defined(_WIN32)
        if (h_) CloseHandle(h_);
#else
        if (fd_ >= 0) ::close(fd_);
#endif
    }
    DiscFile(const DiscFile&) = delete;
    DiscFile& operator=(const DiscFile&) = delete;
    bool is_open() const {
#if defined(_WIN32)
        return h_ != nullptr;
#else
        return fd_ >= 0;
#endif
    }
    // `bytes` at `offset` into `out` (guest memory); how many were read (fewer: the file ends, or an error).
    size_t read_to_guest(uint64_t offset, uint8_t* out, size_t bytes) {
        constexpr size_t kChunk = size_t(1) << 20;
        thread_local std::unique_ptr<uint8_t[]> buffer;
        if (!buffer) buffer.reset(new uint8_t[kChunk]);
        size_t done = 0;
        while (done < bytes) {
            const size_t want = std::min(kChunk, bytes - done);
            size_t got = 0;
#if defined(_WIN32)
            OVERLAPPED at{};
            at.Offset = static_cast<DWORD>(offset + done), at.OffsetHigh = static_cast<DWORD>((offset + done) >> 32);
            DWORD n = 0;
            if (!ReadFile(h_, buffer.get(), static_cast<DWORD>(want), &n, &at) && GetLastError() != ERROR_HANDLE_EOF) return done;
            got = n;
#else
            ssize_t n;
            do n = ::pread(fd_, buffer.get(), want, static_cast<off_t>(offset + done));
            while (n < 0 && errno == EINTR);
            if (n < 0) return done;
            got = static_cast<size_t>(n);
#endif
            std::memcpy(out + done, buffer.get(), got);
            done += got;
            if (got < want) break;
        }
        return done;
    }

private:
#if defined(_WIN32)
    HANDLE h_ = nullptr;
#else
    int fd_ = -1;
#endif
};

// The reader thread's disc files, kept open between its reads. A stream (a track's BRSTM, read 16 KB
// at a time all through a scene) was opened and closed for every block: in a Resort run to Swordplay
// 643 of 672 reads opened again a file the read before had just closed, each open going through the
// file system's path lookup and the antivirus's open-time check again (16 KB stream reads took
// 100-660 ms on a busy drive, where a read from an open file takes well under one). Up to kMost files stay open, the least recently read closed first, and
// all of them once the drive has been idle for kIdle: so between scenes nothing is held, and the
// folder can be renamed or removed (they are opened shared for deletion as well). A read that
// fails drops its file, so the retry opens it afresh. Reads made in place on the game's thread
// (replay runs, threads that can't sleep) open their file each time, as before.
class OpenFiles {
public:
    static constexpr size_t kMost = 8;
    static constexpr auto kIdle = std::chrono::seconds(2);
    // The file at `path`, opened now (opened = true, in open_ns) or already open.
    std::shared_ptr<DiscFile> get(const std::filesystem::path& path, bool& opened, uint64_t& open_ns) {
        const std::lock_guard l(lock_);
        const auto now = std::chrono::steady_clock::now();
        for (Slot& s : open_)
            if (s.path == path) {
                s.used = now;
                opened = false;
                return s.file;
            }
        auto file = std::make_shared<DiscFile>(path);
        open_ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - now).count());
        opened = true;
        if (!file->is_open()) return file;  // (not kept: the next try opens it again)
        if (open_.size() >= kMost)
            open_.erase(std::min_element(open_.begin(), open_.end(), [](const Slot& a, const Slot& b) { return a.used < b.used; }));
        open_.push_back({path, file, now});
        ++opens_;
        return file;
    }
    void drop(const std::filesystem::path& path) {
        const std::lock_guard l(lock_);
        std::erase_if(open_, [&](const Slot& s) { return s.path == path; });
    }
    void close_idle() {
        const std::lock_guard l(lock_);
        const auto now = std::chrono::steady_clock::now();
        std::erase_if(open_, [&](const Slot& s) { return now - s.used >= kIdle; });
    }
    void close_all() {
        const std::lock_guard l(lock_);
        open_.clear();
    }
    size_t size() {
        const std::lock_guard l(lock_);
        return open_.size();
    }
    uint64_t opens() {
        const std::lock_guard l(lock_);
        return opens_;
    }

private:
    struct Slot {
        std::filesystem::path path;
        std::shared_ptr<DiscFile> file;
        std::chrono::steady_clock::time_point used;
    };
    std::mutex lock_;  // (the reader's; a test's or the exit's close_all from another thread)
    std::vector<Slot> open_;
    uint64_t opens_ = 0;
};
// Never destroyed, as the reader's queue below: the reader may still hold it as the process exits.
OpenFiles& g_open_files = *new OpenFiles;

// What a read through read_bytes spent: opening its file, reading it (ns), and whether it opened the file.
struct ReadTimes {
    uint64_t open_ns = 0, read_ns = 0;
    bool opened = false;
};

// Disc bytes [at, at + count) after a file's end, into out (guest memory): the next files' bytes
// where they lie (the disc packs files 4 bytes apart, so a read rounded up to the drive's 32 bytes
// reaches into the next one), zeros between them. A file that can't be read leaves its part zero.
// Files are read into guest memory through the host's buffer (rt::read_file_to_guest), never
// straight in: the texture cache may have write-protected the pages.
void read_following(uint64_t at, uint8_t* out, uint32_t count) {
    std::memset(out, 0, count);
    auto it = g_by_start.upper_bound(static_cast<uint32_t>(at >> 2));
    if (it != g_by_start.begin()) --it;
    for (; it != g_by_start.end() && (uint64_t{it->first} << 2) < at + count; ++it) {
        const Entry& f = g_fst[it->second];
        const uint64_t lo = std::max(at, uint64_t{f.start} << 2), hi = std::min(at + count, (uint64_t{f.start} << 2) + f.size);
        if (lo >= hi) continue;
        DiscFile h(disc_file(f.host));
        if (h.is_open() && h.read_to_guest(lo - (uint64_t{f.start} << 2), out + (lo - at), static_cast<size_t>(hi - lo)) != hi - lo)
            std::memset(out + (lo - at), 0, static_cast<size_t>(hi - lo));
    }
}

bool file_missing(const std::filesystem::path& path) {
    std::error_code ec;
    const auto status = std::filesystem::status(path, ec);
    if (status.type() != std::filesystem::file_type::not_found) return false;
    if (!ec) return true;
#if defined(_WIN32)
    // MSVC's library and libc++ (llvm-mingw's, zig's) report Windows' own codes, whose generic condition
    // also labels invalid file names as missing, so only the two "not found" codes are taken. MinGW GCC's
    // libstdc++ reports the C runtime's errno instead (an invalid name is EINVAL there): its value is compared.
    if (ec.category() == std::generic_category()) return ec.value() == ENOENT || ec.value() == ENOTDIR;
    return ec == std::error_code(ERROR_FILE_NOT_FOUND, std::system_category()) ||
           ec == std::error_code(ERROR_PATH_NOT_FOUND, std::system_category());
#else
    return ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory;
#endif
}

// The file whose FST start is `start`, for a read of `length` bytes at `offset` into `addr`, checked as
// the SDK checks it (on the game's thread, so a wrong read stops there with the game's registers).
const Entry& entry_for_read(Cpu& c, uint32_t start, uint32_t& addr, uint32_t length, uint32_t offset) {
    const auto it = g_by_start.find(start);
    if (it == g_by_start.end()) rt::fatal(&c, "DVD read from %09llX, which starts no file",
                                             static_cast<unsigned long long>(uint64_t{start} << 2));  // (past 4 GB on a Wii disc)
    const Entry& e = g_fst[it->second];
    // The SDK's own bound (DVDReadPrio's check: the end before the file's size plus 32), not the size
    // rounded up to 32: a read at a 4-byte offset near the end runs into the next 32 bytes on the
    // console, the drive returning what follows the file, where this stopped the game.
    if (uint64_t{offset} + length >= uint64_t{e.size} + 32)
        rt::fatal(&c, "DVD read past the end of %s (%u bytes at %u)", e.path.c_str(), length, offset);
    if (length == 0) return e;
    // Written through the cached view: the drive's DMA takes any view of the memory, but only the
    // cached ones are at rt::guest_ptr (an uncached buffer, valid on the console, faulted here).
    if (!guest_range_ok(addr, length))
        rt::fatal(&c, "DVD read of %s into %08X (%u bytes), outside the console's memory", e.path.c_str(), addr, length);
    addr = cached_view(addr);
    return e;
}

// What the drive returns for `length` bytes of `e` at `offset`, into `out` (guest memory, or a host
// buffer the game's thread copies in later): any thread. False with `failure` said when it can't be
// read; the caller stops the game with it, on the game's thread.
// `files`: the reader's open files (nullptr: the file is opened for this read and closed after);
// `times`: what it took, and the slow line is left to the caller (nullptr: said here).
bool read_bytes(const Entry& e, uint8_t* out, uint32_t length, uint32_t offset, std::string& failure, OpenFiles* files = nullptr,
                ReadTimes* times = nullptr) {
    if (length == 0) return true;
    const auto host = disc_file(e.host);
    const uint32_t data_size = offset < e.size ? std::min(length, e.size - offset) : 0;
    const auto read_tail = [&] {
        if (data_size < length) read_following((uint64_t{e.start} << 2) + offset + data_size, out + data_size, length - data_size);
    };
    if (data_size == 0) {
        read_tail();
        return true;
    }
    // Read only the bytes owned by this file. Sector padding comes from the
    // following disc ranges and must not depend on bytes outside this file.
    const auto read = [&](const char*& why) {
        const auto began = std::chrono::steady_clock::now();
        std::shared_ptr<DiscFile> kept;
        std::optional<DiscFile> own;
        DiscFile* f = nullptr;
        uint64_t open_ns = 0;
        bool opened = true;
        if (files) {
            kept = files->get(host, opened, open_ns);
            f = kept.get();
        } else {
            f = &own.emplace(host);
            open_ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count());
        }
        if (times) times->open_ns += open_ns, times->opened = times->opened || opened;
        if (!f->is_open()) {
            why = "it can't be opened";
            return false;
        }
        const bool complete = f->read_to_guest(offset, out, data_size) == data_size;
        if (times)
            times->read_ns += static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count()) - open_ns;
        why = "a short read";
        if (!complete) {
            if (files) files->drop(host);  // (the next try opens it afresh)
            return false;
        }
        read_tail();
        return true;
    };
    const char* why = "";
    const auto read_began = std::chrono::steady_clock::now();
    bool ok = read(why);
    bool waited_for_folder = false;
    const auto reconnect = [&] {
        if (ok || waited_for_folder || !files_folder_missing()) return true;
        waited_for_folder = true;
        if (!wait_for_files_folder()) return false;
        ok = read(why);
        return true;
    };
    if (!reconnect()) {
        failure = "the disc's folder did not reconnect: " + qilin::utf8_path(g_files_folder);
        return false;
    }
    // A slow read (a drive spinning up, a file scanned as it opens) is said, with what was read.
    if (const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - read_began).count(); ok && ms >= 100 && !times)
        rt::log("DVD: reading %u bytes of %s took %lld ms", data_size, e.path.c_str(), static_cast<long long>(ms));
    if (!ok && file_missing(host)) {
        // Development, with part of a disc: RP_DEV_MISSING_FILES=<list> reads a missing file
        // as zeros and adds its name to the list (once), to find what a scene needs.
        if (const char* list = std::getenv("RP_DEV_MISSING_FILES")) {
            static std::mutex said_lock;
            static std::set<std::string> said;
            const std::lock_guard l(said_lock);
            if (!said.contains(e.path))
                if (FILE* out_list = std::fopen(list, "a")) {
                    const bool written = std::fprintf(out_list, "%s\n", e.path.c_str()) >= 0;
                    const bool closed = std::fclose(out_list) == 0;
                    if (written && closed) said.insert(e.path);
                }
            std::memset(out, 0, length);
            return true;
        }
        failure = "the game reads " + qilin::utf8_path(host) + ", which isn't there: extract the whole disc (files/ next to sys/)";
        return false;
    }
    // A file shorter than the disc says (an extraction or a copy cut short) is said at once: waiting
    // for it, and calling it a drive that stopped answering, helped nobody.
    if (!ok) {
        std::error_code size_error;
        const uint64_t on_disk = std::filesystem::file_size(host, size_error);
        if (!size_error && on_disk < e.size) {
            failure = qilin::utf8_path(host) + " is " + std::to_string(on_disk) + " bytes, but the disc says " + std::to_string(e.size) +
                      ": the disc's extraction or copy was cut short. Extract the disc again";
            return false;
        }
    }
    // A read that fails from a file that is there is tried again for a few seconds: a folder on a
    // network or USB drive can stop answering for a moment (a drive spinning up, a network hiccup).
    // The game waits, as the console's drive retries a bad sector; only then does it stop, saying
    // why (as Mario Kart: Double Dash's drive does).
    for (unsigned attempt = 0; !ok && attempt < 6; ++attempt) {
        rt::log("DVD read of %u bytes at %u from %s failed (%s): trying again", length, offset, qilin::utf8_path(host).c_str(), why);
        std::this_thread::sleep_for(std::chrono::milliseconds(100u << attempt));  // 0.1 s, then twice as long: 6.3 s in all
        ok = read(why);
        if (!reconnect()) {
            failure = "the disc's folder did not reconnect: " + qilin::utf8_path(g_files_folder);
            return false;
        }
    }
    if (!ok) failure = "DVD read from " + qilin::utf8_path(host) + ": " + why + " (the folder was removed, or the drive it is on stopped answering)";
    return ok;
}

// Read from the file whose FST start is `start` into guest memory, on the game's thread: what the
// drive would return.
int32_t read_file(Cpu& c, uint32_t start, uint32_t addr, uint32_t length, uint32_t offset) {
    const Entry& e = entry_for_read(c, start, addr, length, offset);
    const HostWaitTimer waited(HostWait::disc);
    std::string failure;
    if (!read_bytes(e, rt::guest_ptr(addr), length, offset, failure)) rt::fatal(&c, "%s", failure.c_str());
    return static_cast<int32_t>(length);
}

// ---- reads beside the game, as the console's drive reads
// The host's file reads take time the console's drive takes beside the game (60 to 160 ms each
// for an archive or a sound bank as a scene starts, longer on a slow or network drive). Made on
// the game's thread, they held every guest thread up for that long, its sound thread with it: the
// audio fell behind and skipped at each scene's start. A read now goes to a host thread of its
// own, into a buffer there; the game's thread copies it in and completes the read at its next
// safe point after (a DVDReadAsync's callback, a DVDRead's thread woken), while the game's other
// threads run. One at a time, in order, as one drive reads them. (RP_REPLAY: on the game's thread,
// for runs the same every time.)
struct ReadJob {
    uint32_t block = 0;   // the DVDFileInfo
    uint64_t id = 0;      // g_pending_reads' id (async), or the sleeping thread's queue key (sync)
    uint32_t addr = 0, length = 0;
    bool sync = false;
    const Entry* entry = nullptr;
    uint32_t offset = 0;
    uint32_t prio = 2;    // the SDK's: 0 first, 3 last (DVDRead's and DVDReadAsync's 2)
    std::vector<uint8_t> bytes;
    std::string failure;  // not empty: it couldn't be read
    bool done = false;    // (sync: the game's thread has copied it in)
    // The reader's: when it was queued, and what it spent.
    std::chrono::steady_clock::time_point queued{};
    uint64_t busy_ns = 0;
    ReadTimes times;
};
// Never destroyed: the reader waits on the condition variable to the end, and glibc's
// pthread_cond_destroy blocks on one with a waiter if anything runs static destructors (a test's
// return from main).
std::mutex& g_jobs_lock = *new std::mutex;
std::condition_variable& g_jobs_cv = *new std::condition_variable;
std::deque<std::shared_ptr<ReadJob>>& g_jobs_waiting = *new std::deque<std::shared_ptr<ReadJob>>;  // for the reader
std::deque<std::shared_ptr<ReadJob>>& g_jobs_read = *new std::deque<std::shared_ptr<ReadJob>>;     // for the game's thread
std::atomic<bool> g_any_read{false};
std::atomic<int> g_in_flight{0};  // started and not yet handed to the game's thread
bool g_reader_started = false;

// The reader's queue, as the SDK's drive queue: by priority, then in the order asked (insert puts a
// job after every waiting one of its priority or higher). The job being read is out of it and is
// never overtaken: as on the console, a read of higher priority asked for meanwhile (a stream's
// next block) goes next, after it, so the game sees reads complete in the order the drive would.
void insert_job(std::shared_ptr<ReadJob> job) {
    auto at = std::find_if(g_jobs_waiting.begin(), g_jobs_waiting.end(), [&](const std::shared_ptr<ReadJob>& w) { return w->prio > job->prio; });
    g_jobs_waiting.insert(at, std::move(job));
}

void reader_thread() {
    for (;;) {
        std::shared_ptr<ReadJob> job;
        {
            std::unique_lock l(g_jobs_lock);
            // Idle: the files kept open are closed once it has been so for a while.
            while (g_jobs_waiting.empty()) {
                if (g_open_files.size() == 0) {
                    g_jobs_cv.wait(l, [] { return !g_jobs_waiting.empty(); });
                } else if (!g_jobs_cv.wait_for(l, OpenFiles::kIdle, [] { return !g_jobs_waiting.empty(); })) {
                    l.unlock();
                    g_open_files.close_idle();
                    l.lock();
                }
            }
            job = g_jobs_waiting.front();
            g_jobs_waiting.pop_front();
        }
        job->bytes.resize(job->length);
        const auto began = std::chrono::steady_clock::now();
        if (!read_bytes(*job->entry, job->bytes.data(), job->length, job->offset, job->failure, &g_open_files, &job->times) &&
            job->failure.empty())
            job->failure = "DVD read failed";
        job->busy_ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - began).count());
        // A slow read (a drive spinning up, a file scanned as it opens, a large read ahead of it in
        // the queue) is said, with where its time went; every read with RP_DVD_TRACE=1.
        static const bool trace = [] {
            const char* setting = std::getenv("RP_DVD_TRACE");
            return setting && *setting && *setting != '0';
        }();
        const auto total = std::chrono::steady_clock::now() - job->queued;
        if (const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(total).count(); (ms >= 100 || trace) && job->failure.empty()) {
            const auto ms_of = [](uint64_t ns) { return static_cast<double>(ns) / 1e6; };
            const double queued_ms = static_cast<double>(std::chrono::duration_cast<std::chrono::microseconds>(total).count()) / 1e3 - ms_of(job->busy_ns);
            rt::log("DVD: reading %u bytes of %s (priority %u) took %lld ms: %.1f waiting for other reads, %.1f opening the file%s, %.1f reading",
                    job->length, job->entry->path.c_str(), job->prio, static_cast<long long>(ms), queued_ms, ms_of(job->times.open_ns),
                    job->times.opened ? "" : " (kept open)", ms_of(job->times.read_ns));
        }
        {
            const std::lock_guard l(g_jobs_lock);
            g_jobs_read.push_back(job);
            g_any_read.store(true, std::memory_order_release);
            g_in_flight.fetch_sub(1, std::memory_order_relaxed);
        }
        wake_idle();
    }
}

bool reads_beside() { return !replay(); }

void complete_read(Cpu& c, ReadJob& job);
void start_read(std::shared_ptr<ReadJob> job) {
    const std::lock_guard l(g_jobs_lock);
    if (!g_reader_started) {
        g_reader_started = true;
        rt::needed_thread(reader_thread).detach();  // (runs until the process exits)
        add_timer_source(
            [] {  // the game's thread, at each safe point: hand finished reads to their interrupts
                if (!g_any_read.load(std::memory_order_acquire)) return;
                std::deque<std::shared_ptr<ReadJob>> read;
                {
                    const std::lock_guard l2(g_jobs_lock);
                    read.swap(g_jobs_read);
                    g_any_read.store(false, std::memory_order_relaxed);
                }
                for (auto& j : read) post_interrupt([j](Cpu& cc) { complete_read(cc, *j); });
            },
            [] {  // (a read under way: looked for each millisecond too, and never a deadlock while one is)
                if (g_any_read.load(std::memory_order_acquire)) return uint64_t{0};
                return g_in_flight.load(std::memory_order_relaxed) > 0 ? time_base() + kTimerHz / 1000 : UINT64_MAX;
            });
    }
    g_in_flight.fetch_add(1, std::memory_order_relaxed);
    job->queued = std::chrono::steady_clock::now();
    insert_job(std::move(job));
    g_jobs_cv.notify_one();
}

constexpr uint32_t kCanceled = 10;  // DVD_STATE_CANCELED

struct PendingRead {
    uint64_t id;
    uint32_t callback;
};
std::map<uint32_t, PendingRead> g_pending_reads;  // DVDFileInfo address -> completion still due
uint64_t g_next_read_id = 0;

void finish(Cpu& c, uint32_t block, int32_t result) {
    const rt::Mem memory{rt::guest_base(), c};
    rt::put32(memory, block + 0x20, result < 0 ? 0 : static_cast<uint32_t>(result));
    rt::put32(memory, block + 0x0C, result < 0 ? 0xFFFFFFFFu : 0);  // DVD_STATE_END, or FATAL_ERROR
}

// ---- the API
void DVDInit(Cpu&) { load_fst(); }

void DVDConvertPathToEntrynum(Cpu& c) {
    load_fst();
    c.r[3] = static_cast<uint32_t>(path_to_entry(guest_string(c.r[3], 1024).c_str()));
}

void DVDFastOpen(Cpu& c) {  // (entrynum, fileInfo) -> TRUE, or FALSE for a directory or a bad number
    load_fst();
    const uint32_t n = c.r[3], fi = c.r[4];
    if (n == 0 || n >= g_fst.size() || g_fst[n].dir) {
        c.r[3] = 0;
        return;
    }
    g_pending_reads.erase(fi);
    const rt::Mem memory{rt::guest_base(), c};
    rt::put32(memory, fi + 0x20, 0);
    rt::put32(memory, fi + 0x30, g_fst[n].start);
    rt::put32(memory, fi + 0x34, g_fst[n].size);
    rt::put32(memory, fi + 0x38, 0);
    rt::put32(memory, fi + 0x0C, 0);  // DVD_STATE_END
    c.r[3] = 1;
}

void DVDOpen(Cpu& c) {  // (path, fileInfo) -> TRUE, or FALSE if there's no such file
    load_fst();
    const int32_t n = path_to_entry(guest_string(c.r[3], 1024).c_str());
    c.r[3] = n < 0 ? 0 : static_cast<uint32_t>(n);
    DVDFastOpen(c);
}

// A read the reader has finished, on the game's thread (an interrupt's work): its bytes copied in
// (through the CPU's stores: write-protected texture pages see them) and the read completed, unless
// it was taken back meanwhile (DVDCancel, the block opened or read again).
void complete_read(Cpu& c, ReadJob& job) {
    if (!job.failure.empty()) rt::fatal(&c, "%s", job.failure.c_str());
    if (job.sync) {
        if (job.length) std::memcpy(rt::guest_ptr(job.addr), job.bytes.data(), job.length);
        job.done = true;
        wake_all(c, static_cast<uint32_t>(job.id));
        return;
    }
    const auto it = g_pending_reads.find(job.block);
    if (it == g_pending_reads.end() || it->second.id != job.id) return;
    const uint32_t completed = it->second.callback;
    g_pending_reads.erase(it);
    if (job.length) std::memcpy(rt::guest_ptr(job.addr), job.bytes.data(), job.length);
    finish(c, job.block, static_cast<int32_t>(job.length));
    if (completed) guest_callback(c, completed, job.length, job.block);
}

void DVDReadPrio(Cpu& c) {  // (fileInfo, addr, length, offset, prio) -> bytes read
    const uint32_t fi = c.r[3];
    g_pending_reads.erase(fi);
    if (!reads_beside() || c.r[5] == 0 || !can_wait()) {
        const int32_t n = read_file(c, rt::peek32(fi + 0x30), c.r[4], c.r[5], c.r[6]);
        finish(c, fi, n);
        c.r[3] = static_cast<uint32_t>(n);
        return;
    }
    // The SDK's DVDRead sleeps the thread until the drive's interrupt: so does this one, the game's
    // other threads running meanwhile, on a queue key of the runtime's own (below 0x80000000).
    static uint32_t next_key = 0;
    auto job = std::make_shared<ReadJob>();
    job->block = fi, job->addr = c.r[4], job->length = c.r[5], job->offset = c.r[6], job->sync = true, job->prio = std::min(c.r[7], 3u);
    job->entry = &entry_for_read(c, rt::peek32(fi + 0x30), job->addr, job->length, job->offset);
    job->id = 0x7D000000u | (next_key++ & 0x00FFFFFFu);
    const uint32_t addr = fi, length = job->length;
    rt::put32(rt::Mem{rt::guest_base(), c}, fi + 0x0C, 1);  // busy
    start_read(job);
    while (!job->done) wait_on(c, static_cast<uint32_t>(job->id));
    finish(c, addr, static_cast<int32_t>(length));
    c.r[3] = length;
}

void DVDReadAsyncPrio(Cpu& c) {  // (fileInfo, addr, length, offset, callback, prio) -> TRUE
    const uint32_t fi = c.r[3], callback = c.r[7];
    if (reads_beside() && c.r[5] != 0) {
        auto job = std::make_shared<ReadJob>();
        job->block = fi, job->addr = c.r[4], job->length = c.r[5], job->offset = c.r[6], job->prio = std::min(c.r[8], 3u);
        job->entry = &entry_for_read(c, rt::peek32(fi + 0x30), job->addr, job->length, job->offset);
        const rt::Mem memory{rt::guest_base(), c};
        rt::put32(memory, fi + 0x20, 0);
        rt::put32(memory, fi + 0x38, callback);
        rt::put32(memory, fi + 0x0C, 1);  // busy until the "interrupt" says it's done
        job->id = ++g_next_read_id;
        g_pending_reads[fi] = {job->id, callback};
        start_read(std::move(job));
        c.r[3] = 1;
        return;
    }
    const int32_t n = read_file(c, rt::peek32(fi + 0x30), c.r[4], c.r[5], c.r[6]);
    const rt::Mem memory{rt::guest_base(), c};
    rt::put32(memory, fi + 0x20, 0);
    rt::put32(memory, fi + 0x38, callback);
    rt::put32(memory, fi + 0x0C, 1);  // busy until the "interrupt" says it's done
    const uint64_t id = ++g_next_read_id;
    g_pending_reads[fi] = {id, callback};
    post_interrupt([fi, n, id](Cpu& cc) {
        // A canceled read's block may already hold another command.
        const auto it = g_pending_reads.find(fi);
        if (it == g_pending_reads.end() || it->second.id != id) return;
        const uint32_t completed = it->second.callback;
        g_pending_reads.erase(it);
        finish(cc, fi, n);
        if (completed) guest_callback(cc, completed, static_cast<uint32_t>(n), fi);
    });
    c.r[3] = 1;
}

// The block DVDCancelAsync is stopping: the SDK's Canceling flag (one at a time).
uint32_t g_canceling = 0;

void call_interrupts_off(Cpu& c, uint32_t callback, uint32_t result, uint32_t block) {
    const bool enabled = interrupts_enabled();
    set_interrupts_enabled(false);
    guest_callback(c, callback, result, block);
    set_interrupts_enabled(enabled);
}

// (block, callback) -> TRUE. A read still waiting for its interrupt is taken back: it stays
// busy until that interrupt, which (as the SDK's, once the drive has stopped) sets the block
// canceled, tells the read's callback DVD_RESULT_CANCELED (-3), then the cancel's 0; a second
// cancel of it meanwhile is refused (FALSE), as the SDK's is while Canceling is set (its busy
// case; 800ED9A0 in Beat the Beat's copy). For a block with nothing in flight the callback hears (0, block) at
// once, interrupts off, as the SDK's DVDCancelAsync calls it for an ended, failed or canceled
// block (8013DDC0).
bool cancel_async(Cpu& c, uint32_t block, uint32_t callback) {
    if (rt::peek32(block + 0x0C) == 1 && block == g_canceling) return false;
    if (rt::peek32(block + 0x0C) == 1) {
        g_canceling = block;
        const auto read = g_pending_reads.extract(block);
        const uint32_t read_callback = read ? read.mapped().callback : 0;
        post_interrupt([read_callback, callback, block](Cpu& cc) {
            if (g_canceling == block) g_canceling = 0;
            if (!g_pending_reads.contains(block)) rt::poke32(block + 0x0C, kCanceled);  // (unless it reads again)
            if (read_callback) guest_callback(cc, read_callback, 0xFFFFFFFDu, block);
            if (callback) guest_callback(cc, callback, 0, block);
        });
    } else if (callback) {
        call_interrupts_off(c, callback, 0, block);
    }
    return true;
}
void DVDCancelAsync(Cpu& c) { c.r[3] = cancel_async(c, c.r[3], c.r[4]) ? 1 : 0; }
// (block) -> 0, or -1 while DVDCancelAsync is stopping it (the SDK's DVDCancel answers so when its
// DVDCancelAsync refuses). The SDK's sleeps until the drive has stopped, the read's callback
// having heard -3 by then: here the read is taken back and told at once, interrupts off.
void DVDCancel(Cpu& c) {
    const uint32_t block = c.r[3];
    if (rt::peek32(block + 0x0C) == 1 && block == g_canceling) {
        c.r[3] = 0xFFFFFFFFu;
        return;
    }
    if (rt::peek32(block + 0x0C) == 1) {
        rt::poke32(block + 0x0C, kCanceled);
        const auto read = g_pending_reads.extract(block);
        if (read && read.mapped().callback) call_interrupts_off(c, read.mapped().callback, 0xFFFFFFFDu, block);
    }
    c.r[3] = 0;
}
// (fileInfo) -> TRUE, as the SDK's (Wii Play 8009AC60): DVDCancel of its block (8009F800), whatever
// that answers, so a read still waiting for its interrupt is cancelled and told -3 before it returns.
void DVDClose(Cpu& c) {
    DVDCancel(c);
    c.r[3] = 1;
}

// DVDCheckDiskAsync(block, callback) -> 1: the disc is always in, so the
// check ends at once with result 1, the callback (result, block) at the next
// interrupt as a finished command's is.
void DVDCheckDiskAsync(Cpu& c) {
    const uint32_t block = c.r[3], callback = c.r[4];
    g_pending_reads.erase(block);
    rt::poke32(block + 0x0C, 0);  // DVD_STATE_END
    if (callback) post_interrupt([callback, block](Cpu& cc) { guest_callback(cc, callback, 1, block); });
    c.r[3] = 1;
}

void DVDGetCommandBlockStatus(Cpu& c) {
    deliver_interrupts(c);  // a polling loop: let a pending completion arrive
    const uint32_t s = rt::peek32(c.r[3] + 0x0C);
    c.r[3] = s == 3 ? 1 : s;  // DVD_STATE_COVER_CLOSED reads as busy
}

// The SDK's answers with the executing command's state, which only its interrupt handler moves on:
// busy (1) while a read waits for its interrupt, or a DVDCancelAsync for the one that stops it
// (the canceled read's block stays busy until then too), else idle (0). As on the console, a loop
// polling it with interrupts off waits for good.
void DVDGetDriveStatus(Cpu& c) {
    deliver_interrupts(c);
    c.r[3] = g_pending_reads.empty() && !g_canceling && g_in_flight.load(std::memory_order_relaxed) == 0 ? 0u : 1u;
}

void DVDSetAutoInvalidation(Cpu& c) {
    const bool was = g_auto_invalidation;
    g_auto_invalidation = c.r[3] != 0;
    c.r[3] = was;
}

const Hle kReplacements[] = {
    {"DVDInit", DVDInit},
    {"DVDConvertPathToEntrynum", DVDConvertPathToEntrynum},
    {"DVDFastOpen", DVDFastOpen},
    {"DVDOpen", DVDOpen},
    {"DVDClose", DVDClose},
    {"DVDReadPrio", DVDReadPrio},
    {"DVDReadAsyncPrio", DVDReadAsyncPrio},
    {"DVDCancel", DVDCancel},
    {"DVDCancelAsync", DVDCancelAsync},
    {"DVDCheckDiskAsync", DVDCheckDiskAsync},
    {"DVDGetCommandBlockStatus", DVDGetCommandBlockStatus},
    {"DVDGetDriveStatus", DVDGetDriveStatus},
    {"DVDSetAutoInvalidation", DVDSetAutoInvalidation},
};

}  // namespace

bool disc_folder_away() { return disc_waiters.load(std::memory_order_relaxed) != 0; }

std::span<const rt::Provided> dvd_replacements() {
    static const auto list = resolve(kReplacements);
    return list;
}

}  // namespace rp
