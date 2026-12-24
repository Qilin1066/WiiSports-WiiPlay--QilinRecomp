#!/bin/sh
# route.sh <route> <program> <disc folder> [seconds] [save folder to start from]
#
# A short test run along a scripted route through a game's menus, off-screen, on a fresh user
# folder (a copy of the one given, or empty) that is deleted afterwards; the log is written to
# route-<route>.log here, and the run's pipelines.keys kept as route-<route>.keys (what
# tools/make_pipeline_seed.py takes for a game's seed). The routes press through the menus with
# RP_INPUT and RP_POINTER, timed from each scene's start (docs/runtime.md), so a slow load doesn't
# put them out of step:
#
#   sports-tennis, sports-baseball, sports-bowling, sports-golf, sports-boxing
#       Wii Sports from boot into the sport: one player, the first Mii (about 40 s; Golf goes on
#       through its course select, scene 14, to the first hole of the Beginner course, scene 5)
#   play-shooting
#       Wii Play from boot to the Shooting Range (scene 18), firing at the targets (about 45 s)
#   resort-swordplay, resort-tabletennis
#       Wii Sports Resort into Swordplay (scene 4), or through Table Tennis's menus (Match, one
#       player, the first Mii, right-handed, the Mii confirmed) into Table Tennis (scene 11; about
#       65 s): these need a user folder past the first start (its skydive and Mii setup) to begin from
#
# Environment: anything a run takes (RP_DUMP, RP_DFF, RP_PROFILE...) is passed on; EXTRA_INPUT
# adds presses to the route's (",A@s5:3").
set -e
if [ "$#" -lt 3 ] || [ "$1" = "--help" ] || [ "$1" = "-h" ]; then
    sed -n '2,25p' "$0" | sed 's/^# \{0,1\}//'
    [ "$1" = "--help" ] || [ "$1" = "-h" ]
    exit
fi
route=$1 program=$2 disc=$3 seconds=${4:-58} start=$5

boot="A@6+0.3,B@6+0.3,A@10+0.3,B@10+0.3,A@14,A@18,A@s8:3,A@s8:6,A@s9:3"
menus="A@s1:3,A@s1:7,A@s1:10,A@s1:13,A@s1:16,A@s1:19"
case $route in
    sports-*)
        case $route in
            sports-tennis) y=0.5 ;;
            sports-baseball) y=0.25 ;;
            sports-bowling) y=0 ;;
            sports-golf) y=-0.25 ;;
            sports-boxing) y=-0.5 ;;
            *) echo "route.sh: no route $route" >&2; exit 2 ;;
        esac
        pointer="0,0;-0.53,$y@s9:2;-0.56,0.14@s1:2;0,0@s1:6"
        if [ "$route" = sports-golf ]; then
            # (No A+B at the end of the menus: B at the course select goes back to the main menu.)
            input="$boot,$menus,A@s14:4,A@s14:8,A@s14:11,A@s14:14"
            pointer="$pointer;0.59,0.37@s14:2;0,0@s14:6"
        else
            input="$boot,$menus,A@s1:23+0.5,B@s1:23+0.5"
        fi ;;
    play-shooting)
        input="A@5,A@8+0.3,B@8+0.3,A@11+0.3,B@11+0.3,A@14,A@17,A@20,A@23,A@26,A@29,A@s27:3,A@s27:5,A@s27:7,A@s27:9,A@s27:11,A@s27:13"
        input="$input,B@s18:6,B@s18:8,B@s18:10,B@s18:12"
        pointer="0,0;-0.44,-0.32@s27:1;0,0@s27:8" ;;
    resort-swordplay)
        input="A@5,A@8,A@11,A@14,A@s2:4+0.3,B@s2:4+0.3,A@s2:10,A@s2:17,A@s2:21,A@s3:7,A@s3:13,A@s3:16"
        pointer="0,0;-0.5,0.58@s2:8.5;0.02,0.31@s2:15.5;0.44,-0.46@s2:19.5;-0.42,0.03@s3:5;0.37,-0.46@s3:10" ;;
    resort-tabletennis)
        input="A@5,A@8,A@11,A@14,A@s2:4+0.3,B@s2:4+0.3,A@s2:10,A@s2:17,A@s2:21,A@s3:7,A@s3:13,A@s3:18,A@s3:22,A@s3:25,A@s3:29"
        pointer="0,0;-0.17,0.11@s2:8.5;0.02,0.31@s2:15.5;0.44,-0.46@s2:19.5;-0.42,0.03@s3:5;-0.54,0.09@s3:10;0.45,0.05@s3:15.5;0,0@s3:20;0.37,-0.46@s3:27" ;;
    *) echo "route.sh: no route $route" >&2; exit 2 ;;
esac

save=$(mktemp -d "${TMPDIR:-/tmp}/route-XXXXXX")
trap 'rm -rf "$save"' EXIT
[ -n "$start" ] && cp -R "$start"/. "$save"/
status=0
RP_SAVE_DIR=$save SDL_VIDEO_DRIVER=offscreen RP_EXIT_AFTER=$seconds RP_INPUT="$input${EXTRA_INPUT}" RP_POINTER="$pointer" \
    "$program" --offscreen "$disc" > "route-$route.log" 2>&1 || status=$?
keys=$(find "$save" -name pipelines.keys | head -n 1)
[ -n "$keys" ] && cp "$keys" "route-$route.keys"
grep -E "scene [0-9]+ |frame times|skipping ahead" "route-$route.log" | tail -n 12 || true
exit "$status"
