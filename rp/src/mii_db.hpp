// The Mii database (RFL_DB.dat): one for all three games, with a set of
// starter Miis so nobody has to bring their own, and the player's own Miis
// when they bring a copy or make them in the settings menu (mii_editor.cpp).
//
// The games' Mii library (RFL, RVLFaceLib, lifted) reads
// /shared2/menu/FaceLib/RFL_DB.dat through NAND. Its face parts
// (RFL_Res.dat) come from each game's own disc (Common/Kokeshi/common.carc),
// so nothing else of the console's is needed. On a Wii the three games share
// that one file; here each game has its own flash folder, so the database
// lives once beside the games' data folders (qilin/miis/database/RFL_DB.dat,
// shared_folder()) and is copied into the game's flash at each start
// (prepare). The games themselves change only its hidden part (Miis met on
// other players' Wii Remotes); when a game writes the file, that part is
// copied back (game_wrote), next to whatever Miis the shared one holds then.
//
// What the games keep per Mii: their save files hold 100 player records, one
// per database slot, each tagged with the Mii's create ID (RPSysPlayer:
// player data index = database index). Wii Sports keeps skill levels and
// their history, play counts, training medals and best scores, handedness and
// the fitness test's history; Wii Play the medal and the five best scores of
// each of its nine games. Guest Miis (RFL's default data) get records only
// for the session. So a Mii keeps its records while it keeps its slot and its
// create ID: editing keeps both, deleting frees the slot, and a new Mii gets a
// new create ID.
//
// The layout (RFLiDatabase, as RFL of June 2007 reads it):
//   0x0000 'RNOD', then 100 Miis of 0x4A bytes (RFLiCharData)
//   0x1CEC bit 31: isolation (set in a new database)
//   0x1D00 the hidden database: 'RNHD', head (s16), tail (s16), then 10000
//          entries of 12 bytes (an 8-byte create ID, then next and prev, each
//          the low 15 bits of a halfword; -1 when free), padding, and at
//          0x1F1DE the CRC: CRC-16 (polynomial 0x1021, from 0, bits shifted
//          in last) over the whole of it with the CRC as 0, so that over the
//          whole with the CRC in place it comes to 0.
//   0x1F1E0 the hidden Miis themselves, 10000 of 0x40 bytes, and the rest of
//          RFL's last format write: 0xBE6C0 bytes in all.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace rp::mii {

inline constexpr uint32_t kDatabaseSize = 0x1F1E0;  // what RFL reads, checks and writes as the database
inline constexpr uint32_t kFileSize = 0xBE6C0;      // the file as RFLiFormatAsync makes it (with the hidden Miis)
inline constexpr uint32_t kHiddenAt = 0x1D00, kHiddenEntries = 10000;
inline constexpr uint32_t kSlots = 100, kMiiSize = 0x4A, kNameLength = 10;
inline constexpr const char* kDatabasePath = "shared2/menu/FaceLib/RFL_DB.dat";  // under the flash's root
inline constexpr const char* kDropName = "RFL_DB.dat";                            // in a data folder
// The database in a flash's folder. (With Windows' own separators: a \\?\C:\... folder takes no '/'.)
inline std::filesystem::path database_file(const std::filesystem::path& nand) { return (nand / kDatabasePath).make_preferred(); }

using Raw = std::array<uint8_t, kMiiSize>;  // one RFLiCharData, big-endian, as in the file
using CreateId = std::array<uint8_t, 8>;

uint16_t crc16(std::span<const uint8_t> data);
uint32_t be32(std::span<const uint8_t> d, size_t at);
// Puts RFL's CRC at 0x1F1DE.
void seal(std::span<uint8_t> db);

// A database with no Miis, as RFLiClearDBBuffer and RFLiCreateHeaderCRCAsync leave it (kFileSize bytes).
std::vector<uint8_t> empty_database();
// Whether RFL would take `d` as its database (it checks only the CRC; the marks are checked too); if not, why.
bool valid_database(std::span<const uint8_t> d, std::string& why);
// How many Miis it holds (slots whose create ID isn't zero, as RFLiIsValidID).
unsigned count_miis(std::span<const uint8_t> d);

