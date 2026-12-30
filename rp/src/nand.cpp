// The NAND library's replacements (revolution/nand): the Wii's flash file
// system, as a folder tree under this port's user folder (host/paths.hpp),
// <user folder>/nand/... with the guest's paths below it (the user folder is
// the game's own data folder). The game's own data lives in its home
// directory, /title/00010000/<the disc ID's first four letters, in hex>/data
// (Wii Sports: /title/00010000/52535045/data); the Miis the games share on a
// console, in /shared2/menu/FaceLib (mii_db.hpp).
//
// One home for every region's disc of a game: the title folders of its
// American, European, Japanese and Korean discs (RSPE, RSPP, RSPJ, RSPK) are
// one folder on the host, the supported build's (52535045 for Wii Sports), so
// a save carries over from one region's disc to another's. The game is still
// told its own home (NANDGetHomeDir); only where the files are kept is shared.
//
// Guest structures (RVL SDK, nand.h): a NANDFileInfo holds the file
// descriptor at +0 (here, an index into the open files); a NANDCommandBlock
// holds the user's data at +0 and, for an asynchronous call, its callback at
// +4. Callbacks are cb(result, block), run as an interrupt.
//
// The "safe" open and close work as on the Wii: writes go to a copy in
// /tmp, and the close swaps it in with one rename (after flushing it to the
// disk), so a crash or power cut mid-save leaves the old save whole. Copies
// left by such a stop are deleted at the next start.
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>

#include "boot.hpp"
#include "save_history.hpp"
#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "qilin/rt/writes_under_way.hpp"
#include "os.hpp"
#include "mii_db.hpp"
#include "qilin/host/held_save.hpp"
#include "qilin/host/paths.hpp"
#include "sdk.hpp"
#include "threads.hpp"
#include "qilin/rt/needed_thread.hpp"
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#endif

