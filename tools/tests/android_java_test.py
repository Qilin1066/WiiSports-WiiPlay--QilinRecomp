#!/usr/bin/env python3
"""Compile the Android app's Java against the SDK's android.jar and SDL's Java.

The app is otherwise compiled only by Gradle when an APK is built, so a mistake in its Java was found
by the APK build (or by a player's device) rather than by the tests. R and BuildConfig, which Gradle
generates, are stood in for by the fields the app uses. Skipped (77) without an Android SDK platform
(ANDROID_HOME or ANDROID_SDK_ROOT) or SDL's Java.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

p = argparse.ArgumentParser(description=__doc__)
p.add_argument('--javac', default='javac')
p.add_argument('--sdl', help="SDL's source folder (its android-project has SDL's Java)")
a = p.parse_args()
root = Path(__file__).resolve().parents[2]
app = root / 'tools/player-kit/android/app/src/main'
package = 'io.github.qilin1066.wiisportswiiplay'


def android_jar():
    for var in ('ANDROID_HOME', 'ANDROID_SDK_ROOT'):
        sdk = os.environ.get(var)
        if not sdk:
            continue
        platforms = sorted(Path(sdk, 'platforms').glob('android-*'),
                           key=lambda d: int(d.name.split('-')[1]) if d.name.split('-')[1].isdigit() else 0)
        for d in reversed(platforms):
            if (d / 'android.jar').is_file():
                return d / 'android.jar'
    return None


jar = android_jar()
sdl_java = Path(a.sdl, 'android-project/app/src/main/java/org/libsdl/app') if a.sdl else None
if not jar or not sdl_java or not sdl_java.is_dir():
    print('skipped: no Android SDK platform (ANDROID_HOME) or no SDL Java')
    sys.exit(77)
sources = sorted((app / 'java' / package.replace('.', '/')).glob('*.java'))
# The resources the app's code names (R.<kind>.<name>), each a field of the stand-in R.
used = {}
for s in sources:
    for kind, name in re.findall(r'\bR\.(\w+)\.(\w+)', s.read_text(encoding='utf-8')):
        used.setdefault(kind, set()).add(name)
with tempfile.TemporaryDirectory() as tmp:
    gen = Path(tmp, 'gen', *package.split('.'))
    gen.mkdir(parents=True)
    fields = ''.join('    public static final class %s { %s }\n' % (kind, ' '.join('public static final int %s = %d;' % (n, i + 1)
                                                                                    for i, n in enumerate(sorted(names))))
                     for kind, names in sorted(used.items()))
    (gen / 'R.java').write_text('package %s;\npublic final class R {\n%s}\n' % (package, fields), encoding='utf-8')
    (gen / 'BuildConfig.java').write_text('package %s;\npublic final class BuildConfig { public static final boolean DEBUG = false; }\n'
                                          % package, encoding='utf-8')
    classes = Path(tmp, 'classes')
    classes.mkdir()
    # SDL's own Java (its warnings are SDL's), then the app's. (Not warnings as errors: a newer javac's new lint
    # categories would fail it for nothing.)
    subprocess.run([a.javac, '-encoding', 'UTF-8', '-nowarn', '-Xlint:none', '-cp', str(jar), '-d', str(classes),
                    *map(str, sorted(sdl_java.glob('*.java')))], check=True)
    subprocess.run([a.javac, '-encoding', 'UTF-8', '-cp',
                    os.pathsep.join([str(jar), str(classes)]), '-d', str(classes), *map(str, sources),
                    str(gen / 'R.java'), str(gen / 'BuildConfig.java')], check=True)
print('Android app Java: %d files compiled against %s' % (len(sources), jar.parent.name))
