#!/bin/sh
# The text of a release's page, the same whichever system's workflow makes
# the release first (one download per system, the three games in each):
#   tools/player-kit/release-notes.sh <version>
set -eu
version=$1
cat <<TEXT
Wii Sports, Wii Play and Wii Sports Resort in one download for each system. You need your own copy of each game you want to play, the USA release, revision 1: Wii Sports RSPE01, Wii Play RHAE01, Wii Sports Resort RZTE01; the European Wii Sports (RSPP01) and Wii Sports Resort (RZTP01), revision 1 each, are supported too. Another region or revision is recognised but can't be built yet: each needs a library plan of its own (see the README). A disc can be an image (.rvz, .wia, .wbfs, .iso, .gcz or .ciso) or the folder you extracted it into with Dolphin (the one holding sys and files). The download reads .rvz and .wia itself; for the encrypted .wbfs, .iso, .gcz and .ciso, the launcher on Windows downloads Dolphin's disc tool once and runs it in the background; on Linux it uses an installed Dolphin; on a Mac, convert the image to .rvz in Dolphin first, or extract the disc there. Nothing is uploaded. On Linux, those four need an installed Dolphin (Flatpak or your distribution's package), or convert the image to .rvz once (Dolphin: right-click the game, Convert File). The launcher lists the three games: choose a game's disc, or drag any of them onto the window, and it builds that game from it in a few minutes. No game data is in the downloads.

| System | Download |
|---|---|
| Windows | WiiSports-WiiPlay--QilinRecomp-$version-windows-x64.zip |
| Linux | WiiSports-WiiPlay--QilinRecomp-$version-linux-x86_64.tar.gz, -linux-arm64.tar.gz |
| Mac (and iPad through it) | WiiSports-WiiPlay--QilinRecomp-$version-macos.dmg |
| Android (experimental, ARM64) | WiiSports-WiiPlay--QilinRecomp-$version-android.apk |

On Windows: unzip it, open the folder and double-click Play Wii Sports and Wii Play.

On Linux: unpack it and double-click Play Wii Sports and Wii Play. The arm64 tarball is for ARM computers such as a Raspberry Pi 4 or 5 (64-bit Raspberry Pi OS only).

On a Mac (macOS 14.5 or newer, Apple silicon or Intel): open the dmg and drag Wii Sports and Wii Play onto Applications, then open it. The app isn't signed by an Apple developer account, so the first time macOS stops it: open System Settings, Privacy & Security, click Open Anyway beside the app's name and confirm; macOS asks only once. The games are compiled with Apple's own compiler: if the Mac doesn't have Apple's command line tools yet, the app offers Apple's installer.

On Android (experimental: Android 13 or newer, an ARM64 phone or tablet with a Vulkan 1.3 driver): one app for the three games; install the APK on the phone (Android asks you to allow installs from your browser or file manager), choose your extracted disc's folder (the one holding sys and files), or a .rvz or .wia image, which it unpacks on the phone: the app tells which game it is. Tap that game's Build button: the phone builds it from your disc with the compiler the app carries, which takes a while and needs several GB of free space. Then tap its Play button. The app holds the three games at once: add each game's disc folder and each keeps its own copy, build and saves. If you installed 0.3.0's Wii Sports APK, this one updates it in place; 0.3.0's Wii Play and Wii Sports Resort APKs stay separate apps, with their saves: keep them installed until you no longer need those saves (see the README).

Changes: CHANGELOG.md.
TEXT
