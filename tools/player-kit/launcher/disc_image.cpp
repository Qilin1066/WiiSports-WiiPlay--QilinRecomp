// Disc images unpacked with the player's Dolphin (disc_image.hpp).
#include "disc_image.hpp"

#include <array>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <system_error>

#include "kit_text.hpp"
#include "platform.hpp"
#include "process.hpp"

namespace qilin::launcher {

namespace fs = std::filesystem;

namespace {

std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

bool is_file(const fs::path& p) {
    std::error_code ec;
    return fs::is_regular_file(p, ec);
}
bool is_folder(const fs::path& p) {
    std::error_code ec;
    return fs::is_directory(p, ec);
}

// The tool's own names on this system.
std::vector<std::string> tool_names() {
#if defined(_WIN32)
    return {"DolphinTool.exe"};
#else
    return {"dolphin-tool", "DolphinTool"};
#endif
}

// DolphinTool in `folder`, if it is there.
std::optional<DolphinTool> tool_in(const fs::path& folder) {
    for (const std::string& name : tool_names())
        if (const fs::path p = folder / from_utf8(name); is_file(p)) return DolphinTool{p, {}};
    return std::nullopt;
}

// The file the player's choice of Dolphin is remembered in (one for the
// download's games).
fs::path remembered_file(const Kit& kit) { return kit.shared_user() / "dolphin-tool.txt"; }

std::optional<DolphinTool> flatpak_dolphin() {
#if defined(__linux__)
    const std::string app = "org.DolphinEmu.dolphin-emu";
    const fs::path home = from_utf8(environment("HOME"));
    const bool installed = is_folder(fs::path("/var/lib/flatpak/app") / app) || (!home.empty() && is_folder(home / ".local/share/flatpak/app" / app));
    if (!installed) return std::nullopt;
    for (const char* flatpak : {"/usr/bin/flatpak", "/usr/local/bin/flatpak"})
        if (is_file(flatpak)) return DolphinTool{flatpak, {"run", "--command=dolphin-tool", "--filesystem=host", app}};
#endif
    return std::nullopt;
}

// Where Dolphin installs (or is commonly unpacked to: Windows' download is a
// folder that goes anywhere).
std::vector<fs::path> install_places() {
    std::vector<fs::path> out;
    const auto from_env = [&](const char* name, std::initializer_list<const char*> subs) {
        const std::string base = environment(name);
        if (base.empty()) return;
        for (const char* sub : subs) out.push_back(from_utf8(base) / from_utf8(sub));
    };
#if defined(_WIN32)
    from_env("ProgramFiles", {"Dolphin", "Dolphin-x64", "Dolphin Emulator"});
    from_env("ProgramFiles(x86)", {"Dolphin", "Dolphin-x64"});
    from_env("LOCALAPPDATA", {"Programs/Dolphin", "Programs/Dolphin-x64", "Dolphin", "Dolphin-x64"});
    from_env("USERPROFILE", {"scoop/apps/dolphin/current", "scoop/apps/dolphin-dev/current", "Dolphin-x64", "Downloads/Dolphin-x64",
                             "Desktop/Dolphin-x64", "Documents/Dolphin-x64", "Dolphin"});
    out.emplace_back("C:/Dolphin-x64");
    out.emplace_back("C:/Dolphin");
#elif defined(__APPLE__)
    out.emplace_back("/Applications/Dolphin.app/Contents/MacOS");
    from_env("HOME", {"Applications/Dolphin.app/Contents/MacOS"});
#else
    out.emplace_back("/usr/games");
    out.emplace_back("/usr/local/games");
    from_env("HOME", {".local/bin"});  // a Dolphin built and installed for this user
#endif
    return out;
}

std::uint32_t big_endian(const unsigned char* p) {
    return std::uint32_t{p[0]} << 24 | std::uint32_t{p[1]} << 16 | std::uint32_t{p[2]} << 8 | p[3];
}

// The disc's ID from sys/boot.bin ("RSPE01"), if it reads as one.
std::optional<std::string> disc_id(const fs::path& folder) {
    std::ifstream in(long_path(folder / "sys" / "boot.bin"), std::ios::binary);
    std::array<char, 6> id{};
    if (!in.read(id.data(), id.size())) return std::nullopt;
    for (const char c : id)
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return std::nullopt;
    return std::string(id.data(), id.size());
}

// What identifies the image a folder was unpacked from: its path, size and time.
std::string signature(const fs::path& image) {
    std::error_code ec;
    const fs::path absolute = fs::absolute(image, ec);
    const auto size = fs::file_size(image, ec);
    // (as long long: the count is wider than to_string takes on some systems)
    const auto time = static_cast<long long>(fs::last_write_time(image, ec).time_since_epoch().count());
    return show(ec ? image : absolute) + "\n" + std::to_string(size) + "\n" + std::to_string(time) + "\n";
}

void remove_quietly(const fs::path& p) {
    std::error_code ec;
    fs::remove_all(long_path(p), ec);
}

constexpr std::uint64_t kMB = std::uint64_t{1} << 20;

// Free space where `p` is, in bytes ($QILIN_FREE_SPACE_MB in its place: the tests).
std::uint64_t free_space(const fs::path& p) {
    if (const std::string set = environment("QILIN_FREE_SPACE_MB"); !set.empty()) return std::stoull(set) * kMB;
    std::error_code ec;
    const fs::space_info s = fs::space(p, ec);
    return ec ? 0 : s.available;
}

// What unpacking `image` needs free, with room to spare: a WBFS, CISO or
// scrubbed image holds about what it unpacks to, a compressed one (RVZ,
// WIA, GCZ) up to twice that, and a full ISO is its size at most.
std::uint64_t space_needed(const fs::path& image) {
    std::error_code ec;
    const std::uint64_t size = fs::file_size(image, ec);
    const std::string ext = lower(show(image.extension()));
    const bool compressed = ext == ".rvz" || ext == ".wia" || ext == ".gcz";
    return (compressed ? 2 * size : size) + 256 * kMB;
}

// "1.4 GB"
std::string gigabytes(std::uint64_t bytes) {
    constexpr std::uint64_t kTenth = 1024 * kMB / 10;
    const std::uint64_t tenths = (bytes + kTenth / 2) / kTenth;  // to the nearest tenth
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10) + " GB";
}

// Where unpacked discs go: the data folder's discs, or (the data folder's
// drive too full) a "QilinRecomp discs" folder beside the image, on its drive.
std::vector<fs::path> disc_places(const Kit& kit, const fs::path& image) {
    std::error_code ec;
    std::vector<fs::path> out{kit.discs()};
    const fs::path beside = fs::absolute(image, ec).parent_path() / "QilinRecomp discs";
    if (!ec && beside != out.front()) out.push_back(beside);
    return out;
}

}  // namespace