namespace rp {
namespace rt = qilin::rt;
using rt::Cpu;
namespace fs = std::filesystem;

namespace {

// NAND_RESULT_* (nand.h).
constexpr int32_t kOk = 0, kAccess = -1, kExists = -6, kInvalid = -8, kMaxBlocks = -9, kMaxFd = -10, kNoExists = -12;
// A failed write or create as the console says it: a full disk is its flash's MAXBLOCKS (the game's "not
// enough room" path), anything else ACCESS. (Every failure was ACCESS: no room read as refused.)
int32_t failure(int error) {
#if defined(EDQUOT)
    if (error == EDQUOT) return kMaxBlocks;
#endif
    return error == ENOSPC ? kMaxBlocks : kAccess;
}
int32_t failure(const std::error_code& ec) {
#if defined(EDQUOT)
    if (ec == std::error_code(EDQUOT, std::generic_category())) return kMaxBlocks;
#endif
    return ec == std::errc::no_space_on_device ? kMaxBlocks : kAccess;
}
// The game's home directory.
std::string home_dir() {
    char dir[40];
    const char* id = game().id;
    std::snprintf(dir, sizeof dir, "/title/00010000/%02x%02x%02x%02x/data", unsigned(id[0]), unsigned(id[1]), unsigned(id[2]),
                  unsigned(id[3]));
    return dir;
}

fs::path g_root;
// The current directory: written by NANDChangeDir's work (the NAND thread, below), read there and by
// NANDGetCurrentDir on the game's.
std::mutex g_current_lock;
std::string g_current;
std::string current_dir() {
    const std::lock_guard l(g_current_lock);
    return g_current;
}
std::vector<bool> g_write_failed, g_dirty;
std::vector<FILE*> g_files;  // by descriptor
std::array<uint32_t, 15> g_owners{};  // by descriptor: the guest NANDFileInfo it was opened with (0: free)
std::vector<fs::path> g_paths;
std::vector<uint32_t> g_modes;  // by descriptor: NANDOpen's access, 1 read, 2 write, 3 both
std::vector<fs::path> g_safe_targets;  // by descriptor: for a safe open's copy, the file it replaces on close
std::vector<bool> g_leaked;  // by descriptor: left open when its NANDFileInfo was opened again (leak_descriptor)
std::vector<bool> g_warned;  // by descriptor: its failed write was said already (save_failed), so its close isn't again
constexpr const char* kSafeSuffix = ".safe";

// A save that couldn't be written: in the log, and kept for the window to say on screen
// (take_save_warning) with what to do about it, as few players read the log.
std::mutex g_warning_lock;
std::string g_warning;
std::atomic<bool> g_warning_pending{false};  // written under g_warning_lock
void save_failed(const fs::path& file, const std::string& why) {
    rt::log("saves: %s couldn't be written (%s)", qilin::utf8_path(file).c_str(), why.c_str());
    const std::lock_guard lock(g_warning_lock);
    // (In lines: the notice isn't wrapped.)
    g_warning = "A save couldn't be written: " + qilin::utf8_path(file.filename()) + " (" + why + ").\n"
                "Free some disk space, or check that the data folder can be written (not read-only,\n"
                "nor held by a sync or backup program): " + qilin::utf8_path(qilin::host::user_folder()) + "\n"
                "The copies kept from before each save are on the settings menu's Game page.";
    g_warning_pending.store(true, std::memory_order_release);
}
// What the last failed write's errno says (a full disk, a folder made read-only).
std::string errno_text(int error) { return error ? std::strerror(error) : "the system gave no reason"; }

// A guest path, read no further than the console's NAND_MAX_PATH (64 with its end): one with no end
// there (or a bad pointer) comes back too long, which odd_path refuses as invalid, as the console does.
std::string guest_path(uint32_t a) {
    std::string s;
    for (uint32_t i = 0; i < 65; ++i) {
        if (!guest_range_ok(a + i, 1)) return std::string(65, 'x');
        const char ch = static_cast<char>(*rt::guest_ptr(cached_view(a + i)));
        if (!ch) return s;
        s += ch;
    }
    return s;
}

// A guest path, absolute or relative to the current directory, normalised:
// "." and ".." resolved, at most up to the root. Empty if it's malformed.
std::string absolute(std::string_view path) {
    const bool relative = path.empty() || path.front() != '/';
    const std::string current = relative ? current_dir() : std::string();
    std::string out;
    out.reserve(path.size() + (relative ? current.size() + 1 : 0));
    auto push = [&](std::string_view source) {
        while (!source.empty()) {
            const size_t end = source.find('/');
            const std::string_view part = source.substr(0, end);
            if (part == "..") {
                if (!out.empty()) out.resize(out.rfind('/'));
            } else if (!part.empty() && part != ".") {
                out.push_back('/');
                out.append(part);
            }
            if (end == std::string_view::npos) break;
            source.remove_prefix(end + 1);
        }
    };
    if (relative) push(current);
    push(path);
    if (out.empty()) out.push_back('/');
    return out;
}
// An absolute guest path with any region's title folder of this game made the supported build's
// (above): /title/00010000/52535050/... (RSPP) is /title/00010000/52535045/... (RSPE).
std::string one_home(std::string path) {
    static constexpr std::string_view kTitles = "/title/00010000/";
    if (path.size() < kTitles.size() + 8 || path.compare(0, kTitles.size(), kTitles) != 0) return path;
    const char* home = nullptr;  // the game's supported build's ID: the first description of its family
    for (const Game* g : all_games())
        if (g->family == game().family) {
            home = g->id;
            break;
        }
    if (!home) return path;
    char want[9];
    std::snprintf(want, sizeof want, "%02x%02x%02x", unsigned(home[0]), unsigned(home[1]), unsigned(home[2]));
    const std::string_view title = std::string_view(path).substr(kTitles.size(), 8);
    if (title.substr(0, 6) != want || (path.size() > kTitles.size() + 8 && path[kTitles.size() + 8] != '/')) return path;
    for (const char region : {'E', 'P', 'J', 'K'}) {
        char hex[3];
        std::snprintf(hex, sizeof hex, "%02x", unsigned(region));
        if (title.substr(6) == hex) {
            std::snprintf(hex, sizeof hex, "%02x", unsigned(home[3]));
            path.replace(kTitles.size() + 6, 2, hex);
            break;
        }
    }
    return path;
}
// (With Windows' own separators: a \\?\C:\... folder takes no '/'.)
fs::path host_path(const std::string& guest) { return (g_root / one_home(absolute(guest)).substr(1)).make_preferred(); }
// A path with a character a host reads as a separator or a drive ('\\', ':'): `..\..\x` or `C:x`
// would leave the flash's folder on Windows. The console's own names have neither; the callers
// answer as for any malformed path (as Rhythm Heaven Fever's NAND does).
// So is a name Windows reads as something else: a device (CON, NUL, COM1, "aux.dat" too) or one
// ending in a dot or a space, which Windows drops ("save." would be "save"). The console's own
// names are none of these.
bool odd_path(const std::string& guest) {
    if (guest.find_first_of("\\:") != std::string::npos) return true;
    // IOS's own limits: a path of at most 63 characters (NAND_MAX_PATH with its end), and characters a
    // host's file can take (Windows refuses * ? " < > | and controls: such a save failed as ACCESS,
    // with a "couldn't be written" notice, where the console's answer is INVALID).
    // The limit is on the whole path IOS is given: a relative one, short itself, past it once the
    // current directory is put before it (the home directory alone is 29 characters) was taken here
    // and made a file the console would have refused.
    if (guest.size() > 63 || absolute(guest).size() > 63) return true;
    if (std::any_of(guest.begin(), guest.end(), [](char ch) { return static_cast<unsigned char>(ch) < 0x20 || std::string_view("*?\"<>|").find(ch) != std::string_view::npos; }))
        return true;
    for (size_t at = 0; at <= guest.size();) {
        const size_t end = std::min(guest.find('/', at), guest.size());
        const std::string_view part = std::string_view(guest).substr(at, end - at);
        at = end + 1;
        if (part.empty() || part == "." || part == "..") continue;
        if (part.back() == '.' || part.back() == ' ') return true;
        // Device stems have exactly three or four characters.
        const auto prefix = part.substr(0, 5);
        const auto raw_stem = prefix.substr(0, prefix.find('.'));
        if (raw_stem.size() != 3 && raw_stem.size() != 4) continue;
        std::string stem(raw_stem);
        for (char& ch : stem) ch = ch >= 'a' && ch <= 'z' ? char(ch - 'a' + 'A') : ch;
        if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL") return true;
        if (stem.size() == 4 && (stem.starts_with("COM") || stem.starts_with("LPT")) && stem[3] >= '1' && stem[3] <= '9') return true;
    }
    return false;
}
// The flash's scratch folder (/tmp): its files are no saves, so they have no history (as a
// delete already skipped them; a write made 'Wii data' entries the menu offered to restore).
bool in_tmp(const fs::path& file) {
    const fs::path relative = file.lexically_relative(g_root);
    return !relative.empty() && *relative.begin() == "tmp";
}
// A safe write's copy of `target`, through descriptor fd.
fs::path safe_copy(const fs::path& target, size_t fd) {
    fs::path name = target.filename();
    name += "." + std::to_string(fd) + kSafeSuffix;
    return g_root / "tmp" / name;
}

// The longest name the console's file system takes (ISFS: 12 characters; the SDK's NAND says
// INVALID for a longer one, and Dolphin refuses it too). A host takes longer, so a game could make
// a file here a console couldn't, and its save would not copy back to one.
constexpr size_t kNameMax = 12;
// What is at a path: OK (a file or a folder), NOEXISTS only where there is nothing, and ACCESS where
// the system can't say. (A file that couldn't be looked at was one that isn't there, and the game
// made a new save over it.)
int32_t look(const fs::path& p) {
    std::error_code ec;
    const fs::file_type type = fs::status(p, ec).type();
    return type == fs::file_type::not_found ? kNoExists : type == fs::file_type::none ? kAccess : kOk;
}
// A save the game couldn't read, as another program holds it, isn't written, replaced, moved or
// deleted before the game has read it (qilin/host/held_save.hpp, as the other ports have it).
bool refuses(const fs::path& p) {
    if (!qilin::saves::unread_saves().refuses(p)) return false;
    rt::log("saves: %s isn't changed: the game couldn't read it, and hasn't since", qilin::utf8_path(p).c_str());
    return true;
}

// A save file opened for the game. On Windows shared for deletion and renaming too (CRT fopen shares
// only reading and writing): as on the console, a file the game holds open, say a save it reads,
// can then still be replaced by a safe close or a move, or deleted (swap_in). Elsewhere fopen.
FILE* open_save(const fs::path& p, const char* mode) {
#if defined(_WIN32)
    const bool write = std::strchr(mode, '+') != nullptr;
    if (!qilin::rt::valid_file_path(p) || std::strchr(mode, 'w') || std::strchr(mode, 'a')) return rt::open_file(p, mode);
    const HANDLE h = CreateFileW(p.c_str(), GENERIC_READ | (write ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        errno = error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? ENOENT : EACCES;
        return nullptr;
    }
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(h), (write ? _O_RDWR : _O_RDONLY) | _O_BINARY);
    if (fd < 0) {
        CloseHandle(h);
        return nullptr;
    }
    FILE* f = _fdopen(fd, mode);
    if (!f) _close(fd);
    return f;
#else
    return rt::open_file(p, mode);
#endif
}
// `from` renamed over `to`, on the disk before it returns (rt::rename_file). On Windows first with
// POSIX semantics, which replace a file that is still open (open_save shares it for that), as the
// console's rename does; MoveFileEx refused that with ACCESS_DENIED, after a second of retries, and
// the save failed. A volume that doesn't take it (FAT) gets rt::rename_file.
void swap_in(const fs::path& from, const fs::path& to, std::error_code& ec) {
#if defined(_WIN32)
    ec.clear();
    if (qilin::rt::valid_file_path(from) && qilin::rt::valid_file_path(to)) {
        const fs::path target = fs::absolute(to, ec);
        if (!ec) {
            const HANDLE h = CreateFileW(from.c_str(), DELETE | GENERIC_WRITE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                         nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            if (h != INVALID_HANDLE_VALUE) {
                const std::wstring& name = target.native();
                std::vector<unsigned char> buffer(sizeof(FILE_RENAME_INFO) + name.size() * sizeof(wchar_t));
                auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
                // FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS |
                // FILE_RENAME_FLAG_IGNORE_READONLY_ATTRIBUTE: a save made read-only (a copy from a CD, a
                // restore) is replaced as on the console; it failed every save. (Windows before 10 1809
                // refuses the flag, and the rename below is tried.)
                info->Flags = 0x1 | 0x2 | 0x40;
                info->RootDirectory = nullptr;
                info->FileNameLength = static_cast<DWORD>(name.size() * sizeof(wchar_t));
                std::memcpy(info->FileName, name.data(), name.size() * sizeof(wchar_t));
                // The Windows ABI value is available even when MinGW's target SDK hides its name.
                constexpr auto rename_info_ex = static_cast<FILE_INFO_BY_HANDLE_CLASS>(22);
                const bool renamed = SetFileInformationByHandle(h, rename_info_ex, info, static_cast<DWORD>(buffer.size())) != 0;
                if (renamed) (void)FlushFileBuffers(h);  // (the rename on the disk, as MOVEFILE_WRITE_THROUGH)
                CloseHandle(h);
                if (renamed) return;
            }
        }
        ec.clear();
    }
#endif
    rt::rename_file(from, to, ec);
}

void init_root() {
    if (!g_root.empty()) return;
    g_root = qilin::long_folder(qilin::host::user_folder()) / "nand";
    {
        const std::lock_guard l(g_current_lock);
        g_current = home_dir();
    }
    std::error_code ec;
    fs::create_directories((g_root / one_home(home_dir()).substr(1)).make_preferred(), ec);
    if (!ec) fs::create_directories(g_root / "tmp", ec);  // (not over the first's error: it clears ec when it succeeds)
    if (ec) rt::fatal(nullptr, "can't create the save folder %s: %s", qilin::utf8_path(g_root).c_str(), ec.message().c_str());
    // A safe write cut short last time: its copy goes, the save it would have replaced stays.
    // (Stepped with an error code: a range-for's step throws, and the start ended on an uncaught
    // exception when the folder couldn't be read on (a network drive, an entry removed meanwhile).)
    // The console empties /tmp at every start (IOS does; Dolphin too): a file the game left there
    // when it was closed part way through would otherwise make its next NANDCreate there EXISTS.
    std::vector<fs::path> leftovers;
    for (fs::directory_iterator it(g_root / "tmp", ec), end; !ec && it != end; it.increment(ec)) leftovers.push_back(it->path());
    for (const fs::path& leftover : leftovers) {
        if (leftover.extension() == kSafeSuffix)
            rt::log("saves: a save was cut short last time (%s): the one before it is kept", qilin::utf8_path(leftover.filename()).c_str());
        std::error_code removed;
        fs::remove_all(leftover, removed);
    }
    // A whole-file write's own copy left by a crash or a power cut part way through it (the runtime's
    // .qilin.tmp.write.<process>.<n>, beside the save it was to replace: the save itself is whole):
    // removed, as nothing else ever does (one game at a time has this folder: its lock).
    std::vector<fs::path> partial;
    for (fs::recursive_directory_iterator it(g_root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
        if (it->path().filename().native().starts_with(fs::path(".qilin.tmp.write.").native())) partial.push_back(it->path());
    ec.clear();
    for (const fs::path& leftover : partial) {
        std::error_code removed;
        if (fs::remove(leftover, removed)) rt::log("saves: removed %s, a write cut short last time", qilin::utf8_path(leftover.lexically_relative(g_root)).c_str());
    }
    rt::log("saves: %s", qilin::utf8_path(g_root).c_str());
    mii::prepare(g_root, qilin::host::user_folder(), mii::shared_folder(), [](const std::string& line) { rt::log("%s", line.c_str()); });
}

void reply(Cpu& c, int32_t result) { c.r[3] = static_cast<uint32_t>(result); }

// The descriptor a NANDFileInfo holds, read on the game's thread as the call is made (as the SDK
// reads it to pass to IOS); none for an info outside its memory.
uint32_t fd_of(uint32_t info) { return guest_range_ok(info, 4) ? rt::peek32(cached_view(info)) : UINT32_MAX; }
FILE* file_at(uint32_t fd) { return fd < g_files.size() ? g_files[fd] : nullptr; }

// When the game last changed one of its files (its own clock, which stands still while it is parked: a menu open over
// a save half made doesn't make it done; 0: never), for save_under_way. (Not under a replay, whose clock each reading moves.)
std::atomic<uint64_t> g_changed_at{0};
void note_change() {
    if (!replay()) g_changed_at.store(std::max<uint64_t>(time_base(), 1), std::memory_order_relaxed);
}

// ---- the operations, each giving a NAND result
int32_t do_create(const std::string& path) {
    note_change();
    if (odd_path(path)) return kInvalid;
    std::string guest = absolute(path);
    if (guest.size() - guest.rfind('/') - 1 > kNameMax) return kInvalid;
    const fs::path p = (g_root / one_home(std::move(guest)).substr(1)).make_preferred();
    std::error_code ec;
    if (const int32_t there = look(p); there != kNoExists) return there == kOk ? kExists : there;
    if (!fs::is_directory(p.parent_path(), ec)) return kNoExists;
    FILE* f = rt::open_file(p, "wbx");
    if (!f) {
        if (errno == EEXIST) return kExists;
        const int error = errno;
        save_failed(p, "creating it failed: " + errno_text(error));
        return failure(error);
    }
    return std::fclose(f) == 0 ? kOk : failure(errno);
}
int32_t do_create_dir(const std::string& path) {
    note_change();
    if (odd_path(path)) return kInvalid;
    const std::string guest = absolute(path);
    if (guest.size() - guest.rfind('/') - 1 > kNameMax) return kInvalid;  // (12 characters, as a file's: IOS's limit for both)
    const fs::path p = host_path(path);
    std::error_code ec;
    if (const int32_t there = look(p); there != kNoExists) return there == kOk ? kExists : there;
    if (!fs::is_directory(p.parent_path(), ec)) return kNoExists;
    if (fs::create_directory(p, ec) && !ec) return kOk;
    save_failed(p, "creating its folder failed: " + ec.message());
    return failure(ec);
}
// A host file or folder removed, each file in it kept in the save history first, as a write's old
// file is (and a delete on the GameCube ports' memory cards): a game that deletes its save before
// making it again would leave no copy of the one before. Not /tmp's files (a safe write's own
// copies). A file that can't be kept isn't removed.
int32_t remove_kept(const fs::path& p) {
    std::error_code ec;
    std::vector<fs::path> files;
    if (fs::is_regular_file(p, ec)) files.push_back(p);
    else
        for (fs::recursive_directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec))
            if (it->is_regular_file(ec)) files.push_back(it->path());
    if (ec) return kAccess;
    for (const fs::path& file : files) {
        if (in_tmp(file)) continue;
        std::string error;
        if (!backup_save(g_root, file, error)) {
            rt::log("saves: %s: %s isn't deleted", error.c_str(), qilin::utf8_path(p).c_str());
            return kAccess;
        }
    }
    fs::remove_all(p, ec);
    return ec ? kAccess : kOk;
}
int32_t do_delete(const std::string& path) {
    note_change();
    if (odd_path(path) || absolute(path) == "/") return kInvalid;
    const fs::path p = host_path(path);
    if (const int32_t there = look(p); there != kOk) return there;
    if (refuses(p)) return kAccess;
    return remove_kept(p);
}
// A NANDFileInfo opened again while it is still open. The SDK's NANDOpen (and its private, async
// and safe opens) never looks at what the info held: on success it writes the new descriptor over
// the old one, which IOS keeps open, out of the game's reach, holding its place among the 15 until
// the console restarts (NANDClose closes only the descriptor the info holds now). So here the old
// descriptor's slot stays taken for good, but its host file is closed: on Windows a file left open
// would make a later safe close's rename onto that save fail, which IOS's rename doesn't. What a
// plain open wrote stays written; a safe open's copy is dropped, never swapped in, as its close
// never comes. Said in the log, as it's the game's leak.
void leak_descriptor(size_t fd, uint32_t info) {
    const bool safe = !g_safe_targets[fd].empty();
    rt::log("saves: NANDFileInfo %08X opened again without a close: its descriptor %u on %s is left open, as the Wii "
            "leaves it%s", info, static_cast<unsigned>(fd), qilin::utf8_path(g_paths[fd]).c_str(),
            safe ? " (its safe write is never swapped in)" : "");
    FILE* f = g_files[fd];
    const bool dirty = g_dirty[fd] && !safe && !g_write_failed[fd];
    bool ok = !dirty || rt::sync_file(f);
    ok = std::fclose(f) == 0 && ok;
    std::error_code ec;
    if (safe) fs::remove(safe_copy(g_safe_targets[fd], fd), ec);
    else if (!ok) rt::log("saves: %s: what the open left behind wrote may not be on the disk", qilin::utf8_path(g_paths[fd]).c_str());
    if (ok && dirty && qilin::normal_path(g_paths[fd]) == qilin::normal_path(mii::database_file(g_root)))
        mii::game_wrote([](const std::string& line) { rt::log("%s", line.c_str()); });
    g_safe_targets[fd].clear();
    g_files[fd] = nullptr;
    g_owners[fd] = 0;
    g_leaked[fd] = true;
}
// mode: 1 read, 2 write, 3 both. `safe` (and writing): through a copy, swapped in on close.
// The descriptor goes to `opened`, for the game's thread to write into the info.
int32_t do_open(const std::string& path, uint32_t info, uint32_t mode, bool safe, uint32_t& opened) {
    if (mode > 1) note_change();
    if (!guest_range_ok(info, 4) || mode < 1 || mode > 3 || odd_path(path)) return kInvalid;
    const fs::path p = host_path(path);
    std::error_code ec;
    if (const int32_t there = look(p); there != kOk) return there;
    if (!fs::is_regular_file(p, ec)) return kInvalid;
    if (mode == 2 && refuses(p)) return kAccess;
    size_t fd = 0;
    while (fd < g_files.size() && (g_files[fd] || g_leaked[fd])) ++fd;
    if (fd >= g_owners.size()) return kMaxFd;  // the Wii's limit on open files
    if (fd == g_files.size()) { g_files.push_back(nullptr); g_safe_targets.emplace_back(); g_paths.emplace_back(); g_modes.push_back(0); g_write_failed.push_back(false); g_dirty.push_back(false); g_leaked.push_back(false); g_warned.push_back(false); }
    g_write_failed[fd] = g_dirty[fd] = g_warned[fd] = false;
    safe = safe && mode != 1;
    fs::path open_path = p;
    // Another program (a virus scanner, a cloud folder) can hold the save: waited for, two seconds at
    // most, and then ACCESS, said on screen: told so at once, a game takes its save for damaged.
    bool held = false;
    const auto held_too_long = [&] {
        rt::log("saves: %s can't be opened: another program holds it", qilin::utf8_path(p).c_str());
        if (mode & 1) qilin::saves::unread_saves().add(p);
        else qilin::saves::unread_saves().not_written(p);
        return kAccess;
    };
    if (safe) {
        open_path = safe_copy(p, fd);
        const bool copied = qilin::saves::open_waiting(p, false, &held, [&] {
            fs::copy_file(p, open_path, fs::copy_options::overwrite_existing, ec);
            return !ec || ec == std::errc::no_space_on_device;  // (a full disk: no second try)
        });
        if (!copied && held) {
            fs::remove(open_path, ec);
            return held_too_long();
        }
        if (ec) {
            const std::error_code why = ec;
            fs::remove(open_path, ec);  // (a copy cut short isn't left for the next start to report)
            save_failed(p, "its copy for writing couldn't be made: " + why.message());
            return failure(why);
        }
        // The copy takes a read-only save's attribute along (one copied from a disc or an archive), and
        // then couldn't be opened to write: the copy is the game's to write, whatever the save was.
        fs::permissions(open_path, fs::perms::owner_write, fs::perm_options::add, ec);
    }
    FILE* f = nullptr;
    int open_error = 0;
    (void)qilin::saves::open_waiting(open_path, mode != 1, &held, [&] {
        errno = 0;
        f = open_save(open_path, mode == 1 ? "rb" : "r+b");
        open_error = errno;
        return f != nullptr;
    });
    if (!f && held) {
        if (safe) fs::remove(open_path, ec);
        return held_too_long();
    }
    if (!f) {
        // (A save the game can't open to write is said on screen, as a write that fails is.)
        if (mode != 1) save_failed(p, "opening it for writing failed: " + errno_text(open_error));
        // The safe copy made for it goes too: left in tmp, the next start took it for a save cut short.
        if (safe) fs::remove(open_path, ec);
        return kAccess;
    }
    // (Only an open that succeeds writes the info: one that fails leaves its open descriptor usable.)
    if (const auto before = std::find(g_owners.begin(), g_owners.end(), info); before != g_owners.end())
        leak_descriptor(static_cast<size_t>(before - g_owners.begin()), info);
    g_files[fd] = f;
    g_owners[fd] = info;
    g_paths[fd] = p;
    g_modes[fd] = mode;
    g_safe_targets[fd] = safe ? p : fs::path{};
    opened = static_cast<uint32_t>(fd);
    return kOk;
}
// (The game's thread then marks the info closed: unless INVALID, the descriptor was open.)
int32_t do_close(uint32_t fd) {
    FILE* f = file_at(fd);
    if (!f) return kInvalid;
    const fs::path target = std::move(g_safe_targets[fd]);
    g_safe_targets[fd].clear();
    g_files[fd] = nullptr;
    g_owners[fd] = 0;
    if (target.empty()) {
        // Written in place: on the disk before the game is told it's closed, as the console's
        // flash is (and as a safe write, the Mii database and the settings are), so a power cut
        // just after a save doesn't take it.
        errno = 0;
        bool ok = !g_write_failed[fd] && (!g_dirty[fd] || rt::sync_file(f));
        ok = std::fclose(f) == 0 && ok;
        const int error = errno;
        // (A failed write was said as it failed; one that only the flush or close finds is said here.)
        if (!ok && !g_warned[fd]) save_failed(g_paths[fd], "flushing it to the disk failed: " + errno_text(error));
        // The Mii database written (its hidden part): shared with the other games (mii_db.hpp).
        if (ok && g_dirty[fd] && qilin::normal_path(g_paths[fd]) == qilin::normal_path(mii::database_file(g_root)))
            mii::game_wrote([](const std::string& line) { rt::log("%s", line.c_str()); });
        return ok ? kOk : failure(error);
    }
    // A safe write: on the disk first, then one rename makes it the save.
    const fs::path copy = safe_copy(target, fd);
    errno = 0;
    bool synced = rt::sync_file(f) && !g_write_failed[fd];
    synced = std::fclose(f) == 0 && synced;
    const int error = errno;
    std::error_code ec;
    // Nothing written: the save is as it was, whether or not its unused copy can go now (a scanner
    // holding it): told a failure, the game reported a save error for a close with nothing to save.
    // One left behind is taken away at the next start (init_root).
    if (!g_dirty[fd] && synced) {
        fs::remove(copy, ec);
        if (ec) rt::log("saves: the unused copy %s couldn't be removed (%s): it goes at the next start", qilin::utf8_path(copy).c_str(),
                        ec.message().c_str());
        return kOk;
    }
    if (synced && !in_tmp(target)) {
        std::string why;
        if (!backup_save(g_root, target, why)) { rt::log("saves: %s", why.c_str()); synced = false; }
    }
    if (synced) swap_in(copy, target, ec);
    if (!synced || ec) {
        if (!g_warned[fd])
            save_failed(target, (synced ? "replacing it failed: " + ec.message() : std::string("writing, flushing or backing it up failed")) +
                                    "; the one before it is kept");
        const int32_t result = ec ? failure(ec) : failure(error);
        fs::remove(copy, ec);
        return result;
    }
    if (qilin::normal_path(target) == qilin::normal_path(mii::database_file(g_root)))
        mii::game_wrote([](const std::string& line) { rt::log("%s", line.c_str()); });
    return kOk;
}
// A read of a file opened only for writing, or a write of one opened only for reading, is refused
// with ACCESS and changes nothing (IOS's file system checks the descriptor's mode first; the
// SDK's NAND maps its EACCES, -102, to NAND_RESULT_ACCESS): the file isn't touched, no history
// copy is made, and its close is still OK.
// Into `out`, which the game's thread copies into guest memory (through its own stores: a texture
// page the cache watches sees them; rt::read_file_to_guest's reason).
int32_t do_read(uint32_t fd, uint32_t len, std::vector<uint8_t>& out) {
    FILE* f = file_at(fd);
    if (!f) return kInvalid;
    if (!(g_modes[fd] & 1)) return kAccess;
    if (!len) return 0;
    std::clearerr(f);  // (one failed read, a network drive's say, failed every later read on this descriptor)
    // A megabyte at a time, so a length past the file's end (the game asks for a whole buffer) costs
    // only what the file holds.
    constexpr size_t kChunk = size_t(1) << 20;
    size_t n = 0;
    while (n < len) {
        const size_t want = std::min<size_t>(kChunk, len - n);
        out.resize(n + want);
        const size_t got = std::fread(out.data() + n, 1, want, f);
        n += got;
        if (got < want) break;
    }
    out.resize(n);
    if (std::ferror(f)) return kAccess;
    qilin::saves::unread_saves().read(g_paths[fd]);  // (the game's again to write: refuses)
    return static_cast<int32_t>(n);
}
// `data`: the guest's bytes, copied as the call was made.
int32_t do_write(uint32_t fd, const std::vector<uint8_t>& data) {
    note_change();
    const auto len = static_cast<uint32_t>(data.size());
    FILE* f = file_at(fd);
    if (!f) return kInvalid;
    if (!(g_modes[fd] & 2)) return kAccess;
    if (!len) return 0;
    if (!g_dirty[fd] && refuses(g_paths[fd])) return kAccess;  // (opened to read and write, and not read)
    if (!g_dirty[fd] && g_safe_targets[fd].empty() && !in_tmp(g_paths[fd])) {
        std::string error;
        if (!backup_save(g_root, g_paths[fd], error)) {
            // (Refused, as the save would be written over without its copy: said as a failed write.)
            if (!g_warned[fd]) save_failed(g_paths[fd], "a copy of it couldn't be kept before writing over it: " + error);
            g_warned[fd] = true;
            return kAccess;
        }
    }
    // A write that fails is said once per open (save_failed), with what the system says of it.
    const auto failed = [&](const char* what, int error) {
        g_write_failed[fd] = true;
        if (!g_warned[fd]) save_failed(g_paths[fd], what + errno_text(error));
        g_warned[fd] = true;
        return failure(error);
    };
    // A write after a read needs the stream positioned between them (C's rule for a FILE opened for
    // both: without it the write may land elsewhere or fail); a write is flushed below, so a read
    // after one needs nothing more.
    errno = 0;
    if (!rt::seek_file(f, 0, SEEK_CUR)) {
        return failed("positioning it failed: ", errno);
    }
    errno = 0;
    const size_t n = std::fwrite(data.data(), 1, len, f);
    const bool flushed = std::fflush(f) == 0;
    const int error = errno;
    g_dirty[fd] = true;
    if (!flushed || n != len) return failed("writing it failed: ", error);
    return static_cast<int32_t>(n);
}
int32_t do_seek(uint32_t fd, int32_t offset, uint32_t whence) {  // 0 start, 1 current, 2 end
    FILE* f = file_at(fd);
    if (!f) return kInvalid;
    if (whence > 2) return kInvalid;
    // The console's file system takes no position outside the file: one past its end, which a host
    // file allows, is refused (INVALID) and the position stays, as IOS's ISFS_Seek does (Dolphin's
    // HostFileSystem::SeekFile: "differs from POSIX"). Before, the seek succeeded and a read there
    // got nothing, or a write made a file with a gap the console never would.
    const int64_t here = rt::tell_file(f);
    if (here < 0 || !rt::seek_file(f, 0, SEEK_END)) return kInvalid;
    const int64_t size = rt::tell_file(f);
    const int64_t base = whence == 0 ? 0 : whence == 1 ? here : size;
    if (size < 0 || base > int64_t{std::numeric_limits<int32_t>::max()} - offset || base + offset < 0 || base + offset > size) {
        (void)rt::seek_file(f, here, SEEK_SET);
        return kInvalid;
    }
    const int64_t at = base + offset;
    if (rt::seek_file(f, at, SEEK_SET)) return static_cast<int32_t>(at);
    (void)rt::seek_file(f, here, SEEK_SET);
    return kInvalid;
}
int32_t do_length(uint32_t fd, uint32_t& out) {
    FILE* f = file_at(fd);
    if (!f) return kInvalid;
    const int64_t at = rt::tell_file(f);
    if (at < 0 || !rt::seek_file(f, 0, SEEK_END)) return kAccess;
    const int64_t size = rt::tell_file(f);
    if (!rt::seek_file(f, at, SEEK_SET) || size < 0 || uint64_t(size) > std::numeric_limits<uint32_t>::max()) return kAccess;
    out = static_cast<uint32_t>(size);
    return kOk;
}
int32_t do_move(const std::string& path, const std::string& dir) {
    note_change();
    if (odd_path(path) || odd_path(dir)) return kInvalid;
    {
        // (The new path, the folder and the name, is what IOS's rename takes, and is held to its 63 too.)
        const std::string source = absolute(path), folder = absolute(dir);
        if ((folder == "/" ? 0 : folder.size()) + source.size() - source.rfind('/') > 63) return kInvalid;
    }
    const fs::path from = host_path(path), destination = host_path(dir);
    const fs::path to = destination / from.filename();
    std::error_code ec;
    if (const int32_t there = look(from); there != kOk) return there;
    if (const int32_t there = look(destination); there == kAccess) return there;
    if (!fs::is_directory(destination, ec)) return kNoExists;
    if (refuses(from)) return kAccess;
    // Onto a name that is taken: the console's rename replaces what is there when it's of the same
    // kind, a file over a file, a folder over a folder (IOS's FS; Dolphin's HostFileSystem::Rename,
    // "if there is already something of the same type at the new path, delete it"), and refuses a
    // file over a folder or the other way (INVALID). It said EXISTS, so a save the game made in /tmp
    // and moved home over the one before never arrived. What is replaced goes to the save history.
    const int32_t taken = look(to);
    if (taken == kAccess) return taken;
    if (taken == kOk) {
        if (refuses(to)) return kAccess;
        if (fs::equivalent(from, to, ec)) return kOk;
        const bool file = fs::is_regular_file(from, ec);
        if (file != fs::is_regular_file(to, ec) || (!file && fs::is_directory(from, ec) != fs::is_directory(to, ec))) return kInvalid;
        if (file) {
            std::string error;
            if (!in_tmp(to) && !backup_save(g_root, to, error)) {
                rt::log("saves: %s: %s isn't replaced", error.c_str(), qilin::utf8_path(to).c_str());
                return kAccess;
            }
        } else if (const int32_t removed = remove_kept(to); removed != kOk) {
            return removed;
        }
    }
    // The new name is on the disk before the game hears "moved" (write-through on Windows, the folder
    // synced elsewhere: swap_in, as the safe close's), so a power cut just after a save made in /tmp
    // and moved home can't leave it in /tmp, where the game doesn't look for it.
    swap_in(from, to, ec);
    if (ec) return kAccess;
    // The Mii database put in place by a move (made in /tmp, moved home): shared as a written one is,
    // else the next start's shared copy went over it.
    if (qilin::normal_path(to) == qilin::normal_path(mii::database_file(g_root)))
        mii::game_wrote([](const std::string& line) { rt::log("%s", line.c_str()); });
    return kOk;
}
int32_t do_change_dir(const std::string& path) {
    if (odd_path(path)) return kInvalid;
    const std::string a = absolute(path);
    std::error_code ec;
    if (!fs::is_directory((g_root / one_home(a).substr(1)).make_preferred(), ec)) return kNoExists;
    const std::lock_guard l(g_current_lock);
    g_current = a;
    return kOk;
}

int32_t do_get_type(const std::string& path, uint32_t& type) {  // 1 file, 2 directory
    if (odd_path(path)) return kInvalid;
    const fs::path p = host_path(path);
    std::error_code ec;
    if (const int32_t there = look(p); there != kOk) return there;
    type = fs::is_directory(p, ec) ? 2 : 1;
    return kOk;
}
// NANDStatus: owner ID (u32), group ID (u16), attribute (u8), permission (u8). Everything here is
// the game's own: read and write for everyone, the group the disc's maker's.
int32_t do_get_status(const std::string& path) {
    if (odd_path(path)) return kInvalid;
    return look(host_path(path));
}
void put_status(uint32_t status) {
    const char* id = game().id;
    rt::poke32(status, 0x1000);
    rt::poke16(status + 4, static_cast<uint16_t>((uint8_t(id[4]) << 8) | uint8_t(id[5])));
    rt::poke8(status + 6, 0);
    rt::poke8(status + 7, 0x3F);
}

// ---- the file work beside the game
// The host's work for a save takes time the console's flash spends beside the game: a safe close
// flushes the copy to the disk, keeps the save before it in the history and renames it in (150 to
// 190 ms on a busy drive), a safe open copies the save, a write flushes. Made on the game's thread,
// it held every guest thread up for that long, the sound's with it, and the sound skipped ahead
// (Resort, from the Mii select into Swordplay: two skips of 152 and 183 ms). Each call's host work
// now goes to a thread of its own, one call at a time in the order the game made them, as IOS takes
// its requests. What a call gives back into guest memory (a read's bytes, a descriptor, a length) is
// written on the game's thread at its next safe point after the work; then an asynchronous call's
// callback runs as an interrupt, or a synchronous call's thread, asleep on it meanwhile (wait_on)
// while the game's other threads run, wakes with its result. So a close is on the disk before the
// game hears it is closed, and before any later call's work begins, and the program's end
// (before_exit) waits for what is still queued. A thread that can't sleep (an interrupt's work,
// interrupts or the scheduler off) waits for the queue, then does its call in place, as before; so
// does every call under RP_REPLAY (runs the same every time) or RP_NAND_IN_PLACE=1.
struct NandJob {
    std::function<int32_t(NandJob&)> work;        // the host's part: the NAND thread's (or in place)
    std::function<void(Cpu&, const NandJob&)> give;  // what goes into guest memory: the game's thread
    std::vector<uint8_t> bytes;  // a read's
    uint32_t value = 0;          // a descriptor opened, a length, a type
    int32_t result = 0;
    uint32_t cb = 0, block = 0;  // an asynchronous call's
    uint32_t key = 0;            // a synchronous one's: the queue its thread sleeps on
    bool sync = false, done = false;
};
using JobPtr = std::shared_ptr<NandJob>;
// The queue, never destroyed: the NAND thread sleeps on its condition variable until the process
// ends, and destroying one a thread is asleep on waits for that thread forever with glibc (the program,
// and rp_nand_test on Linux, hung at exit in the static destructors). (Reachable from here to the end:
// no leak to LeakSanitizer.)
struct JobQueue {
    std::mutex lock;
    std::condition_variable cv, idle;
    std::deque<JobPtr> waiting;  // for the NAND thread
    std::deque<JobPtr> done;     // for the game's thread
};
JobQueue* const g_job_queue = new JobQueue;
std::mutex& g_jobs_lock = g_job_queue->lock;
std::condition_variable& g_jobs_cv = g_job_queue->cv;
std::condition_variable& g_jobs_idle = g_job_queue->idle;
std::deque<JobPtr>& g_jobs_waiting = g_job_queue->waiting;
std::deque<JobPtr>& g_jobs_done = g_job_queue->done;
bool g_job_running = false;         // (under g_jobs_lock)
bool g_worker_started = false;      // (under g_jobs_lock)
std::atomic<bool> g_any_done{false};
std::atomic<int> g_in_flight{0};    // queued and not yet handed to the game's thread
std::mutex g_work_lock;             // held while a call's host work runs, on whichever thread

void nand_thread() {
    for (;;) {
        JobPtr job;
        {
            std::unique_lock l(g_jobs_lock);
            g_jobs_cv.wait(l, [] { return !g_jobs_waiting.empty(); });
            job = std::move(g_jobs_waiting.front());
            g_jobs_waiting.pop_front();
            g_job_running = true;
        }
        {
            const rt::WriteRunning writing;  // (a crash meanwhile waits for it)
            const std::lock_guard w(g_work_lock);
            job->result = job->work(*job);
        }
        {
            const std::lock_guard l(g_jobs_lock);
            g_job_running = false;
            g_jobs_done.push_back(std::move(job));
            g_any_done.store(true, std::memory_order_release);
            g_in_flight.fetch_sub(1, std::memory_order_relaxed);
        }
        g_jobs_idle.notify_all();
        wake_idle();
    }
}
// Until every queued call's host work is done (given to the game or not): before a call made in
// place, and as the program ends.
void wait_for_queue() {
    std::unique_lock l(g_jobs_lock);
    g_jobs_idle.wait(l, [] { return g_jobs_waiting.empty() && !g_job_running; });
}
// A finished call handed to the game, as IOS's reply interrupt: its results into guest memory, then
// its callback, or its sleeping thread woken.
void hand_over(Cpu& c, NandJob& job) {
    if (job.give) job.give(c, job);
    if (job.sync) {
        job.done = true;
        wake_all(c, job.key);
    } else {
        guest_callback(c, job.cb, static_cast<uint32_t>(job.result), job.block);
    }
}
void start_job(JobPtr job) {
    {
        const std::lock_guard l(g_jobs_lock);
        if (!g_worker_started) {
            g_worker_started = true;
            rt::needed_thread(nand_thread).detach();  // (runs until the process ends; before_exit waits for its queue)
            g_nand_before_exit = wait_for_queue;
            add_timer_source(
                [] {  // the game's thread, at each safe point: finished calls to their interrupts, in order
                    if (!g_any_done.load(std::memory_order_acquire)) return;
                    std::deque<JobPtr> done;
                    {
                        const std::lock_guard l2(g_jobs_lock);
                        done.swap(g_jobs_done);
                        g_any_done.store(false, std::memory_order_relaxed);
                    }
                    for (JobPtr& j : done) post_interrupt([j](Cpu& cc) { hand_over(cc, *j); });
                },
                [] {  // (a call under way: looked for each millisecond too, so a wait with every thread asleep ends)
                    if (g_any_done.load(std::memory_order_acquire)) return uint64_t{0};
                    return g_in_flight.load(std::memory_order_relaxed) > 0 ? time_base() + kTimerHz / 1000 : UINT64_MAX;
                });
        }
        g_in_flight.fetch_add(1, std::memory_order_relaxed);
        rt::write_posted();
        g_jobs_waiting.push_back(std::move(job));
    }
    g_jobs_cv.notify_one();
}
bool beside() {
    static const bool in_place = [] {
        const char* e = std::getenv("RP_NAND_IN_PLACE");
        return e && *e && std::strcmp(e, "0") != 0;
    }();
    return !in_place && !replay();
}
// A call's work done on the calling thread, after everything queued before it (its order kept), and
// timed as the NAND's hold on the game (an audio skip's line says it).
void run_in_place(Cpu& c, NandJob& job) {
    wait_for_queue();
    {
        const HostWaitTimer waited(HostWait::nand);
        rt::write_posted();
        const rt::WriteRunning writing;
        const std::lock_guard w(g_work_lock);
        job.result = job.work(job);
    }
    if (job.give) job.give(c, job);
}
using Work = std::function<int32_t(NandJob&)>;
using Give = std::function<void(Cpu&, const NandJob&)>;
uint64_t steady_ns() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}
// A synchronous call made in place though the work could go beside the game (its thread may not
// sleep): said with its cost and caller, the first few times each and whenever it took 10 ms or more,
// so a game that saves that way during play shows in the log.
void say_in_place(const Cpu& c, const char* name, const char* why, uint64_t took_ns) {
    static std::atomic<unsigned> said{0};
    const uint64_t ms = took_ns / 1000000;
    const unsigned n = said.fetch_add(1, std::memory_order_relaxed);
    if (n < 8 || ms >= 10)
        rt::log("nand: %s made in place (%s), %llu.%llu ms, called from %08x", name, why, static_cast<unsigned long long>(ms),
                static_cast<unsigned long long>(took_ns / 100000 % 10), c.lr);
}
// A synchronous call: its result in r3.
void call(Cpu& c, const char* name, Work work, Give give = {}) {
    auto job = std::make_shared<NandJob>();
    job->work = std::move(work);
    job->give = std::move(give);
    if (!beside() || !can_wait()) {
        const char* const why = beside() ? why_no_wait() : nullptr;
        const uint64_t t0 = why ? steady_ns() : 0;
        run_in_place(c, *job);
        if (why) say_in_place(c, name, why, steady_ns() - t0);
        reply(c, job->result);
        return;
    }
    static uint32_t next_key = 0;  // (the game's threads run one at a time)
    job->sync = true;
    job->key = 0x7E000000u | (next_key++ & 0x00FFFFFFu);  // a queue key of the runtime's own (below 0x80000000)
    start_job(job);
    while (!job->done) wait_on(c, job->key);
    reply(c, job->result);
}
// An asynchronous call: OK now, the result to cb(result, block) as an interrupt once the work is done.
void call_async(Cpu& c, uint32_t cb, uint32_t block, Work work, Give give = {}) {
    if (!guest_range_ok(block, 8)) return reply(c, kInvalid);  // (written through into the host's memory)
    rt::poke32(cached_view(block) + 4, cb);
    auto job = std::make_shared<NandJob>();
    job->work = std::move(work);
    job->give = std::move(give);
    job->cb = cb, job->block = block;
    if (beside()) {
        start_job(std::move(job));
    } else {
        run_in_place(c, *job);
        post_interrupt([job](Cpu& cc) { guest_callback(cc, job->cb, static_cast<uint32_t>(job->result), job->block); });
    }
    c.r[3] = static_cast<uint32_t>(kOk);
}

// An answer's or a buffer's place outside the console's memory: the call is refused as invalid, with
// nothing done (it was written through, or read, in the host's memory). An uncached one is reached
// at its cached view, where the host has it.
Work into(uint32_t out, uint32_t size, Work work) {
    if (guest_range_ok(out, size)) return work;
    return [](NandJob&) { return kInvalid; };
}
// What each call does, and gives back: (the arguments read on the game's thread, as the call is made).
Work create_work(std::string path) { return [path = std::move(path)](NandJob&) { return do_create(path); }; }
Work create_dir_work(std::string path) { return [path = std::move(path)](NandJob&) { return do_create_dir(path); }; }
Work delete_work(std::string path) { return [path = std::move(path)](NandJob&) { return do_delete(path); }; }
Work change_dir_work(std::string path) { return [path = std::move(path)](NandJob&) { return do_change_dir(path); }; }
Work read_work(uint32_t info, uint32_t buf, uint32_t len) {
    if (len && !guest_range_ok(buf, len)) return [](NandJob&) { return kInvalid; };
    return [fd = fd_of(info), len](NandJob& j) { return do_read(fd, len, j.bytes); };
}
Give read_give(uint32_t buf) {
    return [buf](Cpu&, const NandJob& j) {
        if (j.result > 0) std::memcpy(rt::guest_ptr(cached_view(buf)), j.bytes.data(), static_cast<size_t>(j.result));
    };
}
// (The bytes copied now: the game may reuse its buffer once a synchronous write returns.)
Work write_work(uint32_t info, uint32_t buf, uint32_t len) {
    std::vector<uint8_t> data;
    if (len) {
        if (!guest_range_ok(buf, len)) return [](NandJob&) { return kInvalid; };
        const auto* from = static_cast<const uint8_t*>(rt::guest_ptr(cached_view(buf)));
        data.assign(from, from + len);
    }
    return [fd = fd_of(info), data = std::move(data)](NandJob&) { return do_write(fd, data); };
}
Work seek_work(uint32_t info, int32_t offset, uint32_t whence) {
    return [fd = fd_of(info), offset, whence](NandJob&) { return do_seek(fd, offset, whence); };
}
Work length_work(uint32_t info) {
    return [fd = fd_of(info)](NandJob& j) { return do_length(fd, j.value); };
}
Give value32_give(uint32_t out) {
    return [out](Cpu&, const NandJob& j) {
        if (j.result == kOk) rt::poke32(cached_view(out), j.value);
    };
}
Work open_work(std::string path, uint32_t info, uint32_t mode, bool safe) {
    return [path = std::move(path), info = cached_view(info), mode, safe](NandJob& j) { return do_open(path, info, mode, safe, j.value); };
}
Work close_work(uint32_t info) {
    return [fd = fd_of(info)](NandJob&) { return do_close(fd); };
}
Give close_give(uint32_t info) {
    return [info](Cpu&, const NandJob& j) {
        if (j.result != kInvalid) rt::poke32(cached_view(info), 0xFFFFFFFFu);
    };
}
Work type_work(std::string path) {
    return [path = std::move(path)](NandJob& j) { return do_get_type(path, j.value); };
}
Give type_give(uint32_t out) {
    return [out](Cpu&, const NandJob& j) {
        if (j.result == kOk) rt::poke8(cached_view(out), static_cast<uint8_t>(j.value));
    };
}
Work status_work(std::string path) {
    return [path = std::move(path)](NandJob&) { return do_get_status(path); };
}
Give status_give(uint32_t out) {
    return [out](Cpu&, const NandJob& j) {
        if (j.result == kOk) put_status(cached_view(out));
    };
}

// ---- the API
void NANDInit(Cpu& c) {
    init_root();
    reply(c, kOk);
}
void NANDCreate(Cpu& c) { call(c, "NANDCreate", create_work(guest_path(c.r[3]))); }                        // (path, perm, attr)
void NANDCreateAsync(Cpu& c) { call_async(c, c.r[6], c.r[7], create_work(guest_path(c.r[3]))); }  // (path, perm, attr, cb, block)
// (path, perm, attr), and with (cb, block) for the asynchronous one
void NANDCreateDir(Cpu& c) { call(c, "NANDCreateDir", create_dir_work(guest_path(c.r[3]))); }
void NANDCreateDirAsync(Cpu& c) { call_async(c, c.r[6], c.r[7], create_dir_work(guest_path(c.r[3]))); }
void NANDDelete(Cpu& c) { call(c, "NANDDelete", delete_work(guest_path(c.r[3]))); }
void NANDDeleteAsync(Cpu& c) { call_async(c, c.r[4], c.r[5], delete_work(guest_path(c.r[3]))); }  // (path, cb, block)
void NANDRead(Cpu& c) { call(c, "NANDRead", read_work(c.r[3], c.r[4], c.r[5]), read_give(c.r[4])); }                 // (info, buf, len)
void NANDReadAsync(Cpu& c) { call_async(c, c.r[6], c.r[7], read_work(c.r[3], c.r[4], c.r[5]), read_give(c.r[4])); }
// The console's flash takes its time to write (about 2 MB a second, and a millisecond's round trip
// to IOS): the calling thread waits that long (io_wait), as the game's save code expects.
uint64_t write_ticks(int32_t written) {
    return written <= 0 ? 0 : kTimerHz / 1000 + uint64_t(uint32_t(written)) * kTimerHz / (2u << 20);
}
void NANDWrite(Cpu& c) {
    call(c, "NANDWrite", write_work(c.r[3], c.r[4], c.r[5]));
    const uint32_t result = c.r[3];
    io_wait(c, write_ticks(static_cast<int32_t>(result)));
    c.r[3] = result;
}
void NANDWriteAsync(Cpu& c) { call_async(c, c.r[6], c.r[7], write_work(c.r[3], c.r[4], c.r[5])); }
void NANDSeek(Cpu& c) { call(c, "NANDSeek", seek_work(c.r[3], static_cast<int32_t>(c.r[4]), c.r[5])); }       // (info, offset, whence)
void NANDSeekAsync(Cpu& c) { call_async(c, c.r[6], c.r[7], seek_work(c.r[3], static_cast<int32_t>(c.r[4]), c.r[5])); }
void NANDMove(Cpu& c) {  // (path, destDir)
    call(c, "NANDMove", [path = guest_path(c.r[3]), dir = guest_path(c.r[4])](NandJob&) { return do_move(path, dir); });
}
void NANDGetLength(Cpu& c) { call(c, "NANDGetLength", into(c.r[4], 4, length_work(c.r[3])), value32_give(c.r[4])); }               // (info, u32*)
void NANDGetLengthAsync(Cpu& c) { call_async(c, c.r[5], c.r[6], into(c.r[4], 4, length_work(c.r[3])), value32_give(c.r[4])); }
void NANDSetUserData(Cpu& c) {
    if (guest_range_ok(c.r[3], 4)) rt::poke32(cached_view(c.r[3]), c.r[4]);
}
void NANDGetUserData(Cpu& c) { c.r[3] = guest_range_ok(c.r[3], 4) ? rt::peek32(cached_view(c.r[3])) : 0; }
void NANDOpen(Cpu& c) { call(c, "NANDOpen", open_work(guest_path(c.r[3]), c.r[4], c.r[5], false), value32_give(c.r[4])); }  // (path, info, mode)
void NANDOpenAsync(Cpu& c) { call_async(c, c.r[6], c.r[7], open_work(guest_path(c.r[3]), c.r[4], c.r[5], false), value32_give(c.r[4])); }
void NANDClose(Cpu& c) { call(c, "NANDClose", close_work(c.r[3]), close_give(c.r[3])); }
void NANDCloseAsync(Cpu& c) { call_async(c, c.r[4], c.r[5], close_work(c.r[3]), close_give(c.r[3])); }  // (info, cb, block)
// (path, info, mode, buf, len, cb, block): see the note at the top on "safe".
void NANDPrivateSafeOpenAsync(Cpu& c) {
    call_async(c, c.r[8], c.r[9], open_work(guest_path(c.r[3]), c.r[4], c.r[5], true), value32_give(c.r[4]));
}
void NANDSafeCloseAsync(Cpu& c) { call_async(c, c.r[4], c.r[5], close_work(c.r[3]), close_give(c.r[3])); }
// (char path[NAND_MAX_PATH]): a buffer outside the console's memory is refused, not written through.
void copy_path_out(Cpu& c, const std::string& path) {
    const auto size = static_cast<uint32_t>(path.size() + 1);
    if (!guest_range_ok(c.r[3], size)) return reply(c, kInvalid);
    std::memcpy(rt::guest_ptr(cached_view(c.r[3])), path.c_str(), size);
    reply(c, kOk);
}
void NANDGetHomeDir(Cpu& c) { copy_path_out(c, home_dir()); }
// (As the SDK keeps it: what the last NANDChangeDir done made it.)
void NANDGetCurrentDir(Cpu& c) { copy_path_out(c, current_dir()); }
void NANDChangeDir(Cpu& c) { call(c, "NANDChangeDir", change_dir_work(guest_path(c.r[3]))); }
void NANDChangeDirAsync(Cpu& c) { call_async(c, c.r[4], c.r[5], change_dir_work(guest_path(c.r[3]))); }  // (path, cb, block)
void NANDGetType(Cpu& c) { call(c, "NANDGetType", into(c.r[4], 1, type_work(guest_path(c.r[3]))), type_give(c.r[4])); }  // (path, u8* type)
// (path, u8* type, cb, block): the Mii library asks this way when it makes its folder. Not replaced,
// it went on to the SDK's own, which talks to an IOS that isn't here.
void NANDPrivateGetTypeAsync(Cpu& c) { call_async(c, c.r[5], c.r[6], into(c.r[4], 1, type_work(guest_path(c.r[3]))), type_give(c.r[4])); }
void NANDGetStatus(Cpu& c) { call(c, "NANDGetStatus", into(c.r[4], 8, status_work(guest_path(c.r[3]))), status_give(c.r[4])); }  // (path, NANDStatus*)
void NANDPrivateGetStatusAsync(Cpu& c) { call_async(c, c.r[5], c.r[6], into(c.r[4], 8, status_work(guest_path(c.r[3]))), status_give(c.r[4])); }
// (NANDBanner*, flags, title, subtitle): a save's banner, blank, with its two
// lines (UTF-16, 32 characters each; an empty one becomes a space).
void NANDInitBanner(Cpu& c) {
    if (!guest_range_ok(c.r[3], 0xF0A0)) return;  // (cleared through into the host's memory)
    const uint32_t b = cached_view(c.r[3]);
    std::memset(rt::guest_ptr(b), 0, 0xF0A0);  // sizeof(NANDBanner): 8 icon frames
    rt::poke32(b, 0x5749424Eu);  // 'WIBN'
    rt::poke32(b + 4, c.r[4]);
    const auto copy = [](uint32_t to, uint32_t from) {
        // (No string, as a subtitle may be, or one outside guest RAM: a blank, not a read of address 0.)
        if (!guest_range_ok(from, 64) || rt::peek16(cached_view(from)) == 0) {
            rt::poke16(to, 0x20);
            return;
        }
        from = cached_view(from);
        for (uint32_t i = 0; i < 32; ++i) {  // wcsncpy: up to the end, then zeros (already there)
            const uint16_t ch = rt::peek16(from + 2 * i);
            if (!ch) break;
            rt::poke16(to + 2 * i, ch);
        }
    };
    copy(b + 0x20, c.r[5]);
    copy(b + 0x60, c.r[6]);
}

// (fsBlocks, inodes, u32* answer): whether that much more would fit. The console answers from its
// flash's free blocks; here from the free space of the disk the folder is on, so that a save the
// disk can't take is said not to fit before it's begun (NAND_CHECK_SYS_INSSPACE), as on a full
// console, rather than failing partway through its writing as an ACCESS error. (It answered "fits"
// whatever the disk had.) Files have no limit here.
uint32_t check_answer(uint32_t blocks) {
    constexpr uint64_t kBlockBytes = 16 * 1024;  // NAND_FSBLOCK_SIZE
    // NAND_CHECK_HOME_INSSPACE | NAND_CHECK_SYS_INSSPACE: with the disk full the title's home can't
    // take the blocks either (only the system bit was set, and a game testing the home's saw room).
    constexpr uint32_t kFull = 0x1 | 0x4;
    std::error_code ec;
    const fs::space_info room = fs::space(g_root, ec);
    return !ec && room.available / kBlockBytes < blocks ? kFull : 0;
}
// (Asked of the disk on the NAND thread, after the writes queued before it, as the other calls are:
// a free-space query can take as long as a write on a busy or network drive.)
Work check_work(uint32_t blocks) {
    return [blocks](NandJob& j) {
        j.value = check_answer(blocks);
        return kOk;
    };
}
void NANDCheck(Cpu& c) { call(c, "NANDCheck", into(c.r[5], 4, check_work(c.r[3])), value32_give(c.r[5])); }
void NANDCheckAsync(Cpu& c) { call_async(c, c.r[6], c.r[7], into(c.r[5], 4, check_work(c.r[3])), value32_give(c.r[5])); }

// The console's settings written back to SYSCONF on the flash (SCFlushAsync(cb): the HOME Button
// Menu, after it sets the speaker's volume). Kept in wii-remote.txt here (sc.cpp), so the write is done
// at once, SC_STATUS_OK (0) to its callback. Not replaced, it went to the SDK's own, which writes
// through an IOS that isn't here.
void SCFlushAsync(Cpu& c) {
    if (const uint32_t cb = c.r[3]) post_interrupt([cb](Cpu& cc) { guest_callback(cc, cb, 0, 0); });
}

// With no IOS ES content service open, both calls return the SDK's ES error.
void esp_content_unavailable(Cpu& c) { reply(c, -1017); }

const Hle kReplacements[] = {
    {"NANDInit", NANDInit},
    {"NANDCreate", NANDCreate},
    {"NANDPrivateCreate", NANDCreate},
    {"NANDCreateAsync", NANDCreateAsync},
    {"NANDPrivateCreateAsync", NANDCreateAsync},
    {"NANDCreateDir", NANDCreateDir},
    {"NANDPrivateCreateDir", NANDCreateDir},
    {"NANDCreateDirAsync", NANDCreateDirAsync},
    {"NANDPrivateCreateDirAsync", NANDCreateDirAsync},
    {"NANDDelete", NANDDelete},
    {"NANDPrivateDelete", NANDDelete},
    {"NANDDeleteAsync", NANDDeleteAsync},
    {"NANDPrivateDeleteAsync", NANDDeleteAsync},
    {"NANDRead", NANDRead},
    {"NANDReadAsync", NANDReadAsync},
    {"NANDWrite", NANDWrite},
    {"NANDWriteAsync", NANDWriteAsync},
    {"NANDSeek", NANDSeek},
    {"NANDSeekAsync", NANDSeekAsync},
    {"NANDMove", NANDMove},
    {"NANDGetLength", NANDGetLength},
    {"NANDGetLengthAsync", NANDGetLengthAsync},
    {"NANDSetUserData", NANDSetUserData},
    {"NANDGetUserData", NANDGetUserData},
    {"NANDOpen", NANDOpen},
    {"NANDPrivateOpen", NANDOpen},
    {"NANDOpenAsync", NANDOpenAsync},
    {"NANDPrivateOpenAsync", NANDOpenAsync},
    {"NANDClose", NANDClose},
    {"NANDCloseAsync", NANDCloseAsync},
    {"NANDPrivateSafeOpenAsync", NANDPrivateSafeOpenAsync},
    {"NANDSafeCloseAsync", NANDSafeCloseAsync},
    {"NANDChangeDir", NANDChangeDir},
    {"NANDChangeDirAsync", NANDChangeDirAsync},
    {"NANDGetCurrentDir", NANDGetCurrentDir},
    {"NANDGetHomeDir", NANDGetHomeDir},
    {"NANDGetType", NANDGetType},
    {"NANDPrivateGetTypeAsync", NANDPrivateGetTypeAsync},
    {"NANDGetStatus", NANDGetStatus},
    {"NANDPrivateGetStatusAsync", NANDPrivateGetStatusAsync},
    {"NANDInitBanner", NANDInitBanner},
    {"NANDCheck", NANDCheck},
    {"NANDCheckAsync", NANDCheckAsync},
    {"SCFlushAsync", SCFlushAsync},
    {"ESP_ReadContentFile", esp_content_unavailable},
    {"ESP_SeekContentFile", esp_content_unavailable},
};

}  // namespace

void nand_init() { init_root(); }

bool save_under_way(std::chrono::milliseconds quiet) {
    if (g_in_flight.load(std::memory_order_relaxed) > 0) return true;
    const auto at = g_changed_at.load(std::memory_order_relaxed);
    if (!at) return false;
    const uint64_t now = time_base();  // (the clock may be a tick behind the other thread's)
    return now <= at || now - at < static_cast<uint64_t>(quiet.count()) * (kTimerHz / 1000);
}
bool wait_for_saves(std::chrono::milliseconds limit) {
    std::unique_lock l(g_jobs_lock);
    return g_jobs_idle.wait_for(l, limit, [] { return g_jobs_waiting.empty() && !g_job_running; });
}

std::string take_save_warning() {
    if (std::string note = qilin::saves::unread_saves().take_note(); !note.empty()) return note;
    if (!g_warning_pending.load(std::memory_order_acquire)) return {};
    const std::lock_guard lock(g_warning_lock);
    g_warning_pending.store(false, std::memory_order_release);
    return std::exchange(g_warning, {});
}

std::span<const rt::Provided> nand_replacements() {
    static const auto list = resolve(kReplacements);
    return list;
}

}  // namespace rp
