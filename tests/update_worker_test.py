"""Update worker tests without internet, credentials or user files."""
from pathlib import Path
import os
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import app_update as update


class Releases(unittest.TestCase):
    def test_numeric(self):
        refs = "\n".join(f"{'a'*40}\t{update.PREFIX}{v}"
                         for v in ("0.10.0", "0.9.9", "2.0.0-rc", "00.13.1", "99.1.1/run"))
        self.assertEqual(update.latest(refs), ("0.10.0", "a" * 40))
        with self.assertRaisesRegex(update.Failure, "empty"):
            update.latest("f" * 40 + "\trefs/heads/main\n")
        with self.assertRaisesRegex(update.Failure, "empty"):
            update.latest("xyz\t" + update.PREFIX + "2.4.0")

    def test_changelog(self):
        source = "# History\n## 0.30.0\nFuture\n## 0.29.0\n- **New**\n## 0.28.0\n- More\n## 0.27.0\n- Old"
        self.assertEqual(update.notes(source, "0.29.0", "0.27.0"),
                         ["## 0.29.0", "- New", "## 0.28.0", "- More"])
        self.assertEqual(update.notes(source, "0.31.0", "0.27.0"), [])
        self.assertEqual(update.changelog("x", "0.29.0", "0.27.0"), [])
        self.assertEqual(update.changelog("a"*40, "0.27.0", "0.27.0"), [])
        self.assertEqual(len(update.notes("## 0.29.0\n" + "- A\n"*200, "0.29.0", "0.27.0")), update.NOTES_LINES)

    def test_preflight(self):
        with patch.object(update, "check", return_value=("1.0.0", "b"*40)):
            for v in ("0.9.9", "0.9.8"):
                with self.assertRaisesRegex(update.Failure, "invalid"):
                    update.prepare(None, None, "0.9.9", v, "a"*40)
            with self.assertRaisesRegex(update.Failure, "changed"):
                update.prepare(None, None, "0.9.9", "1.0.0", "a"*40)

    def test_timeout(self):
        with tempfile.TemporaryDirectory() as work:
            with self.assertRaisesRegex(update.Failure, "timeout"):
                update.run(["sleep", "10"], work, "building", 0.1)


class Installation(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.old = Path(work.name) / "prefix"
        self.new = Path(work.name) / "stage"
        for folder in (self.old, self.new):
            for name in update.FILES:
                path = folder / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(folder.name)
        (self.old / "settings").write_text("private")

    def verify(self, expected):
        for name in update.FILES:
            self.assertEqual((self.old / name).read_text(), expected)
        self.assertEqual((self.old / "settings").read_text(), "private")
        self.assertFalse(list(self.old.rglob(".ktc-*")))

    def test_success(self):
        update.install(self.new, self.old)
        self.verify("stage")
        self.assertTrue(os.access(self.old / "bin/ktc", os.X_OK))

    def test_rollback(self):
        original = os.replace

        def fail_gui(source, dest):
            if dest.name == "xmg-thermik":
                raise OSError("disk full")
            original(source, dest)

        with patch("os.replace", side_effect=fail_gui):
            with self.assertRaisesRegex(OSError, "disk full"):
                update.install(self.new, self.old)
        self.verify("prefix")

    def test_verify_rollback(self):
        def fail():
            raise update.Failure("mismatch")
        with self.assertRaisesRegex(update.Failure, "mismatch"):
            update.install(self.new, self.old, fail)
        self.verify("prefix")

    def test_incomplete(self):
        (self.new / "bin/ktc").unlink()
        with self.assertRaisesRegex(update.Failure, "staging"):
            update.install(self.new, self.old)
        self.verify("prefix")


if __name__ == "__main__":
    unittest.main()
