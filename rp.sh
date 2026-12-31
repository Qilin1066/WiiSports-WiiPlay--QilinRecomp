#!/bin/sh
# Builds one of the games from your own disc and starts it: Linux (the
# Raspberry Pi 4 included) and macOS. The Windows counterparts are the
# "Play <game>.bat" files and "Update.bat".
#
#   ./rp.sh <game>                    start it; build it first if it isn't built
#   ./rp.sh <game> update             get the latest code (git pull), rebuild what changed, start
#   ./rp.sh <game> build              build (or rebuild what changed) without starting
#   ./rp.sh <game> --disc <folder>    use this extracted disc (remembered for next time)
#   ./rp.sh <game> --disc <image>     unpack this .rvz or .wia disc image and use that
#
# <game> is sports (Wii Sports, RSPE01), play (Wii Play, RHAE01) or resort
# (Wii Sports Resort, RZTE01): USA discs, revision 1. The disc folder is the
# one with sys/ and files/ (Dolphin: right-click the game, Extract Entire
# Disc). The build is optimised for this machine's own CPU (QILIN_NATIVE) and
# runs as many compiles at once as the memory allows (about 1.5 GB each: a 4 GB
# Pi 4 runs two), so a first build takes 10 to 20 minutes on a desktop and
# about an hour on a Pi 4.
set -eu
root=$(CDPATH= cd -- "$(dirname "$0")" && pwd)
build="$root/build-game"
mode=play
disc=""
case "${1:-}" in
    sports|wiisports) exe_name=wiisports; title="Wii Sports"; disc_id=RSPE01; dol_variable=QILIN_SPORTS_DOL ;;
    play|wiiplay) exe_name=wiiplay; title="Wii Play"; disc_id=RHAE01; dol_variable=QILIN_PLAY_DOL ;;
    resort|wiisportsresort) exe_name=wiisportsresort; title="Wii Sports Resort"; disc_id=RZTE01; dol_variable=QILIN_RESORT_DOL ;;
    -h|--help) sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "which game? ./rp.sh sports|play|resort [update|build] [--disc <folder>] (see ./rp.sh --help)" >&2; exit 2 ;;
esac
shift
while [ $# -gt 0 ]; do
    case "$1" in
        update) mode=update ;;
        build) mode=build ;;
        play) mode=play ;;
        --disc) [ $# -ge 2 ] || { echo "--disc needs the extracted disc's folder" >&2; exit 2; }; disc=$2; shift ;;
        -h|--help) sed -n '2,18p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "unknown argument: $1 (see ./rp.sh --help)" >&2; exit 2 ;;
    esac
    shift
done
stop() { printf '\nStopped: %s\n' "$1" >&2; exit 1; }
disc_file="$build/disc-$exe_name.txt"

# The disc in the folder $1, as the game takes it (disc set to it), or a stop saying what is wrong: the
# disc's sys folder stands for the disc around it, and Dolphin's Extract Entire Disc puts the game's
# partition in DATA/ (the launcher takes either).
use_disc() {
    disc=$(CDPATH= cd -- "$1" 2>/dev/null && pwd) || stop "the disc folder $1 isn't there (moved, or on a drive that isn't connected?)"
    if [ "$(basename "$disc")" = sys ] && [ -f "$disc/main.dol" ]; then disc=$(dirname "$disc"); fi
    if [ ! -f "$disc/sys/main.dol" ] && [ -f "$disc/DATA/sys/main.dol" ]; then disc="$disc/DATA"; fi
    [ -f "$disc/sys/main.dol" ] || stop "$disc has no sys/main.dol: extract the whole disc (Dolphin: Extract Entire Disc)"
    [ -d "$disc/files" ] || stop "$disc has no files folder: extract the whole disc"
    [ -f "$disc/sys/fst.bin" ] || stop "$disc has no sys/fst.bin: extract the whole disc"
    [ -f "$disc/sys/boot.bin" ] || stop "$disc has no sys/boot.bin: extract the whole disc"
    # The disc's ID (boot.bin's first six bytes): another game's disc, or another region's, found now
    # rather than when the game starts after a build of up to an hour.
    found_id=$(dd if="$disc/sys/boot.bin" bs=6 count=1 2>/dev/null | tr -cd 'A-Z0-9')
    # Another region's or revision's disc of the game (the European Wii Sports, RSPP01) is built with its own
    # library plan (data/<ID>/ or data/<ID>_<revision>/), as CMakeLists.txt chooses it; it was refused here.
    found_revision=$(od -An -tu1 -j7 -N1 "$disc/sys/boot.bin" 2>/dev/null | tr -cd '0-9')
    found_plan="$found_id"
    [ -f "$root/data/$found_plan/plan.tsv" ] || found_plan=$(printf '%s_%02d' "$found_id" "${found_revision:-0}")
    case "$found_id" in
        "$disc_id") ;;
        "${disc_id%???}"*) [ -f "$root/data/$found_plan/plan.tsv" ] ||
            stop "$disc holds $title's disc ${found_id} (revision ${found_revision:-?}), which can't be built yet: it needs a library plan of its own (data/$found_plan/plan.tsv; see README.md, 'Your disc')" ;;
        *) stop "$disc holds the disc ${found_id:-?}, not $title's ($disc_id, USA): choose its disc with --disc" ;;
    esac
}

