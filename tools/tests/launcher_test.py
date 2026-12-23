"""Launcher integration: a failed disc change must keep the previous playable build."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


class LauncherTest(unittest.TestCase):
    def test_disc_change_is_committed_only_after_success(self):
        with tempfile.TemporaryDirectory(prefix="rp launcher ") as tmp:
            root = Path(tmp)
            shutil.copyfile(Path(__file__).resolve().parents[2] / "rp.sh", root / "rp.sh")
            tools = root / "tools"
            tools.mkdir()
            cmake = tools / "cmake"
            cmake.write_text(f"#!{sys.executable}\n" + '''import os, sys
from pathlib import Path
if os.environ.get("FAIL_CMAKE"):
    sys.exit(1)
if "--build" in sys.argv:
    exe = Path(sys.argv[2]) / "wiiplay"
    exe.write_text('#!/bin/sh\\nprintf "played:%s\\\\n" "$1"\\n')
    exe.chmod(0o755)
''')
            cmake.chmod(0o755)
            dpkg = tools / "dpkg"
            dpkg.write_text("#!/bin/sh\nexit 0\n")
            dpkg.chmod(0o755)
            env = dict(os.environ, PATH=str(tools) + os.pathsep + os.environ["PATH"], CC="gcc-14", CXX="g++-14")
            discs = [root / "old disc", root / "new disc"]
            for disc in discs:
                (disc / "sys").mkdir(parents=True)
                (disc / "files").mkdir()
                (disc / "sys" / "main.dol").touch()
                (disc / "sys" / "fst.bin").touch()
                (disc / "sys" / "boot.bin").write_bytes(b"RHAE01")  # Wii Play's disc ID (rp.sh checks it)
            def run(*args, fail=False):
                return subprocess.run(["sh", str(root / "rp.sh"), "play", *map(str, args)],
                                      env=dict(env, FAIL_CMAKE="1") if fail else env,
                                      capture_output=True, text=True, timeout=15)
            result = run("build", "--disc", discs[0])
            self.assertEqual(result.returncode, 0, result.stderr)
            record = root / "build-game" / "disc-wiiplay.txt"
            self.assertEqual(record.read_text(), str(discs[0]))
            result = run("build", "--disc", discs[1], fail=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(record.read_text(), str(discs[0]))
            result = run()
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("played:" + str(discs[0]), result.stdout)
            result = run("build", "--disc", discs[1])
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(record.read_text(), str(discs[1]))
            shutil.rmtree(discs[1] / "files")
            result = run()
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("no files folder", result.stderr)

    def test_disc_image_is_unpacked_and_an_old_compiler_passed_over(self):
        """A .rvz is unpacked by the qilin the build makes (into build-game/disc-<game>, kept when unchanged),
        a disc's sys/main.dol stands for its folder, and a too-old clang++ isn't chosen over a new g++."""
        with tempfile.TemporaryDirectory(prefix="rp launcher ") as tmp:
            root = Path(tmp)
            shutil.copyfile(Path(__file__).resolve().parents[2] / "rp.sh", root / "rp.sh")
            tools = root / "tools"
            tools.mkdir()
            disc = root / "source disc"
            (disc / "sys").mkdir(parents=True)
            (disc / "files").mkdir()
            for name in ("main.dol", "fst.bin"):
                (disc / "sys" / name).touch()
            (disc / "sys" / "boot.bin").write_bytes(b"RHAE01")
            scripts = {
                # The build's qilin: "extract <image> --out <folder>" copies the source disc there.
                "cmake": '#!/bin/sh\ncase " $* " in\n'
                         '*" --target qilin "*) printf \'#!/bin/sh\\ncp -R "$FAKE_DISC" "$4"\\n\' > "$2/qilin"; chmod +x "$2/qilin" ;;\n'
                         '*" --build "*) printf \'#!/bin/sh\\nprintf "played:%%s\\\\n" "$1"\\n\' > "$2/wiiplay"; chmod +x "$2/wiiplay" ;;\n'
                         'esac\nexit 0\n',
                "make": "#!/bin/sh\nexit 0\n",
                "dpkg": "#!/bin/sh\nexit 0\n",
                "clang++": '#!/bin/sh\ncase "$1" in --version) echo "clang version 18.1.3";; -dumpversion) echo 18.1.3;; esac\n',
                "g++": '#!/bin/sh\ncase "$1" in --version) echo "g++ (GCC) 14.2.0";; -dumpversion) echo 14;; esac\n',
            }
            for name, text in scripts.items():
                (tools / name).write_text(text)
                (tools / name).chmod(0o755)
            env = {k: v for k, v in os.environ.items() if k not in ("CC", "CXX")}
            env.update(PATH=str(tools) + os.pathsep + env["PATH"], FAKE_DISC=str(disc))
            image = root / "Wii Play.rvz"
            image.write_bytes(b"RVZ\x01")
            def run(*args):
                return subprocess.run(["sh", str(root / "rp.sh"), "play", "build", *map(str, args)],
                                      env=env, capture_output=True, text=True, timeout=30)
            result = run("--disc", image)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertNotIn("with clang++", result.stdout)
            unpacked = root / "build-game" / "disc-wiiplay"
            self.assertTrue((unpacked / "sys" / "main.dol").is_file())
            self.assertEqual((root / "build-game" / "disc-wiiplay.txt").read_text(), str(unpacked))
            os.utime(unpacked / "sys" / "main.dol", (1_000_000_000, 1_000_000_000))
            result = run("--disc", image)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual((unpacked / "sys" / "main.dol").stat().st_mtime, 1_000_000_000,
                             "an unchanged disc was replaced (its newer main.dol would lift the game again)")
            self.assertFalse((root / "build-game" / "disc-wiiplay.new").exists())
            result = run("--disc", disc / "sys" / "main.dol")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual((root / "build-game" / "disc-wiiplay.txt").read_text(), str(disc))


if __name__ == "__main__":
    unittest.main()
