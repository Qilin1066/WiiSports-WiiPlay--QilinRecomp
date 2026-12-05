#!/bin/sh
# The text of a release's page, the same whichever download's workflow makes
# the release first (the three games' downloads are all assets of one release):
#   tools/player-kit/release-notes.sh <version>
set -eu
version=$1
cat <<TEXT
Wii Sports, Wii Play and Wii Sports Resort, each its own download for each system. Download the one for the game you own: you need your own copy of it (the USA release, revision 1), extracted into a folder with Dolphin (Properties, Filesystem, Extract Entire Disc). Choose that folder in the launcher, or drag it onto the window; the first start builds the game from it in a few minutes. No game data is in the downloads.

| Game | Disc | Windows | Linux | Mac |
|---|---|---|---|---|
| Wii Sports | RSPE01 | WiiSports--QilinRecomp-$version-windows-x64.zip | WiiSports--QilinRecomp-$version-linux-x86_64.tar.gz, -linux-arm64.tar.gz | WiiSports--QilinRecomp-$version-macos.dmg |
| Wii Play | RHAE01 | WiiPlay--QilinRecomp-$version-windows-x64.zip | WiiPlay--QilinRecomp-$version-linux-x86_64.tar.gz, -linux-arm64.tar.gz | WiiPlay--QilinRecomp-$version-macos.dmg |
| Wii Sports Resort | RZTE01 | WiiSportsResort--QilinRecomp-$version-windows-x64.zip | WiiSportsResort--QilinRecomp-$version-linux-x86_64.tar.gz, -linux-arm64.tar.gz | WiiSportsResort--QilinRecomp-$version-macos.dmg |

On Windows: unzip it, open the folder and double-click Play followed by the game's name.

On Linux: unpack it and double-click Play followed by the game's name. The arm64 tarball is for ARM computers such as a Raspberry Pi 4 or 5 (64-bit Raspberry Pi OS only).

On a Mac (macOS 14.5 or newer, Apple silicon or Intel): open the dmg and drag the game's app onto Applications, then open it. The app isn't signed by an Apple developer account, so the first time macOS stops it: open System Settings, Privacy & Security, click Open Anyway beside the app's name and confirm; macOS asks only once. The game is compiled with Apple's own compiler: if the Mac doesn't have Apple's command line tools yet, the app offers Apple's installer.

Changes: CHANGELOG.md.
TEXT