# The disc: given, or the one used last.
if [ -z "$disc" ] && [ -f "$disc_file" ]; then disc=$(cat "$disc_file"); fi
[ -n "$disc" ] || stop "which disc? Run ./rp.sh $exe_name --disc <the extracted disc's folder> (the one with sys/ and files/)"
given=$disc
# A file: the disc's sys/main.dol stands for its folder (as the launcher takes it), and a disc image is
# unpacked with this project's own reader once its tools are built (below). Both were "isn't there".
image=""
if [ -f "$given" ]; then
    case "$given" in
        main.dol|*/main.dol) given=$(dirname "$given") ;;  # (its sys folder: use_disc takes the disc around it)
        *.[rR][vV][zZ]|*.[wW][iI][aA]|*.[iI][sS][oO]|*.[gG][cC][mM]|*.[wW][bB][fF][sS]|*.[gG][cC][zZ]|*.[cC][iI][sS][oO])
            image="$(CDPATH= cd -- "$(dirname "$given")" && pwd)/$(basename "$given")" ;;
        *) stop "$given is a file, not a disc: give the extracted disc's folder, or a .rvz or .wia disc image" ;;
    esac
fi
[ -n "$image" ] || use_disc "$given"

exe="$build/$exe_name"
if [ "$mode" = play ] && [ -z "$image" ] && [ -x "$exe" ] && [ -f "$disc_file" ] && [ "$(cat "$disc_file")" = "$disc" ]; then
    exec "$exe" "$disc"
fi

# Tools: git (CMake fetches SDL3, the Vulkan headers and volk with it), CMake 3.25+, make, and GCC 14+ or Clang 19+.
command -v git >/dev/null || stop "git isn't installed (Debian, Ubuntu, Raspberry Pi OS: sudo apt install git)"
mkdir -p "$build"
# One build at a time in the build folder (two started together built over each other's files), taken
# before an update's git pull too (it changed the code under another window's build); the lock is let go
# before the game starts. macOS has no flock, and there was no lock at all: a folder, made atomically,
# stands for it there, naming the process holding it; one a killed build left (its process gone) is taken over.
lock_dir=""
release_lock() {
    exec 9>&-
    [ -z "$lock_dir" ] || rm -rf "$lock_dir"
    lock_dir=""
}
if command -v flock >/dev/null; then
    exec 9>"$build/.build-lock"
    flock -n 9 || stop "another build is running in $build: let it finish, then try again"
else
    if ! mkdir "$build/.build-lock.d" 2>/dev/null; then
        holder=$(cat "$build/.build-lock.d/pid" 2>/dev/null || true)
        case "$holder" in
            ""|*[!0-9]*) ;;
            *) ! kill -0 "$holder" 2>/dev/null || stop "another build is running in $build: let it finish, then try again" ;;
        esac
        rm -rf "$build/.build-lock.d"
        mkdir "$build/.build-lock.d" 2>/dev/null || stop "another build is running in $build: let it finish, then try again"
    fi
    lock_dir="$build/.build-lock.d"
    echo $$ > "$lock_dir/pid"
    trap 'release_lock' EXIT
    trap 'release_lock; exit 130' INT TERM HUP
