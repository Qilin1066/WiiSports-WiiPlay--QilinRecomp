// `qilin identify <extracted disc folder> --json [--build <title>]`: what the
// player's game folder is, for the launcher (tools/player-kit/launcher), as
// the contract every project's recompiler keeps (ADOPTING.md there). One
// JSON object on standard output:
//
//   {"ok": true|false, "title": "...", "id": "...", "version": "...", "checked": true|false,
//    "plan": "...", "message": "..."}
//
// and the exit code: 0 when it is the supported build (`--build`'s, or any
// this port knows without it), 3 when it can be read but isn't (the message
// names what it is and what's needed), 2 when it can't be read at all. The
// message is a plain sentence for the player.
//
// Another build of the same game (the disc ID's first three letters: another
// region or revision) is named, with its main.dol's SHA-256 and whether the
// SDK the runtime needs is found in it by its shape (sdk_match.hpp). It can
// be built only with a library plan of its own (data/<ID>_<revision>/plan.tsv,
// "plan"): until there is one it is refused (exit 3); with one, and its SDK
// found, it is accepted unchecked (exit 0, "checked": false). A build
// described from a decompilation's map (by main.dol's SHA-1) is named as
// such. A disc image of the same game in another region or revision is not
// refused before it is unpacked: its folder is checked then.
//
// Here the input is the folder Dolphin extracts a Wii disc into: sys/main.dol
// (whose SHA-256 names the build, dol.cpp's known builds), sys/boot.bin (the
// disc ID and the game's name), disc/header.bin (the disc's revision: the
// partition's own boot.bin says 0 on revision 1 discs), sys/fst.bin and
// files/ (what the game reads). Nothing is written.
#pragma once

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "dol.hpp"
#include "sdk_match.hpp"

namespace qilin {

struct Identity {
    int code = 2;  // 0, 3 or 2, as above
    bool ok = false;
    std::string title, id, version, message;
    bool checked = false;  // a supported build (by its main.dol's SHA-256); false: described or unchecked
    std::string plan;      // the library plan it is built with, data/<plan>/plan.tsv ("RSPE01", "RSPP01_00")
};

// A disc header's first bytes (sys/boot.bin, disc/header.bin): "RHAE01", the
// revision (byte 7), the game's name (from 0x20).
struct DiscHeader {
    std::string id;
    unsigned revision = 0;
    std::string title;
};
std::optional<DiscHeader> read_disc_header(const std::filesystem::path& file);

// The library plans this qilin was built with, by their folder under data/
// ("RSPE01", "RSPE01_00"): CMake's QILIN_PLANS.
std::span<const std::string_view> planned_builds();

// `want` is a known build's title ("Wii Play (USA)"), or
// empty for any; `builds` the builds this port knows, `shapes` the SDK
// matcher's (its described builds, and the shapes another build's SDK is
// found by), `plans` as planned_builds() (the tests give their own).
Identity identify(const std::filesystem::path& input, std::string_view want, std::span<const KnownBuild> builds,
                  const sdk::Fingerprints& shapes, std::span<const std::string_view> plans);
inline Identity identify(const std::filesystem::path& input, std::string_view want, std::span<const KnownBuild> builds) {
    return identify(input, want, builds, sdk::fingerprints(), planned_builds());
}
inline Identity identify(const std::filesystem::path& input, std::string_view want) { return identify(input, want, known_builds()); }

std::string to_json(const Identity& identity);

}  // namespace qilin
