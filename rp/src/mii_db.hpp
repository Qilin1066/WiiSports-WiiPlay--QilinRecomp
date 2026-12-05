// The Mii database (RFL_DB.dat) in the flash: a valid empty one when the
// player has none, and the player's own Miis when they bring a copy.
//
// The games' Mii library (RFL, RVLFaceLib, lifted) reads
// /shared2/menu/FaceLib/RFL_DB.dat through NAND. Its face parts
// (RFL_Res.dat) come from each game's own disc (Common/Kokeshi/common.carc),
// so nothing else of the console's is needed. A console's database is made
// by the Wii Menu; here, with none, an empty one is written as RFL's own
// format code makes it (RFL_Format.c): no Miis, so the games offer their
// guest Miis. A database from another console (a real Wii's NAND backup, or
// Dolphin's %APPDATA%\Dolphin Emulator\Wii\shared2\menu\FaceLib\RFL_DB.dat)
// dropped into the game's data folder as RFL_DB.dat replaces it at the next
// start: checked first (RFL's CRC and magic numbers), the one it replaces kept
// in the save history, and the dropped file renamed RFL_DB.dat.imported.
//
// The layout (RFLiDatabase, as RFL of June 2007 reads it):
//   0x0000 'RNOD', then 100 Miis of 0x4A bytes
//   0x1CEC bit 31: isolation (set in a new database)
//   0x1D00 the hidden database: 'RNHD', head (s16), tail (s16), then 10000
//          entries of 12 bytes (an 8-byte create ID, then next and prev, each
//          the low 15 bits of a halfword; -1 when free), padding, and at
//          0x1F1DE the CRC: CRC-16 (polynomial 0x1021, from 0, bits shifted
//          in last) over the whole of it with the CRC as 0, so that over the
//          whole with the CRC in place it comes to 0.
#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#include "qilin/path.hpp"
#include "qilin/rt/file.hpp"
#include "save_history.hpp"

namespace wiiplay::mii {

inline constexpr uint32_t kDatabaseSize = 0x1F1E0;  // what RFL reads and writes
inline constexpr uint32_t kHiddenAt = 0x1D00, kHiddenEntries = 10000;
inline constexpr const char* kDatabasePath = "shared2/menu/FaceLib/RFL_DB.dat";  // under the flash's root
inline constexpr const char* kDropName = "RFL_DB.dat";                            // in the data folder

inline uint16_t crc16(std::span<const uint8_t> data) {
    uint16_t crc = 0;
    for (uint8_t byte : data)
        for (int bit = 0; bit < 8; ++bit, byte = static_cast<uint8_t>(byte << 1)) {
            crc = static_cast<uint16_t>((crc & 0x8000) ? (crc << 1) ^ 0x1021 : crc << 1);
            if (byte & 0x80) crc ^= 1;
        }
    return crc;
}

inline uint32_t be32(std::span<const uint8_t> d, size_t at) {
    return uint32_t{d[at]} << 24 | uint32_t{d[at + 1]} << 16 | uint32_t{d[at + 2]} << 8 | d[at + 3];
}

// A database with no Miis, as RFLiClearDBBuffer and RFLiCreateHeaderCRCAsync leave it.
inline std::vector<uint8_t> empty_database() {
    std::vector<uint8_t> d(kDatabaseSize, 0);
    const auto put32 = [&](size_t at, uint32_t v) {
        d[at] = uint8_t(v >> 24), d[at + 1] = uint8_t(v >> 16), d[at + 2] = uint8_t(v >> 8), d[at + 3] = uint8_t(v);
    };
    put32(0, 0x524E4F44u);       // 'RNOD'
    put32(0x1CEC, 0x80000000u);  // isolation
    put32(kHiddenAt, 0x524E4844u);  // 'RNHD'
    put32(kHiddenAt + 4, 0xFFFFFFFFu);  // head, tail: -1
    for (uint32_t i = 0; i < kHiddenEntries; ++i) put32(kHiddenAt + 8 + 12 * i + 8, 0x7FFF7FFFu);  // next, prev: -1
    const uint16_t crc = crc16(d);
    d[kDatabaseSize - 2] = uint8_t(crc >> 8), d[kDatabaseSize - 1] = uint8_t(crc);
    return d;
}

// Whether RFL would take `d` as its database; if not, why.
inline bool valid_database(std::span<const uint8_t> d, std::string& why) {
    if (d.size() < kDatabaseSize) {
        why = "it is " + std::to_string(d.size()) + " bytes, shorter than a Mii database (" + std::to_string(kDatabaseSize) + ")";
        return false;
    }
    if (be32(d, 0) != 0x524E4F44u || be32(d, kHiddenAt) != 0x524E4844u) {
        why = "it isn't a Mii database (no RNOD and RNHD marks)";
        return false;
    }
    if (crc16(d.first(kDatabaseSize)) != 0) {
        why = "its checksum is wrong (the file is damaged)";
        return false;
    }
    return true;
}

// How many Miis it holds (a Mii's create ID, 8 bytes at +0x18 of its 0x4A, isn't all zero).
inline unsigned count_miis(std::span<const uint8_t> d) {
    unsigned n = 0;
    for (size_t i = 0; i < 100 && 4 + 0x4A * (i + 1) <= d.size(); ++i) {
        const size_t id = 4 + 0x4A * i + 0x18;
        bool any = false;
        for (size_t k = 0; k < 8; ++k) any = any || d[id + k] != 0;
        n += any;
    }
    return n;
}

inline bool read_all(const std::filesystem::path& p, std::vector<uint8_t>& out) {
    out.clear();
    FILE* f = qilin::rt::open_file(p, "rb");
    if (!f) return false;
    uint8_t buf[65536];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) out.insert(out.end(), buf, buf + n);
    const bool ok = !std::ferror(f);
    std::fclose(f);
    return ok;
}