fi
if [ "$mode" = update ] && [ -z "${RP_UPDATED:-}" ]; then
    git -C "$root" rev-parse --git-dir >/dev/null 2>&1 ||
        stop "this folder isn't a git clone (a downloaded source zip?), so it can't update itself: download the new source, or clone it with git"
    # An update stopped during its pull (Ctrl+C, the terminal closed) left git's index.lock behind, and
    # every later update failed on it, told only "git pull failed". With no git running, nothing holds it.
    index_lock=$(git -C "$root" rev-parse --git-path index.lock 2>/dev/null || true)
    case "$index_lock" in ""|/*) ;; *) index_lock="$root/$index_lock" ;; esac
    if [ -n "$index_lock" ] && [ -f "$index_lock" ] && command -v pgrep >/dev/null && ! pgrep -x git >/dev/null 2>&1; then
        echo "An earlier update was stopped part-way and left git's lock file behind: removing it."
        rm -f "$index_lock"
    fi
    script_before=$(cksum < "$root/rp.sh")
    git -C "$root" pull --ff-only || stop "git pull failed (local changes?)"
    # The update changed this script too: the rest is the new one's (the old one went on with its own
    # steps, so a fix to them needed a second update).
    if [ "$(cksum < "$root/rp.sh")" != "$script_before" ]; then
        echo "rp.sh was updated too: carrying on with the new one."
        release_lock
        set -- "$exe_name" update
        [ -z "$given" ] || set -- "$@" --disc "$given"
        RP_UPDATED=1
        export RP_UPDATED
        exec sh "$root/rp.sh" "$@"
    fi
fi
command -v cmake >/dev/null || stop "CMake isn't installed (Debian, Ubuntu, Raspberry Pi OS: sudo apt install cmake)"
command -v make >/dev/null || stop "make isn't installed (Debian, Ubuntu, Raspberry Pi OS: sudo apt install make)"
# Whether a C++ compiler is new enough, as CMakeLists.txt asks: GCC 14, Clang 19, Xcode 16's AppleClang 16.
cxx_new_enough() {
    banner=$("$1" --version 2>/dev/null | head -n 1) || return 1
    major=$("$1" -dumpversion 2>/dev/null | cut -d. -f1)
    case "$major" in ""|*[!0-9]*) return 1 ;; esac
    case "$banner" in
        *Apple*clang*) [ "$major" -ge 16 ] ;;
        *clang*) [ "$major" -ge 19 ] ;;
        *) [ "$major" -ge 14 ] ;;
    esac
}
if [ -z "${CXX:-}" ]; then
    # The first that is new enough: the first found was taken, so an old clang++ (Ubuntu 24.04's 18) was
    # used beside a GCC 14 and the configure stopped on it being too old.
    first=""
    for c in g++-14 g++-15 g++-16 clang++-19 clang++-20 clang++-21 clang++ g++ c++; do
        command -v "$c" >/dev/null || continue
        [ -n "$first" ] || first=$c
        if cxx_new_enough "$c"; then CXX=$c; break; fi
    done
    [ -n "${CXX:-}" ] || [ -z "$first" ] ||
        stop "$first ($("$first" --version 2>/dev/null | head -n 1)) is too old: install GCC 14 or newer (sudo apt install g++-14) or Clang 19 or newer"
fi
[ -n "${CXX:-}" ] || stop "no C++ compiler: sudo apt install g++-14 (GCC 14 or newer, or Clang 19 or newer)"
if [ -z "${CC:-}" ]; then
case "$CXX" in
    *clang++*) CC=$(echo "$CXX" | sed 's/clang++/clang/') ;;
    *g++*) CC=$(echo "$CXX" | sed 's/g++/gcc/') ;;
    *) CC=cc ;;  # (c++: the system's own pair)
esac
fi
export CC CXX

# SDL3 is built in, from source: on Linux it needs the window system's and the
# sound system's headers.
if [ "$(uname -s)" = Linux ] && command -v dpkg >/dev/null; then
    missing=""
    for p in libx11-dev libxext-dev libwayland-dev libxkbcommon-dev libegl-dev libasound2-dev libpulse-dev libudev-dev libdbus-1-dev; do
        dpkg -s "$p" >/dev/null 2>&1 || missing="$missing $p"
    done
    [ -z "$missing" ] || stop "SDL3 needs these to build:$missing. Install them with: sudo apt install$missing"
    # (SDL3 is built without a word when these aren't there.)
    dpkg -s libusb-1.0-0-dev >/dev/null 2>&1 ||
        echo "Without libusb, Switch 2 controllers aren't read by USB. To have them: sudo apt install libusb-1.0-0-dev, then ./rp.sh $exe_name build"
fi

# Parallel compiles: one per core, at most one per 1.5 GB of memory.
jobs=$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)
if [ -r /proc/meminfo ]; then
    mem_kb=$(awk '/^MemAvailable:/ {available=$2} /^MemTotal:/ {total=$2} END {print available ? available : total}' /proc/meminfo)
    # Containers can see the host's RAM but only use their cgroup allowance.
    if [ -r /sys/fs/cgroup/memory.max ]; then
        limit=$(cat /sys/fs/cgroup/memory.max)
        used=$(cat /sys/fs/cgroup/memory.current 2>/dev/null || echo 0)
        case "$limit" in
            max|*[!0-9]*|"") ;;
            *) left=$(((limit - used) / 1024)); [ "$left" -ge 0 ] || left=0
               [ "$mem_kb" -le "$left" ] || mem_kb=$left ;;
        esac
    fi
elif [ "$(uname -s)" = Darwin ]; then
    # macOS has no /proc/meminfo: its memory from sysctl (all of it: macOS keeps little free and
    # reclaims its caches), so an 8 GB Mac with 8 cores ran 8 compiles of 1.5 GB each and swapped.
    mem_bytes=$(sysctl -n hw.memsize 2>/dev/null || echo 0)
    case "$mem_bytes" in ""|*[!0-9]*|0) ;; *) mem_kb=$((mem_bytes / 1024)) ;; esac
fi
if [ -n "${mem_kb:-}" ]; then
    by_mem=$((mem_kb / 1500000))
    [ "$by_mem" -ge 1 ] || by_mem=1
    [ "$jobs" -le "$by_mem" ] || jobs=$by_mem
fi

# Room on the build's drive, checked first: a full drive stopped the build deep into compiling, with
# "No space left on device" among pages of output. A first build of a game (the launcher's build_space_mb,
# 2 GB) needs more than a rebuild of what changed; an image's unpacking needs about its size again and more.
free_kb=$(df -Pk "$build" 2>/dev/null | awk 'NR == 2 {print $4}')
need_kb=2097152
[ ! -x "$exe" ] || need_kb=524288
if [ -n "$image" ]; then need_kb=$((need_kb + $(wc -c < "$image") / 1024 + 1048576)); fi
case "$free_kb" in
    ""|*[!0-9]*) ;;
    *) [ "$free_kb" -ge "$need_kb" ] ||
        stop "$(awk -v f="$free_kb" -v n="$need_kb" -v b="$build" 'BEGIN { printf "the drive holding %s has %.1f GB free, and this needs about %.1f GB: free some space, then try again", b, f / 1048576, n / 1048576 }')" ;;
esac

# The compiler is passed, not only exported: CMake reads CC and CXX at a build folder's first configure
# only, so after one stopped on a compiler too old, the newer one installed was never used.
configure() {
    cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release -DQILIN_NATIVE=ON "-DCMAKE_C_COMPILER=$CC" "-DCMAKE_CXX_COMPILER=$CXX" "$@" >/dev/null ||
        stop "CMake couldn't configure the build (its messages are above)"
}
# A disc image (.rvz or .wia, which keep a Wii disc's game partition decrypted; a GameCube .iso) is
# unpacked by this project's own reader (qilin extract, built first) into build-game/disc-<game>, which
# replaces that game's earlier one only once it is whole and that game's disc; the earlier one is kept when
# its main.dol is the same (a new copy's newer date would lift the whole game again).
if [ -n "$image" ]; then
    echo "$image is a disc image: unpacking it here (nothing else is needed: no Dolphin)."
    configure
    cmake --build "$build" --target qilin --parallel "$jobs" || stop "the disc reader didn't build (its messages are above)"
    unpacked="$build/disc-$exe_name"
    rm -rf "$unpacked.new"
    code=0
    "$build/qilin" extract "$image" --out "$unpacked.new" || code=$?
    [ "$code" -ne 4 ] || stop "this image keeps the disc encrypted (an .iso or .wbfs of a Wii disc), which this can't read: convert it to RVZ with Dolphin (right-click the game, Convert File, RVZ), or extract it (Properties, Filesystem, Extract Entire Disc), and give that"
    [ "$code" -eq 0 ] || stop "the disc image couldn't be unpacked (its message is above)"
    use_disc "$unpacked.new"
    if [ -f "$unpacked/sys/main.dol" ] && cmp -s "$unpacked/sys/main.dol" "$unpacked.new/sys/main.dol"; then
        rm -rf "$unpacked.new"
    else
        rm -rf "$unpacked"
        mv "$unpacked.new" "$unpacked"
    fi
    use_disc "$unpacked"
fi

echo "Building $title with $CXX, $jobs at a time (the first build lifts the whole game to C++)."
configure "-D$dol_variable=$disc/sys/main.dol"
cmake --build "$build" --target "$exe_name" --parallel "$jobs" || stop "the build failed (its messages are above)"
# Remember only a successfully built disc. A failed change of disc must not
# make the fast path launch the old executable against the new disc next time.
printf '%s' "$disc" > "$disc_file.tmp"
mv -f "$disc_file.tmp" "$disc_file"
[ "$mode" = build ] && { echo "Built: $exe"; exit 0; }
release_lock
exec "$exe" "$disc"
