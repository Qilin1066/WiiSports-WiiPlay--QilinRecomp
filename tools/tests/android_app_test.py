#!/usr/bin/env python3
"""The Android app's two processes, checked in its sources (no build, no device).

The launcher and the game run in separate processes (GameActivity's ":game",
for every kind of APK), and each holds its own copy of a SharedPreferences
file: a setting both of them wrote, the launcher's stale copy overwrote the
game's. So the game's settings (Tap) live in a file only GameActivity writes,
and the launcher's touch switch reaches the game as an intent extra. The game's
process ends when its screen closes, after the game's own ending has been
waited for, and the launcher waits longer than that for it before the next
game starts.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
APP = ROOT / "tools" / "player-kit" / "android" / "app"
JAVA = APP / "src" / "main" / "java" / "io" / "github" / "qilin1066" / "wiisportswiiplay"


def code(path: Path) -> str:
    """The Java source without its comments."""
    text = path.read_text(encoding="utf-8")
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def main() -> int:
    failures = []

    def check(ok: bool, what: str) -> None:
        if not ok:
            failures.append(what)

    game = code(JAVA / "GameActivity.java")
    launcher = code(JAVA / "LauncherActivity.java")
    build = code(JAVA / "DeviceBuild.java")
    manifest = (APP / "src" / "main" / "AndroidManifest.xml").read_text(encoding="utf-8")
    gradle = (APP / "build.gradle").read_text(encoding="utf-8")

    # Tap: written by the game alone, to its own file; never in the launcher.
    check("tapA" not in launcher, "LauncherActivity mentions tapA (the game's setting)")
    check(re.search(r'GAME_CONTROLS\s*=\s*"game-controls"', game) is not None, "GameActivity has no game-controls file")
    check(re.search(r'getSharedPreferences\(GAME_CONTROLS, MODE_PRIVATE\)\.edit\(\)\.putBoolean\("tapA"', game) is not None,
          "GameActivity doesn't write tapA to game-controls")
    check(re.search(r'getSharedPreferences\("controls"[^;]*\.edit\(\)', game) is None,
          "GameActivity writes the launcher's controls file")
    check(game.count(".edit()") == 1, "GameActivity writes preferences other than Tap")
    # Touch: from the launcher as an extra, not from the launcher's file.
    check(re.search(r'getIntent\(\)\.getBooleanExtra\(TOUCH, true\)', game) is not None,
          "GameActivity doesn't take touch from the intent")
    check(re.search(r'getBoolean\("touch"', game) is None, "GameActivity reads touch from preferences")
    check(re.search(r'putExtra\(GameActivity\.TOUCH,', launcher) is not None, "LauncherActivity doesn't pass touch")

    # One game process for every kind of APK, ended on finishing in all.
    activity = re.search(r'<activity android:name="\.GameActivity"[^>]*>', manifest)
    check(activity is not None and 'android:process=":game"' in activity.group(0), "GameActivity isn't in :game")
    check("qilinGameProcess" not in gradle, "build.gradle still chooses the game's process")
    destroy = re.search(r"void onDestroy\(\) \{(.*?)\n    \}", game, re.S)
    check(destroy is not None and "installed(" not in destroy.group(1) and "killProcess" in destroy.group(1),
          "GameActivity.onDestroy doesn't end the process for every APK")
    # The game's ending waited for before SDL's onDestroy (1 s, then its natives freed), and the
    # launcher's wait longer than that.
    if destroy:
        body = destroy.group(1)
        check(body.find("join(EXIT_WAIT_MS)") != -1 and body.find("join(EXIT_WAIT_MS)") < body.find("super.onDestroy()"),
              "GameActivity.onDestroy doesn't wait for the game before SDL's onDestroy")
    wait = re.search(r"EXIT_WAIT_MS\s*=\s*(\d+)", game)
    check(wait is not None and 1000 < int(wait.group(1)) <= 8000, "GameActivity.EXIT_WAIT_MS missing or out of range")
    end = re.search(r"static boolean endGameProcess\(.*?\n    \}", build, re.S)
    check(end is not None and "GameActivity.EXIT_WAIT_MS + " in end.group(0), "endGameProcess's wait isn't past the game's")
    check(end is not None and "installed(" not in end.group(0), "endGameProcess skips a kind of APK")
    # No dead "another game loaded" guard: SDL's onCreate System.exits a second start first.
    check("static String loaded" not in game, "GameActivity keeps the unreachable loaded-library guard")

    # Builds and disc copies run in BuildService, a foreground service (dataSync, with its permissions and
    # Android 15's time limit handled), never on a thread of the launcher's screen, which Android ended
    # with the app in the background.
    service = code(JAVA / "BuildService.java")
    check(re.search(r'<service android:name="\.BuildService"[^>]*android:foregroundServiceType="dataSync"', manifest) is not None,
          "BuildService isn't a dataSync foreground service in the manifest")
    for permission in ("FOREGROUND_SERVICE", "FOREGROUND_SERVICE_DATA_SYNC", "POST_NOTIFICATIONS", "WAKE_LOCK"):
        check(f'"android.permission.{permission}"' in manifest, f"the manifest lacks {permission}")
    check("FOREGROUND_SERVICE_TYPE_DATA_SYNC" in service, "BuildService doesn't start in the foreground as dataSync")
    check("void onTimeout(int" in service, "BuildService doesn't stop at Android's foreground-service time limit")
    check("DeviceBuild.build(" in service and "DeviceBuild.build(" not in launcher, "LauncherActivity builds on its own thread")
    check("DeviceBuild.importDisc(" in service and "DeviceBuild.importDisc(" not in launcher,
          "LauncherActivity copies the disc on its own thread")
    check("POST_NOTIFICATIONS" in launcher, "LauncherActivity never asks for the notification permission")
    # Back in the game opens the settings menu (SDL's surface took it as a key the game ignores).
    check(re.search(r"KEYCODE_BACK.*?nativeSettings\(\)", game, re.S) is not None, "Back doesn't open the game's settings menu")

    # A disc image (.rvz, .wia) unpacked on the phone by the app's own qilin, in BuildService (never on the
    # screen's thread), its first bytes checked before gigabytes are copied, its copy and half-unpacked
    # folder cleared at the next start.
    device = code(JAVA / "DeviceBuild.java")
    check("IMPORT_IMAGE" in service and "importImage(" in service, "BuildService has no disc image import")
    check(re.search(r'"extract",\s*image\.getPath\(\), "--out"', device) is not None, "DeviceBuild doesn't unpack images with qilin extract")
    check("imageProblem(" in service and "RVZ" in service, "a disc image isn't checked before it is copied")
    check("ACTION_OPEN_DOCUMENT)" in launcher and "IMAGE" in launcher, "LauncherActivity can't choose a disc image")
    check("incomingImage(this), incomingPartial(this)" in launcher, "an interrupted image import's files aren't cleared")
    # A folder that can't be a disc (no sys, nor DATA/sys) is refused before anything is copied.
    folder = re.search(r"private static String importFolder\(.*?\n    \}", service, re.S)
    check(folder is not None and folder.group(0).find('"sys") == null') != -1
          and folder.group(0).find('"sys") == null') < folder.group(0).find("long copied = copy("),
          "a folder without sys is copied before it is refused")
    # A job ended with the app's process is said at the next start; Android's time limit isn't called a Cancel.
    check("noteStoppedJob(this)" in launcher and 'marker(this)' in service, "a job ended with the process goes unsaid")
    timeout = re.search(r"void onTimeout\(int.*?\n    \}", service, re.S)
    check(timeout is not None and "timedOut = true" in timeout.group(0), "Android's time limit is reported as a Cancel")
    # The log saved where a provider refuses "wt"; touch controls off by default without a touchscreen.
    check('openOutputStream(uri, "w")' in launcher, "the log export has no fallback for providers refusing wt")
    check('getBoolean("touch", true)' not in launcher and "FEATURE_TOUCHSCREEN" in launcher,
          "touch controls default on without a touchscreen")
    # The stick's label from ui_state (4: analogue, 8: steering), and a controller hiding the overlay.
    check("(state & 4) != 0" in game and "(state & 8) != 0" in game, "GameActivity ignores the stick's analogue state")
    check("dispatchGenericMotionEvent" in game and "controllerUsed()" in game, "a controller doesn't hide the touch controls")

    if failures:
        for failure in failures:
            print("android app:", failure, file=sys.stderr)
        return 1
    print("android app: Tap the game's own, touch passed with the game, one :game process ended in every APK, its ending waited for, builds in a foreground service, disc images unpacked on the phone")
    return 0


if __name__ == "__main__":
    sys.exit(main())