// Write through a copy and one rename, so a stop midway leaves the old file whole.
inline bool write_all(const std::filesystem::path& p, std::span<const uint8_t> data) {
    std::filesystem::path tmp = p;
    tmp += ".new";
    FILE* f = qilin::rt::open_file(tmp, "wb");
    if (!f) return false;
    bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = qilin::rt::sync_file(f) && ok;
    ok = std::fclose(f) == 0 && ok;
    std::error_code ec;
    if (ok) std::filesystem::rename(tmp, p, ec);
    if (!ok || ec) std::filesystem::remove(tmp, ec);
    return ok && !ec;
}

// At start-up, before the game opens anything: import a dropped database, or
// make an empty one if there's none. `log` gets one line for the player.
template <class Log>
void prepare(const std::filesystem::path& nand, const std::filesystem::path& data_folder, Log&& log) {
    namespace fs = std::filesystem;
    const fs::path target = nand / kDatabasePath, drop = data_folder / kDropName;
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    std::vector<uint8_t> d;
    if (fs::is_regular_file(drop, ec)) {
        std::string why;
        if (!read_all(drop, d)) {
            log("Miis: " + qilin::utf8_path(drop) + " can't be read: not imported");
        } else if (!valid_database(d, why)) {
            log("Miis: " + qilin::utf8_path(drop) + " isn't imported: " + why);
        } else {
            std::string error;
            if (fs::exists(target, ec) && !backup_save(nand, target, error)) {
                log("Miis: the Miis already here couldn't be kept in the save history (" + error + "): nothing imported");
                return;
            }
            if (!write_all(target, d)) {
                log("Miis: " + qilin::utf8_path(target) + " couldn't be written: nothing imported");
                return;
            }
            fs::path done = drop;
            done += ".imported";
            fs::remove(done, ec);
            fs::rename(drop, done, ec);
            log("Miis: imported " + std::to_string(count_miis(d)) + " Miis from " + qilin::utf8_path(drop) +
                (ec ? "" : " (now " + qilin::utf8_path(done.filename()) + ")"));
            return;
        }
    }
    if (!fs::exists(target, ec)) {
        if (write_all(target, empty_database()))
            log("Miis: no Mii database yet, so an empty one was made (to bring your own, put a copy of RFL_DB.dat in " +
                qilin::utf8_path(data_folder) + ")");
        else
            log("Miis: " + qilin::utf8_path(target) + " couldn't be written");
    }
}

}  // namespace wiiplay::mii