bool is_disc_image(const Kit& kit, const fs::path& path) {
    if (kit.disc_images.empty() || !is_file(path)) return false;
    std::string ext = lower(show(path.extension()));
    if (ext.starts_with('.')) ext.erase(0, 1);
    for (const std::string& e : kit.disc_images)
        if (e == ext) return true;
    return false;
}

std::optional<DolphinTool> dolphin_at(const fs::path& path) {
    if (is_file(path)) {
        const std::string name = lower(show(path.filename()));
        for (const std::string& tool : tool_names())
            if (name == lower(tool)) return DolphinTool{path, {}};
        if (name == "dolphin.exe" || name == "dolphin" || name == "dolphin-emu") return tool_in(path.parent_path());
        return std::nullopt;
    }
    if (!is_folder(path)) return std::nullopt;
    if (lower(show(path.extension())) == ".app") return tool_in(path / "Contents" / "MacOS");
    // Not an extracted disc's folder, which is the player's data.
    if (is_folder(path / "sys") || is_folder(path / "DATA") || is_folder(path / "files")) return std::nullopt;
    return tool_in(path);
}

std::optional<DolphinTool> find_dolphin_tool(const Kit& kit) {
    if (const std::string set = environment("QILIN_DOLPHIN_TOOL"); !set.empty())
        if (auto t = dolphin_at(from_utf8(set))) return t;
    if (const auto text = read_file(remembered_file(kit)))
        if (const std::string_view line = trim(*text); !line.empty())
            if (auto t = dolphin_at(from_utf8(line))) return t;
#if defined(_WIN32)
    constexpr char kSeparator = ';';
#else
    constexpr char kSeparator = ':';
#endif
    const std::string path = environment("PATH");
    for (std::string_view rest = path; !rest.empty();) {
        const std::size_t end = rest.find(kSeparator);
        const std::string_view dir = trim(rest.substr(0, end));
        rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
        if (!dir.empty())
            if (auto t = tool_in(from_utf8(dir))) return t;
    }
    for (const fs::path& place : install_places())
        if (auto t = tool_in(place)) return t;
    return flatpak_dolphin();
}

