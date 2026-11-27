#!/usr/bin/env python3
"""Regression check for staging Linux runtime SONAMEs into a package."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class PackageScriptTest(unittest.TestCase):
    def test_includes_versioned_sdl_runtime(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "tools").mkdir()
            shutil.copy2(ROOT / "tools/package.sh", root / "tools/package.sh")
            build = root / "out/build/linux-amd64-release"
            build.mkdir(parents=True)
            executable = build / "trials_hd"
            executable.write_text("test executable")
            executable.chmod(0o755)
            (build / "librexbase.so").write_text("sdk")
            (build / "libSDL3.so.0").write_text("sdl")
            output = root / "package"
            subprocess.run(["bash", str(root / "tools/package.sh"),
                            "linux-amd64-release", str(output)],
                           check=True, capture_output=True, text=True, env=os.environ.copy())
            self.assertEqual((output / "librexbase.so").read_text(), "sdk")
            self.assertEqual((output / "libSDL3.so.0").read_text(), "sdl")


if __name__ == "__main__":
    unittest.main()
