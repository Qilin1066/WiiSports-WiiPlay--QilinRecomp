#!/usr/bin/env python3
"""The Android app's games against the downloads' (no build, no device).

The on-device app keeps its own table of the games (DeviceRecipe.java's
BUILDS: name, title, the build `qilin identify --build` is asked for, the
lift's file count), and package-android.py its own list of the games'
archives: both repeat games.sh's game_details by hand. A title changed in one
place only would have the phone ask identify for a build the kit doesn't
know, and refuse every disc. This checks the three agree.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
KIT = ROOT / "tools" / "player-kit"


def main() -> int:
    games_sh = (KIT / "games.sh").read_text(encoding="utf-8")
    details = {}
    for m in re.finditer(r'^\s*(\w+)\) GAME_TITLE="([^"]+)"; BUILD_TITLE="([^"]+)"; .*?LIFT_FILES=(\d+) ;;', games_sh, re.M):
        details[m.group(1)] = (m.group(2), m.group(3), m.group(4))
    recipe = (KIT / "android/app/src/main/java/io/github/qilin1066/wiisportswiiplay/DeviceRecipe.java").read_text(encoding="utf-8")
    builds = {m.group(1): (m.group(2), m.group(3), m.group(4))
              for m in re.finditer(r'new Build\("(\w+)", "([^"]+)", "([^"]+)", "(\d+)"\)', recipe)}
    packaged = re.search(r"for game in \[([^\]]*)\]:\s*\n\s*archive\.write\(kit / \"lib\"", (KIT / "package-android.py").read_text(encoding="utf-8"))
    failures = []
    if len(details) != 3:
        failures.append(f"games.sh's game_details: expected the three games, found {sorted(details)}")
    if builds != details:
        failures.append(f"DeviceRecipe.java's BUILDS {builds} aren't games.sh's game_details {details}")
    if not packaged:
        failures.append("package-android.py's list of the games' archives wasn't found")
    else:
        listed = re.findall(r"'(\w+)'", packaged.group(1))
        if sorted(listed) != sorted(details):
            failures.append(f"package-android.py packs {listed}, games.sh has {sorted(details)}")
    for f in failures:
        print("FAIL", f)
    print("android games: " + ("FAILED" if failures else f"all agree ({', '.join(sorted(details))})"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
