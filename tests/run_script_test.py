#!/usr/bin/env python3
"""Check native launcher argument compatibility without starting the game."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class RunScriptTest(unittest.TestCase):
    def run_launcher(self, *args):
        with tempfile.TemporaryDirectory() as temp:
            exe = Path(temp) / "trials_hd"
            exe.write_text('#!/bin/sh\nprintf "ARG:%s\\n" "$@"\n')
            exe.chmod(0o755)
            result = subprocess.run(["bash", str(ROOT / "run.sh"), "--bin", str(exe), *args],
                                    capture_output=True, text=True, check=True)
            return [line[4:] for line in result.stdout.splitlines() if line.startswith("ARG:")]

    def test_legacy_vulkan_option_and_default_assets(self):
        args = self.run_launcher("--gpu_plugin=xenos")
        self.assertIn("--gpu.driver=vulkan", args)
        self.assertIn(f"--game_data_root={ROOT / 'assets'}", args)
        self.assertNotIn("--gpu_plugin=xenos", args)

    def test_explicit_new_game_root_is_not_overridden(self):
        args = self.run_launcher("--title.game_root=/tmp/my-game")
        self.assertIn("--title.game_root=/tmp/my-game", args)
        self.assertFalse(any(arg.startswith("--game_data_root=") for arg in args))


if __name__ == "__main__":
    unittest.main()
