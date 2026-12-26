#include "qilin/host/cache_file.hpp"

#include <cstdio>
#include <fstream>
#include <string>
#include <chrono>
#include <iterator>
#include <thread>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace {
int failures = 0;
void check(bool ok, const char* message) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", message); ++failures; }
}
std::string read(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
}

int main() {
    namespace fs = std::filesystem;
    namespace cache = qilin::host::cache_file;
    // Named by the process too: the clock alone (100 ns steps on Windows, one clock for every process)
    // gave two copies started together, as parallel CTest runs do, the same folder.
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = static_cast<int>(getpid());
#endif
    const auto root = fs::temp_directory_path() / ("qilin-cache-file-" + std::to_string(pid) + "-" +
                                                   std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    if (!fs::create_directory(root, ec)) return 1;
    const auto path = root / fs::path(u8"cache-\u00e9-\u4fdd\u5b58.bin"), blocked = root / "blocked";
    check(cache::write(path, "old") && cache::write(path, "new") && read(path) == "new", "replace a cache completely");
    check(cache::append(path, "tail") && read(path) == "newtail", "append a whole key batch");
    auto bad_name = path.native();
    bad_name.push_back(fs::path::value_type{});
    bad_name += fs::path("ignored").native();
    const fs::path bad_path(bad_name);
    check(!cache::write(bad_path, "bad") && read(path) == "newtail",
          "a cache destination with an embedded NUL does not replace the file before it");
    check(cache::write(path, "newtail"), "restore the fixture before checking append");
    check(!cache::append(bad_path, "bad") && read(path) == "newtail",
          "a journal path with an embedded NUL does not append to the file before it");
    check(cache::write(path, "newtail"), "restore the fixture after checking invalid paths");
    check(fs::create_directory(blocked), "create blocked destination");
    check(!cache::write(blocked, "bad") && !cache::append(blocked, "bad") && fs::is_directory(blocked),
          "failed writes preserve their destination");
    check(!cache::write(root / "missing" / "cache", "bad") && read(path) == "newtail", "missing parent does not alter another cache");
    check(fs::remove(blocked), "remove blocked destination");
    check(cache::append(blocked, "retry") && read(blocked) == "retry", "failed destinations can be retried");
    {
        // The same bytes again aren't written again (the file keeps its time); others are, of the same length
        // too, and so is a file damaged since, whose seal is right.
        const fs::path sealed = root / "sealed.bin";
        const std::string pipelines(200000, 'p');
        std::string changed = pipelines;
        changed[150000] = 'q';
        const auto set_old = [&] {
            const auto old = fs::file_time_type::clock::now() - std::chrono::hours(5);
            fs::last_write_time(sealed, old);
            return fs::last_write_time(sealed);
        };
        const auto holds = [&](const std::string& bytes) { return cache::unsealed(read(sealed)) == std::string_view(bytes); };
        check(cache::write_sealed(sealed, pipelines) && holds(pipelines), "a sealed file is written");
        auto old = set_old();
        check(cache::write_sealed(sealed, pipelines) && fs::last_write_time(sealed) == old, "the same bytes aren't written again");
        check(cache::write_sealed(sealed, changed) && fs::last_write_time(sealed) != old && holds(changed), "others of that length are");
        std::fstream(sealed, std::ios::binary | std::ios::in | std::ios::out).seekp(100000).put('x');
        old = set_old();
        check(cache::write_sealed(sealed, changed) && fs::last_write_time(sealed) != old && holds(changed), "a damaged file is written again");
        fs::remove(sealed, ec);
    }
    const std::string first(10000, 'a'), second(10000, 'b');
    bool first_ok = false, second_ok = false;
    std::thread a([&] { first_ok = cache::write(path, first); });
    std::thread b([&] { second_ok = cache::write(path, second); });
    a.join(); b.join();
    const auto result = read(path);
    check(first_ok && second_ok && (result == first || result == second), "concurrent replacements use separate temporaries");
    for (const auto& entry : fs::directory_iterator(root))
        check(entry.path().filename().native().find(fs::path(".tmp.").native()) == fs::path::string_type::npos, "no temporary files remain");
    // A temporary a crash left behind long ago goes at the next write; a recent one (another copy of
    // the game writing now) stays.
    const auto stale = root / ".qilin.tmp.cache.99999.1", recent = root / ".qilin.tmp.cache.99999.2";
    { std::ofstream(stale, std::ios::binary) << "stale"; }
    { std::ofstream(recent, std::ios::binary) << "recent"; }
    fs::last_write_time(stale, fs::file_time_type::clock::now() - std::chrono::hours(1), ec);
    check(cache::write(path, "after") && !fs::exists(stale) && fs::exists(recent), "a crash's old temporary is removed, a new one kept");
    fs::remove(recent, ec);
    // A read-only cache file (copied with the attribute) is still replaced.
    fs::permissions(path, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove, ec);
    check(cache::write(path, "replaced") && read(path) == "replaced", "a read-only cache file is replaced");
    fs::permissions(path, fs::perms::owner_write, fs::perm_options::add, ec);
    {  // the pipeline cache's seal
        std::string inside(10'003, '\0');
        for (size_t i = 0; i < inside.size(); ++i) inside[i] = static_cast<char>(i * 31 + i / 251);
        check(cache::write_sealed(path, inside), "a sealed file is written");
        const std::string whole = read(path);
        check(cache::unsealed(whole) == inside, "and opens as it was");
        check(cache::unsealed("an earlier version's") == "an earlier version's" && cache::unsealed("") == "", "one without a seal is given as it is");
        bool refused = !cache::unsealed(std::string_view(whole).substr(0, whole.size() - 1)) && !cache::unsealed(std::string_view(whole).substr(0, 20));
        for (size_t at = 8; at < whole.size(); at += 97) {
            if (at >= 24 && at < 32) continue;  // (the seal's eight zero bytes)
            std::string changed = whole;
            changed[at] = static_cast<char>(changed[at] ^ 0x10);
            refused = refused && !cache::unsealed(changed);
        }
        check(refused, "one cut short or changed anywhere isn't");
    }
    fs::remove(path, ec);
    fs::remove(blocked, ec);
    fs::remove(root, ec);
    return failures ? 1 : 0;
}
