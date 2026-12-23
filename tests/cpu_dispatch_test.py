"""Run with python tests/cpu_dispatch_test.py <release build directory>."""
import os
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import gamebuild

BUILD = None


class DispatchTest(unittest.TestCase):
    def test_kit_identity(self):
        slow, fast = gamebuild.Kit(2), gamebuild.Kit(3)
        self.assertIn("-march=x86-64-v2", slow.cxxflags)
        self.assertNotIn("-march=x86-64-v3", slow.cxxflags)
        self.assertIn("-DNX_CPU_TIER=2", slow.cxxflags)
        self.assertIn("-march=x86-64-v3", fast.cxxflags)
        self.assertNotEqual(slow.id(), fast.id())

    def test_runtime(self):
        if not BUILD:
            self.skipTest("Pass a build directory to test native dispatch")
        name = "Super3D" if gamebuild.GAME == "super3d" else gamebuild.GAME
        for suffix in ("", "-launcher"):
            exe = BUILD / (name + suffix + (".exe" if gamebuild.WIN else ""))
            if suffix and not exe.exists() and not gamebuild.WIN:
                continue
            for force in ("0", "1"):
                with patch.dict(os.environ, NX_FORCE_V2=force):
                    tier = subprocess.run([exe, "--nx-cpu-tier"], timeout=10).returncode - 100
                    self.assertIn(tier, (2,) if force == "1" else (2, 3))
                    self.assertEqual(gamebuild.Kit().tier, tier)
                    result = subprocess.run([exe, "--nx-runtime-check"], timeout=10)
                    self.assertEqual(result.returncode, 110 + tier)


if __name__ == "__main__":
    if len(sys.argv) > 1:
        BUILD = Path(sys.argv.pop(1)).resolve()
    unittest.main()