std::expected<void, std::string> remember_dolphin_tool(const Kit& kit, const DolphinTool& tool) {
    std::error_code ec;
    fs::create_directories(kit.shared_user(), ec);
    return write_file(remembered_file(kit), show(tool.exe) + "\n");
}

std::expected<void, std::string> check_unpacked(const fs::path& folder) {
    std::error_code size_ec;
    if (!is_file(folder / "sys" / "main.dol")) return std::unexpected("there is no sys/main.dol");
    if (fs::file_size(folder / "sys" / "main.dol", size_ec) == 0) return std::unexpected("sys/main.dol is empty");
    std::ifstream in(long_path(folder / "sys" / "fst.bin"), std::ios::binary);
    const std::vector<unsigned char> fst{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    if (fst.size() < 12) return std::unexpected("sys/fst.bin is missing or empty");
    // 12-byte entries: the first, the root, says how many; a file's is type
    // 0 and its size the third word.
    const std::uint32_t entries = big_endian(&fst[8]);
    if (entries == 0 || entries > fst.size() / 12) return std::unexpected("its sys/fst.bin can't be read");
    std::uint64_t want_files = 0, want_bytes = 0;
    for (std::uint32_t i = 1; i < entries; ++i)
        if (fst[12 * i] == 0) {
            ++want_files;
            want_bytes += big_endian(&fst[12 * i + 8]);
        }
    std::uint64_t files = 0, bytes = 0;
    std::error_code ec;
    if (is_folder(folder / "files"))
        for (auto it = fs::recursive_directory_iterator(long_path(folder / "files"), ec); !ec && it != fs::recursive_directory_iterator();
             it.increment(ec))
            if (it->is_regular_file(ec)) {
                ++files;
                bytes += it->file_size(ec);
            }
    if (ec) return std::unexpected("its files can't be read: " + ec.message());
    if (files != want_files || bytes != want_bytes)
        return std::unexpected("it has " + std::to_string(files) + " of the disc's " + std::to_string(want_files) + " files (" +
                               std::to_string(bytes >> 20) + " of " + std::to_string(want_bytes >> 20) + " MB)");
    return {};
}

std::expected<fs::path, std::string> unpack_disc_image(const Kit& kit, const DolphinTool& dolphin, const fs::path& image) {
    std::error_code ec;
    const std::string from = signature(image);
    const std::string name = show(image.filename());
    const std::vector<fs::path> places = disc_places(kit, image);

    // Unpacked from this same file before, and still whole: used as it is.
    for (const fs::path& place : places)
        for (auto it = fs::directory_iterator(place, ec = {}); !ec && it != fs::directory_iterator(); it.increment(ec)) {
            const fs::path marker = it->path();
            if (marker.extension() != ".txt" || marker.stem().extension() != ".source") continue;
            const fs::path folder = place / marker.stem().stem();
            if (const auto text = read_file(marker); text && *text == from && check_unpacked(folder)) return folder;
        }
    ec.clear();

    // Where there is room: DolphinTool says nothing when a write fails (a
    // full drive leaves files empty and it still "finishes successfully").
    const std::uint64_t need = space_needed(image);
    fs::path discs;
    for (const fs::path& place : places) {
        fs::path probe = place;
        while (!probe.empty() && !fs::exists(probe, ec) && probe.has_parent_path() && probe.parent_path() != probe) probe = probe.parent_path();
        if (free_space(probe) >= need) {
            discs = place;
            break;
        }
    }
    if (discs.empty()) {
        std::string where;
        for (const fs::path& place : places) where += (where.empty() ? "" : " or ") + show(place.root_name().empty() ? place : place.root_name());
        return std::unexpected("Unpacking " + name + " needs about " + gigabytes(need) + " free on " + where +
                               ", and neither has that much. Make room and choose it again.");
    }
    fs::create_directories(long_path(discs), ec);
    if (ec) return std::unexpected("Can't make the folder " + show(discs) + ": " + ec.message() + ".");

    const fs::path staging = discs / ".unpacking";
    std::vector<std::string> args = dolphin.prefix;
    for (const char* a : {"extract", "-i"}) args.emplace_back(a);
    args.push_back(show(fs::absolute(image, ec)));
    args.emplace_back("-o");
    args.push_back(show(staging));
    for (const char* a : {"-p", "DATA", "-q"}) args.emplace_back(a);
    const Command command = tool(dolphin.exe, std::move(args), discs, discs / "unpack.log");
    const auto said = [&] {
        const std::string last = std::string(trim(tail(discs / "unpack.log", 3)));
        return last.empty() ? std::string() : " Dolphin said: " + last;
    };
    const fs::path data = staging / "DATA";
    // Twice at most: a second go for whatever made the first come out incomplete.
    for (int attempt = 1;; ++attempt) {
        remove_quietly(staging);
        const auto code = run(command);
        if (!code) return std::unexpected("Can't start Dolphin's DolphinTool (" + show(dolphin.exe) + "): " + code.error() + ".");
        if (*code != 0) {
            remove_quietly(staging);
            return std::unexpected("Dolphin couldn't unpack " + name + "." + said());
        }
        if (!is_folder(data)) {
            remove_quietly(staging);
            return std::unexpected(name + " has no game partition for Dolphin to unpack: is it a Wii disc?" + said());
        }
        const auto whole = check_unpacked(data);
        if (whole) break;
        const std::uint64_t left = free_space(discs);
        remove_quietly(staging);
        if (left < 256 * kMB)
            return std::unexpected("The drive ran out of space while Dolphin unpacked " + name + " into " + show(discs) + " (" + whole.error() +
                                   "). It needs about " + gigabytes(need) + " free: make room and choose it again.");
        if (attempt == 2)
            return std::unexpected("Your Dolphin's DolphinTool didn't unpack " + name + " correctly (" + whole.error() +
                                   "), twice, though it said it had. Extract the disc in Dolphin itself (right-click the game, "
                                   "Properties, Filesystem tab, right-click the disc, Extract Entire Disc) and choose that folder with "
                                   "\"Choose an extracted disc's folder\".");
    }
    const auto id = disc_id(data);
    if (!id) {
        remove_quietly(staging);
        return std::unexpected(name + "'s unpacked sys/boot.bin doesn't name a disc.");
    }
    const fs::path folder = discs / *id;
    remove_quietly(folder);
    fs::remove(discs / (*id + ".source.txt"), ec);
    fs::rename(long_path(data), long_path(folder), ec);
    if (ec) {
        remove_quietly(staging);
        return std::unexpected("Can't move the unpacked disc to " + show(folder) + ": " + ec.message() + ".");
    }
    remove_quietly(staging);
    (void)write_file(discs / (*id + ".source.txt"), from);  // without it, the image is only unpacked again next time
    return folder;
}

void forget_unpacked(const fs::path& folder) {
    remove_quietly(folder);
    std::error_code ec;
    fs::remove(folder.parent_path() / (show(folder.filename()) + ".source.txt"), ec);
}

std::string image_words(const Kit& kit) {
    std::string out;
    for (std::size_t i = 0; i < kit.disc_images.size(); ++i) {
        if (i > 0) out += i + 1 == kit.disc_images.size() ? " or " : ", ";
        out += "." + kit.disc_images[i];
    }
    return "a " + out + " file";
}

Prepared prepare_input(const Kit& kit, const fs::path& chosen) {
    Prepared p;
    p.input = chosen;
    if (kit.disc_images.empty()) return p;
    if (!is_disc_image(kit, chosen)) {
        if (const auto shown = dolphin_at(chosen)) {
            p.input.clear();
            if (const auto saved = remember_dolphin_tool(kit, *shown); !saved) {
                p.ok = false;
                p.message = "Found Dolphin's DolphinTool, but can't remember it: " + saved.error() + ".";
                return p;
            }
            p.message = "Found Dolphin. Now choose your disc image, " + image_words(kit) + ", or drag it onto this window.";
        }
        return p;
    }
    p.input.clear();
    const auto found = find_dolphin_tool(kit);
    if (!found) {
        p.ok = false;
        p.message = "To read " + image_words(kit) + " the launcher uses Dolphin's DolphinTool, and it can't find Dolphin on this computer. "
                    "Drag Dolphin (Dolphin.exe, or the folder it's in) onto this window, or choose it with the button, then choose the "
                    "image again. Or extract the disc in Dolphin and choose that folder.";
        return p;
    }
    const auto folder = unpack_disc_image(kit, *found, chosen);
    if (!folder) {
        p.ok = false;
        p.message = folder.error();
        return p;
    }
    p.input = *folder;
    p.unpacked = true;
    return p;
}

}  // namespace qilin::launcher
