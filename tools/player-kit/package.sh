#!/bin/sh
# Builds the Windows download, the three games in one, as Toy Commander's
# (but with the launcher's several games):
#   tools/player-kit/package.sh <version> <out.zip>
#
# Cross-compiles on Linux with llvm-mingw, then lays out:
#   <Package>/Play <Title>.exe, README.txt, LICENSES/
#   <Package>/kit/  qilin.exe, lib/libwii_kit.a (the runtime the games share),
#                   lib/lib<game>.a (each game's own), lib/icon.o, include/,
#                   plans/<ID>[_<rev>].tsv, build-flags.txt, game.txt,
#                   games/<game>.txt, files.txt, VERSION,
#                   toolchain/ (llvm-mingw, trimmed)
# Nothing in it is made from the games: the player's PC lifts main.dol from
# their own extracted disc and compiles that code with the bundled compiler
# (Play <Title>.exe, the launcher: tools/player-kit/launcher, which reads
# kit/game.txt and kit/games/, lists the three games and builds each one
# whose disc the player has).
#
# Environment:
#   LLVM_MINGW_CROSS    the Linux-hosted llvm-mingw release, unpacked
#   LLVM_MINGW_WINDOWS  the x86_64 Windows-hosted release of the same version, unpacked
#   BUILD_DIR           where to build (default build-player-kit)
#   CMAKE_EXTRA         more cmake arguments (e.g. -DFETCHCONTENT_SOURCE_DIR_IMGUI=...)
set -eu
version=$1
# (Apart: in one line set -e saw basename's status only, and a missing folder gave /<name>.)
outdir=$(cd "$(dirname "$2")" && pwd)
out=$outdir/$(basename "$2")
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
. "$here/games.sh"
. "$here/licenses.sh"
build=${BUILD_DIR:-$root/build-player-kit}
stage=$(mktemp -d)
trap 'rm -rf "$stage"; if [ -n "${archive_stage:-}" ]; then rm -rf "$archive_stage"; fi' EXIT
pkg="$stage/$PACKAGE"

# shellcheck disable=SC2086
bash "$root/tools/retry.sh" cmake -S "$root" -B "$build" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$here/mingw-cross.cmake" \
      -DCMAKE_BUILD_TYPE=Release -DQILIN_PLAYER_KIT=ON -DQILIN_WERROR=ON ${CMAKE_EXTRA:-}
# shellcheck disable=SC2046
cmake --build "$build" --target qilin qilin_launcher wii_kit $(for g in $GAMES; do echo "${g}_kit_link_check"; done) --parallel
cmake --install "$build" --component kit --prefix "$pkg"
# What the launcher will look for: fail here, not on a player's PC.
for f in kit/qilin.exe kit/lib/libwii_kit.a kit/lib/icon.o kit/build-flags.txt kit/include/qilin/rt/system.hpp \
         $(for g in $GAMES; do echo "kit/lib/lib$g.a"; done); do
    [ -f "$pkg/$f" ] || { echo "package.sh: $f is missing from the kit" >&2; exit 1; }
done
python3 "$here/check-kit-includes.py" "$pkg/kit/include"

"$here/trim-toolchain.sh" "$LLVM_MINGW_WINDOWS" "$pkg/kit/toolchain"
cp "$build/qilin_launcher.exe" "$pkg/Play $TITLE.exe"
cp "$root/recomplauncher.json" "$pkg/recomplauncher.json"
# What the launcher needs to know about the games (games.sh), and the
# compiler: the bundled llvm-mingw.
GAME_TXT_CRLF=1 write_game_txt "$pkg/kit" .exe "toolchain/bin/x86_64-w64-mingw32-clang++.exe"
EXE_SUFFIX=.exe fill "$here/README.txt.in" | sed 's/$/\r/' > "$pkg/README.txt"
printf '%s\n' "$version" > "$pkg/kit/VERSION"

# Every licence of what's included, by component: the project's and its
# libraries' (licenses.sh), and llvm-mingw's.
lic="$pkg/LICENSES"
crlf=1 project_licenses "$lic"
mkdir -p "$lic/llvm-mingw"
mv "$pkg/kit/toolchain/licenses/"* "$lic/llvm-mingw/"
rmdir "$pkg/kit/toolchain/licenses"

# Every file the release holds (itself too): the launcher removes anything
# else from kit\ and LICENSES\, which an older version unpacked over this
# one left behind (tools/player-kit/launcher/tidy.hpp).
# Build the manifest only after a complete file scan.
(cd "$pkg" && find . -type f) > "$stage/files.raw"
printf '%s\n' './kit/files.txt' >> "$stage/files.raw"
LC_ALL=C sort -u "$stage/files.raw" > "$stage/files.sorted"
sed -e 's|^\./||' -e 's/$/\r/' "$stage/files.sorted" > "$pkg/kit/files.txt"

# Create beside the destination so a failed pack leaves its previous archive intact.
archive_stage=$(mktemp -d "$(dirname "$out")/.qilin-package.XXXXXXXX")
(cd "$stage" && zip -q -r -9 "$archive_stage/package.zip" "$PACKAGE")
mv -fT "$archive_stage/package.zip" "$out"
echo "Packaged $out ($(du -h "$out" | cut -f1))"