// ---- one Mii
// RFLiCharData's fields: each in the big-endian halfword at `offset`, `first`
// bits from its top (the compiler's bit-field order), `width` bits; the range
// RFL accepts (RFLiCheckValidInfo, RFLi_Config.h).
struct Field {
    const char* label;
    uint8_t offset, first, width;
    uint8_t min, max;
};
enum FieldId : uint8_t {
    kSex, kBirthMonth, kBirthDay, kFavoriteColor, kFavorite, kHeight, kBuild,
    kFaceType, kFaceColor, kFaceTex, kLocalOnly,
    kHairType, kHairColor, kHairFlip,
    kEyebrowType, kEyebrowRotate, kEyebrowColor, kEyebrowScale, kEyebrowY, kEyebrowX,
    kEyeType, kEyeRotate, kEyeY, kEyeColor, kEyeScale, kEyeX,
    kNoseType, kNoseScale, kNoseY,
    kMouthType, kMouthColor, kMouthScale, kMouthY,
    kGlassType, kGlassColor, kGlassScale, kGlassY,
    kMustacheType, kBeardType, kBeardColor, kBeardScale, kBeardY,
    kMoleType, kMoleScale, kMoleY, kMoleX,
    kFieldCount
};
const Field& field(FieldId f);
unsigned get(const Raw& m, FieldId f);
void set(Raw& m, FieldId f, unsigned value);  // masked to the field's width

std::u16string name(const Raw& m);
std::u16string creator(const Raw& m);
void set_name(Raw& m, std::u16string_view s);     // at most 10 characters kept
void set_creator(Raw& m, std::u16string_view s);
CreateId create_id(const Raw& m);
void set_create_id(Raw& m, const CreateId& id);
// UTF-8 to and from the Wii's UTF-16 (characters outside the BMP become '?').
std::u16string from_utf8(std::string_view s);
std::string to_utf8(std::u16string_view s);

// Whether RFL takes slot data `m` as a Mii (RFLiGetCharData: a create ID, not
// a temporary one, RFLiCheckValidInfo's ranges, a name, the birthday, the
// favourite colour; a "special" create ID only on a Mii kept on its console).
bool rfl_accepts(const Raw& m, std::string* why = nullptr);
// A birthday RFL accepts (RFLiCheckBirthday): none (0, 0) or a real day (29 February too).
bool valid_birthday(unsigned month, unsigned day);
unsigned days_in_month(unsigned month);

// What makes RFL take a Mii it would skip (a game shows none for it, or no face): each part outside
// its range brought to the nearest it takes, a birthday that isn't a day cleared, a missing name made
// "Mii", a missing or temporary create ID replaced by a new one (not in `db`), a Mii with a special
// create ID kept on its console. What was changed, a phrase each (none: RFL took it already).
std::vector<std::string> repair(Raw& m, std::span<const uint8_t> db, int64_t unix_seconds);
// Each Mii with the create ID of a Mii in an earlier place (two copies of one Mii a tool made, two
// databases merged by hand) given a new one (new_create_id): RFL finds a Mii by it
// (RFLSearchOfficialData, which takes the first), so the later one was taken for the earlier. The
// places changed, in order (seal after).
std::vector<unsigned> separate_create_ids(std::span<uint8_t> db, int64_t unix_seconds);

// The console's clock now, as a create ID counts it: the local wall time, in seconds since 1970 as if
// it were UTC (OSGetTime has no time zone).
int64_t console_seconds();

// One Mii's own file (.mii or .miigx, as Mii tools and Wii Remote dumps write them): 74 bytes, an
// RFLiCharData as the database holds it, or 76 with its CRC-16 after it. False, with why, otherwise
// (a 3DS or Wii U Mii, say, which the Wii's games can't read, or an empty place a tool wrote out as
// a file: no create ID and no name).
bool read_mii_file(std::span<const uint8_t> bytes, Raw& m, std::string& why);

// Whether the hidden database's list (its head, tail and each entry's next and previous) stays
// inside its 10000 entries and comes to an end from either end (no circle); if not, why. RFL
// follows them without a check.
bool hidden_list_sound(std::span<const uint8_t> db, std::string& why);
// The hidden part emptied, as a new database's (its list and the hidden Miis' data; seal after).
void clear_hidden(std::span<uint8_t> db);

// The console part of this port's create IDs: as a Wii makes it from its MAC
// address (the sum of the first three bytes, then the last three), from a
// made-up, locally administered one, 02:51:49:4C:49:4E.
inline constexpr std::array<uint8_t, 4> kConsoleId = {0x9C, 0x4C, 0x49, 0x4E};
// A new create ID: a Wii Menu's, from the time (`unix_seconds`, in 4-second
// steps since 2006), and not one already in `db` (slots or hidden ones).
CreateId new_create_id(std::span<const uint8_t> db, int64_t unix_seconds);

// ---- the database's slots
Raw slot(std::span<const uint8_t> db, unsigned i);
void put_slot(std::span<uint8_t> db, unsigned i, const Raw& m);  // (seal after)
void clear_slot(std::span<uint8_t> db, unsigned i);
bool slot_used(std::span<const uint8_t> db, unsigned i);
int first_free_slot(std::span<const uint8_t> db);  // -1 when full

