#include "save_history.hpp"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iterator>
#include <cstdio>
#include <random>
namespace fs = std::filesystem;
int main() {
    fs::path folder = fs::temp_directory_path() / u8"wiiplay-history-セーブ-é-";  // a name outside the code page
    folder += std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" + std::to_string(std::random_device{}());
    const fs::path nand = folder / "nand", save = nand / "title/game/save.dat";
    fs::create_directories(save.parent_path());
    int failures = 0;
    const auto check = [&](bool ok, const char* what) { std::printf("%s %s\n", ok ? "ok" : "FAIL", what); if (!ok) ++failures; };
    const auto write = [&](const std::string& text) { std::ofstream out(save, std::ios::binary); out << text; };
    const auto read = [&](const fs::path& path) { std::ifstream in(path, std::ios::binary); return std::string(std::istreambuf_iterator<char>(in), {}); };
    std::string error;
    for (int i = 0; i < 8; ++i) {
        write("version " + std::to_string(i));
        check(rp::backup_save(nand, save, error), "backup succeeds");
    }
#if defined(_WIN32)
    {
        // An old copy that can't be removed (held open by another program: an editor, a virus
        // scanner) doesn't refuse the save: the new copy is kept, and the old one goes at a later save.
        const fs::path history = folder / "save-backups/title/game/save.dat.history";
        std::vector<fs::path> kept;
        for (const auto& e : fs::directory_iterator(history)) kept.push_back(e.path());
        std::sort(kept.begin(), kept.end());
        {
            std::ifstream held(kept.front(), std::ios::binary);  // (shared for reading and writing, not for deleting)
            write("while the oldest is held");
            check(held && rp::backup_save(nand, save, error), "a backup is made while the oldest copy can't be removed");
            check(fs::exists(kept.front()), "the held copy stays meanwhile");
        }
        write("after it is let go");
        check(rp::backup_save(nand, save, error) && !fs::exists(kept.front()) &&
                  std::distance(fs::directory_iterator(history), fs::directory_iterator()) == 5,
              "and goes at the next save");
    }
#endif
    {
        // A read-only save is kept (its copy made writable to flush it), not refused, so the game can
        // still delete it and a backup of it can be restored.
        write("read-only save");
        fs::permissions(save, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write, fs::perm_options::remove);
        check(rp::backup_save(nand, save, error), "a read-only save is kept");
        fs::permissions(save, fs::perms::owner_write, fs::perm_options::add);
    }
    auto backups = rp::save_backups(folder);
    check(backups.size() == 5, "history bounded to five per save");
    check(backups.front().label.starts_with("Wii data: save.dat / "), "a file outside a title's data folder is Wii data");
    {
        // A game's own save (Wii Sports', RSPE): any of the games' title folders, not only one.
        const fs::path own = nand / "title/00010000/52535045/data/RSPE.dat";
        fs::create_directories(own.parent_path());
        std::ofstream(own, std::ios::binary) << "sports";
        check(rp::backup_save(nand, own, error), "backup of a game's own save");
        bool labelled = false;
        for (const auto& item : rp::save_backups(folder))
            labelled |= item.label.starts_with("Game save: RSPE.dat / ");
        check(labelled, "a game's own save is labelled Game save");
        fs::remove_all(folder / "save-backups/title/00010000");
        fs::remove_all(nand / "title/00010000");
    }
    const auto selected = backups.back().file; // oldest retained: exercises pruning during restore
    const std::string selected_data = read(selected);
    write("current save");
    check(rp::request_save_restore(folder, selected, error), "restore request queued");
    check(read(save) == "current save", "queued restore leaves running game's save untouched");
    check(rp::apply_save_restore(folder, error) && read(save) == selected_data, "restore applied before next boot");
    bool current_preserved = false;
    for (const auto& item : rp::save_backups(folder)) current_preserved |= read(item.file) == "current save";
    check(current_preserved, "pre-restore save can be recovered");
    check(!fs::exists(folder / "restore-save.txt"), "completed restore request removed");
    check(!rp::request_save_restore(folder, folder / "../outside.bak", error), "outside path rejected");
    { std::ofstream invalid(folder / "restore-save.txt"); invalid << "../../outside.bak\n"; }
    check(!rp::apply_save_restore(folder, error) && read(save) == selected_data, "bad request cannot modify current save");
    check(!fs::exists(folder / "restore-save.txt") && fs::exists(folder / "restore-save.failed.txt") &&
              rp::apply_save_restore(folder, error),
          "a failed request is set aside: the next start isn't stopped by it again");
    // A request edited on Windows: a byte-order mark and CR LF.
    write("current again");
    const auto second = rp::save_backups(folder).front().file;
    const std::string second_data = read(second);
    check(rp::request_save_restore(folder, second, error), "second restore request queued");
    {
        const std::string line = read(folder / "restore-save.txt");
        std::ofstream edited(folder / "restore-save.txt", std::ios::binary);
        edited << "\xEF\xBB\xBF" << line.substr(0, line.size() - 1) << "\r\n";
    }
    check(rp::apply_save_restore(folder, error) && read(save) == second_data, "request with a byte-order mark and CR LF applied");
    { std::ofstream huge(folder / "restore-save.txt", std::ios::binary); huge << std::string(2000, 'a') << '\n'; }
    check(!rp::apply_save_restore(folder, error), "oversized request refused");
    fs::remove(folder / "restore-save.txt");
    // A stale staging file from an interrupted operation is never offered as a backup.
    { fs::path tmp = backups.front().file; tmp += ".tmp"; std::ofstream partial(tmp); partial << "partial"; }
    check(rp::save_backups(folder).size() == 5, "incomplete backups ignored");
    fs::create_directories(folder / "save-backups/title/game/blocked.dat.history");
    const fs::path blocked = nand / "title/game/blocked.dat";
    fs::create_directory(blocked);
    check(!rp::backup_save(nand, blocked, error), "non-file destination reports failure");
    {
        // The clock set back: a new copy is named after the newest kept, so the pruning doesn't take it at once.
        for (int i = 0; i < 5; ++i)
            std::ofstream(folder / "save-backups" / "title/game/save.dat.history" /
                          ("00007258118400000000-00000" + std::to_string(i) + ".bak"), std::ios::binary) << "from 2200";
        write("after the clock went back");
        check(rp::backup_save(nand, save, error), "a backup with the clock set back");
        bool kept = false;
        for (const auto& item : rp::save_backups(folder)) kept |= read(item.file) == "after the clock went back";
        check(kept, "is kept, not pruned at once as the oldest");
        // A copy cut short by a crash left its .tmp under the name the set-back clock gives next.
        std::ofstream(folder / "save-backups" / "title/game/save.dat.history" / "00007258118400000002-000000.bak.tmp", std::ios::binary) << "cut short";
        write("after a copy was cut short");
        check(rp::backup_save(nand, save, error), "a backup where a crash left a copy under its name");
        check(!fs::exists(folder / "save-backups" / "title/game/save.dat.history" / "00007258118400000002-000000.bak.tmp"), "the leftover is gone");
    }
    {
        // Copies cut short under names that never come round again go at the next start, unless recent.
        const fs::path history = folder / "save-backups" / "title/game/save.dat.history";
        const fs::path stale = history / "00000000000000000001-000000.bak.tmp", recent = history / "00000000000000000002-000000.bak.tmp";
        const fs::path other = history / "notes.tmp";
        fs::create_directories(history);
        for (const fs::path& path : {stale, recent, other}) std::ofstream(path, std::ios::binary) << "cut short";
        fs::last_write_time(stale, fs::file_time_type::clock::now() - std::chrono::hours(1));
        fs::last_write_time(other, fs::file_time_type::clock::now() - std::chrono::hours(1));
        const size_t before = rp::save_backups(folder).size();
        check(rp::apply_save_restore(folder, error), "a start with no restore request");
        check(!fs::exists(stale), "an old copy cut short is removed at the start");
        check(fs::exists(recent), "a recent one stays (it may be being written)");
        check(fs::exists(other), "a file that isn't a backup copy stays");
        check(rp::save_backups(folder).size() == before, "the backups themselves stay");
    }
    fs::remove_all(folder);
    return failures ? 1 : 0;
}
