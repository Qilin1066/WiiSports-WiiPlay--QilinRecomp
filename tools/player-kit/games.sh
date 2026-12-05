# The three games' details for the packaging scripts (sourced), as Toy
# Commander's games.sh: game=<wiisports|wiiplay|wiisportsresort>. Everything
# game-specific in a download comes from here: the README templates' @NAME@
# places (fill) and kit/game.txt (write_game_txt), which is all the launcher
# knows about the game (tools/player-kit/launcher/ADOPTING.md). The launcher
# is one program for one game: each game has its own download, its own
# `qilin identify --build` title, and its own plan (data/<disc ID>/plan.tsv,
# installed as kit/plan.tsv). All three are published as the assets of one
# release, v<X.Y.Z>.
REPO="Qilin1066/WiiSports-WiiPlay--QilinRecomp"
case "$game" in
wiisports)
    TITLE="Wii Sports"; PACKAGE="WiiSports--QilinRecomp"; EXE="wiisports.exe"; BOOT="main.dol"
    BUILD_TITLE="Wii Sports (USA)"; PRODUCT="RSPE01"; DISC_VERSION="1"; LIFT_FILES=32
    RELEASE="the USA release, disc RSPE01, revision 1"
    STUDIO="Nintendo, Wii, 2006"
    INPUT_NOTE="Boxing is played with the Nunchuk as well: its stick is one more input to set."
    ;;
wiiplay)
    TITLE="Wii Play"; PACKAGE="WiiPlay--QilinRecomp"; EXE="wiiplay.exe"; BOOT="main.dol"
    BUILD_TITLE="Wii Play (USA)"; PRODUCT="RHAE01"; DISC_VERSION="1"; LIFT_FILES=32
    RELEASE="the USA release, disc RHAE01, revision 1"
    STUDIO="Nintendo, Wii, 2007"
    INPUT_NOTE="Several of its nine games are played with the pointer alone, so a mouse is enough there."
    ;;
wiisportsresort)
    TITLE="Wii Sports Resort"; PACKAGE="WiiSportsResort--QilinRecomp"; EXE="wiisportsresort.exe"; BOOT="main.dol"
    BUILD_TITLE="Wii Sports Resort (USA)"; PRODUCT="RZTE01"; DISC_VERSION="1"; LIFT_FILES=64
    RELEASE="the USA release, disc RZTE01, revision 1"
    STUDIO="Nintendo, Wii, 2009"
    INPUT_NOTE="The game reads the remote's orientation through Wii MotionPlus: the Controls page says where it comes from (a controller's gyroscope, a real remote, or the mouse and sticks)."
    ;;
*)
    echo "unknown game '$game' (wiisports, wiiplay or wiisportsresort)" >&2
    exit 2
    ;;
esac
FULL_TITLE="$TITLE"
# Fills a template's @NAME@ places with the game's details.
fill() {
    sed -e "s|@GAME@|$game|g" -e "s|@FULL_TITLE@|$FULL_TITLE|g" -e "s|@TITLE@|$TITLE|g" -e "s|@PACKAGE@|$PACKAGE|g" -e "s|@EXE@|$EXE|g" \
        -e "s|@BOOT@|$BOOT|g" -e "s|@BUILD_TITLE@|$BUILD_TITLE|g" -e "s|@RELEASE@|$RELEASE|g" -e "s|@STUDIO@|$STUDIO|g" "$1" |
        INPUT_NOTE=$(printf '%s' "$INPUT_NOTE" | fold -s -w 76 | sed 's/ *$//') awk '$0 == "@INPUT_NOTE@" { print ENVIRON["INPUT_NOTE"]; next } { print }'
}
# Writes kit/game.txt, one name=value a line:
#   write_game_txt <file> <exe> <compiler> [<compiler_args>]
# with Windows line ends where GAME_TXT_CRLF=1. Every key is written, the
# launcher's defaults too, so the file says the whole story: the game's
# names, the data it builds from (an extracted disc's folder; `build` is the
# known build's title in recomp/src/dol.cpp, which `qilin identify --build`
# checks), how it is recompiled (one step: qilin lift of sys/main.dol with
# the game's plan, into LIFT_FILES files, as CMakeLists.txt's target for the
# game), what a compile needs, how the game starts (<game> <folder>), and
# where releases are published (tags vX.Y.Z, one release for the three
# games, each game's download an asset of it).
#
# compile_memory_mb: what one compiler needs at its peak for a lifted file of
# about 5 MB of C++, which `qilin lift --files` keeps each file near, with the
# kit's cxxflags and -march=native: the same for all three games.
write_game_txt() {
    {
        printf 'game=%s\ntitle=%s\nexe=%s\nboot=%s\n' "$game" "$TITLE" "$2" "$BOOT"
        printf 'build=%s\nproduct=%s\ndisc_version=%s\nrelease=%s\n' "$BUILD_TITLE" "$PRODUCT" "$DISC_VERSION" "$RELEASE"
        printf 'package=%s\nrepo=%s\nrelease_tag_prefix=v\nrelease_asset_prefix=%s-\n' "$PACKAGE" "$REPO" "$PACKAGE"
        printf 'input=folder\ninput_noun=extracted disc\n'
        printf 'input_hint=Choose the folder you extracted the disc into with Dolphin (right-click the game, Properties, Filesystem tab, right-click the disc, Extract Entire Disc): the one holding sys and files, or the DATA folder inside it.\n'
        printf 'identify={qilin} identify {input} --json --build {game:build}\n'
        printf 'step.1={qilin} lift {input}/sys/main.dol -o {gen} --plan {kit}/plan.tsv --files %s\n' "$LIFT_FILES"
        printf 'compile_memory_mb=1200\nbuild_space_mb=2048\ncache_mb=2048\nrun_args={input}\n'
        printf 'compiler=%s\n' "$3"
        if [ -n "${4:-}" ]; then printf 'compiler_args=%s\n' "$4"; fi
    } | if [ "${GAME_TXT_CRLF:-0}" = 1 ]; then sed 's/$/\r/'; else cat; fi > "$1"
}
