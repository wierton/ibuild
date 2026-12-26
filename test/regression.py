"""Exercise the built tracer with real processes, outside filtered /tmp."""
import json
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
IBUILD = ROOT / "build/ibuild"


class BuildTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="project with spaces ", dir=ROOT / "build")
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)

    def trace(self, *args, status=0, append=False):
        options = ["-a"] if append else []
        result = subprocess.run([IBUILD, "trace", "--no-environ", *options, "--", *args],
                                cwd=self.work, capture_output=True, timeout=20)
        self.assertEqual(result.returncode, status, result.stderr)
        return json.loads((self.work / "compile.json").read_text())

    def test_exit_status(self):
        self.trace("sh", "-c", "exit 37", status=37)
        self.trace("sh", "-c", "kill -TERM $$", status=143, append=True)
        self.trace("sh", "-c", "false; exit 0")
        (self.work / "bad.c").write_text("int x = ;")
        self.trace("gcc", "-c", "bad.c", status=1)


if __name__ == "__main__":
    unittest.main()