// ---- making Miis
// The starter set: original Miis, the same on every install.
std::vector<Raw> starter_miis();
// An empty database with the starter Miis in slots 0 on (sealed).
std::vector<uint8_t> starter_database();
// Puts the starter Miis into the free slots of `db` (seal after); how many went in.
unsigned add_starters(std::span<uint8_t> db);
// A random face in the manner of RFL's own (RFLi_MakeRandomFace: parts by sex,
// positions as the Mii Channel's defaults); name, creator, birthday, create ID
// and the like left as they are. `sex`: 0 male, 1 female, else either.
void randomise_face(Raw& m, std::mt19937& rng, int sex = -1);
// A whole new random Mii, with a create ID `db` doesn't have.
Raw random_mii(std::span<const uint8_t> db, std::mt19937& rng, int64_t unix_seconds);

// ---- files
bool read_all(const std::filesystem::path& p, std::vector<uint8_t>& out);
// Write through a copy and one rename, so a stop midway leaves the old file whole.
bool write_all(const std::filesystem::path& p, std::span<const uint8_t> data);

using Log = std::function<void(const std::string&)>;

// Where the database shared by the three games is: qilin/miis beside the
// games' data folders (qilin/<game>), or <RP_SAVE_DIR>/miis when that names
// the data folder (QILIN_SAVE_DIR, the launcher's, names <its folder>/<game>:
// the Miis are <its folder>/miis).
std::filesystem::path shared_folder();
std::filesystem::path shared_file(const std::filesystem::path& shared_dir);  // <dir>/database/RFL_DB.dat

// At start-up, before the game opens anything (NANDInit):
//  1. an RFL_DB.dat dropped into the game's data folder or the shared folder
//     is checked (RFL's CRC, its hidden list) and replaces the shared database
//     (the one before kept in <dir>/save-backups), the dropped file renamed
//     .imported; each of its Miis RFL would skip is repaired (repair above),
//     and said. Then each single Mii dropped there (.mii, .miigx) joins the
//     shared Miis: over the one with its create ID, else in the first free
//     place (repaired too), the file renamed .imported;
//  2. with no shared database yet, the game's own one is taken if it holds
//     Miis (from before the database was shared), else the starter set; a
//     damaged one is set aside as .damaged;
//  3. a shared database with no Miis gets the starter set;
//  4. the shared database is copied into the game's flash.
void prepare(const std::filesystem::path& nand, const std::filesystem::path& data_folder,
             const std::filesystem::path& shared_dir, const Log& log);
// The game's flash copy of the database was restored from the save history (save_history.hpp)
// before this start: the next prepare shares its Miis (step 0, the shared ones before kept in the
// shared save history) instead of putting the shared ones back over the restore.
void restored_from_history();
// The game closed the flash's database after writing it: its hidden part goes
// to the shared one, whose Miis stay as they are now (the game writes back the
// Miis it read at start; the settings menu may have changed them meanwhile).
void game_wrote(const Log& log);

// Step 1 of prepare alone (the settings menu's Import now): how many were imported.
unsigned import_drops(const std::filesystem::path& data_folder, const std::filesystem::path& shared_dir, const Log& log);

// The settings menu's side. load: the shared database as it is now (a starter
// one if it's missing or damaged). save: `db`'s Miis (0..0x1D00) into the
// shared database, its hidden part kept as it is on disk; the one before kept
// in the save history. The game in this process sees the change at its next
// start (its flash copy is refreshed then).
std::vector<uint8_t> load_shared(const std::filesystem::path& shared_dir);
bool save_shared(const std::filesystem::path& shared_dir, std::span<const uint8_t> db, std::string& error);
// Save only the slots changed since opening the editor. On success, edited is
// refreshed with the committed database. A conflict leaves it untouched.
bool save_shared_edits(const std::filesystem::path& shared_dir, std::span<const uint8_t> original,
                       std::vector<uint8_t>& edited, std::string& error);
// The shared database written as <dir>/export/RFL_DB.dat, a whole file a Wii
// or Dolphin takes (Dolphin: Wii/shared2/menu/FaceLib/RFL_DB.dat), and each of
// its Miis as <dir>/export/miis/<place> <name>.mii (74 bytes) for Mii tools.
bool export_shared(const std::filesystem::path& shared_dir, std::filesystem::path& written, std::string& error);

// The shared database's earlier copies, newest first: each kept in <dir>/save-backups before the
// database was replaced (by an import, a save on the Miis page, a game sharing its hidden Miis).
struct SharedCopy {
    std::filesystem::path file;
    std::string when;      // the local time it was put aside, "2026-12-23 14:05:09"
    unsigned miis = 0;     // how many Miis it holds
    bool usable = false;   // RFL would take it (its CRC and marks)
};
std::vector<SharedCopy> shared_history(const std::filesystem::path& shared_dir);
// One of shared_history's copies made the shared database again (its hidden list checked as an
// import's is), the database before it kept in the history first. The games see it at their next start.
bool restore_shared(const std::filesystem::path& shared_dir, const std::filesystem::path& copy, std::string& error);

}  // namespace rp::mii
