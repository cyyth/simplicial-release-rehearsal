"""Exercise station package replacement and failure handling."""

import errno
import io
import os
import random
import stat
import tempfile
import unittest
import zipfile
from contextlib import ExitStack, redirect_stderr
from pathlib import Path
from unittest.mock import patch

import package_station


class FailingOutput:
    def __init__(self, stream, failure):
        self.stream = stream
        self.failure = failure

    def __getattr__(self, name):
        return getattr(self.stream, name)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def write(self, data):
        if self.failure == "write" and self.stream.tell() + len(data) > 4096:
            remaining = max(0, 4096 - self.stream.tell())
            self.stream.write(data[:remaining])
            raise OSError(errno.ENOSPC, "injected partial write")
        return self.stream.write(data)

    def close(self):
        self.stream.close()
        if self.failure == "close":
            raise OSError(errno.ENOSPC, "injected close failure")


class StationPackTest(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        root = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        self.station = root / "station"
        self.station.mkdir()
        self.dest = root / "unpacked"
        (self.station / "station.toml").write_text('[station]\nname = "test"\nlanguage = "python"\n', encoding="utf-8")
        self.archive = root / "packages" / "test.pst"
        stack.enter_context(redirect_stderr(io.StringIO()))
        result = package_station.cmd_pack(self.station, self.archive)
        self.assertTrue(result["ok"], result)
        self.original = self.archive.read_bytes()
        self.source = random.Random(0).randbytes(64 * 1024)
        (self.station / "source.bin").write_bytes(self.source)

    def check_failed_repack(self, failure, message):
        real_open = io.open

        def open_with_failure(path, mode, *args, **kwargs):
            stream = real_open(path, mode, *args, **kwargs)
            if mode[0] in "wx" and Path(path).parent == self.archive.parent:
                return FailingOutput(stream, failure)
            return stream

        with patch("io.open", side_effect=open_with_failure):
            result = package_station.cmd_pack(self.station, self.archive)

        self.assertFalse(result["ok"], result)
        self.assertIn(str(self.archive), result["error"])
        self.assertIn(message, result["error"])
        self.assertEqual(self.archive.read_bytes(), self.original)
        self.assertEqual(list(self.archive.parent.iterdir()), [self.archive])

    def test_partial_write_preserves_archive(self):
        self.check_failed_repack("write", "injected partial write")

    def test_close_failure_preserves_archive(self):
        self.check_failed_repack("close", "injected close failure")

    @unittest.skipUnless(os.name == "posix", "requires POSIX modes")
    def test_read_only_archive_is_refused(self):
        self.archive.chmod(0o444)
        result = package_station.cmd_pack(self.station, self.archive)

        self.assertFalse(result["ok"], result)
        self.assertIn("test.pst is read-only", result["error"])
        self.assertEqual(self.archive.read_bytes(), self.original)
        self.assertEqual(list(self.archive.parent.iterdir()), [self.archive])

    @unittest.skipUnless(os.name == "posix", "requires POSIX modes")
    def test_repack_replaces_archive_and_keeps_mode(self):
        self.archive.chmod(0o664)
        result = package_station.cmd_pack(self.station, self.archive)

        self.assertTrue(result["ok"], result)
        self.assertNotEqual(self.archive.read_bytes(), self.original)
        self.assertEqual(result["sha256"], package_station.sha256_file(self.archive))
        self.assertEqual(stat.S_IMODE(self.archive.stat().st_mode), 0o664)
        self.assertEqual(list(self.archive.parent.iterdir()), [self.archive])
        with zipfile.ZipFile(self.archive) as archive:
            self.assertIsNone(archive.testzip())
            self.assertEqual(archive.read("source.bin"), self.source)

    @unittest.skipUnless(os.name == "posix", "requires a POSIX umask")
    def test_new_archive_obeys_umask(self):
        new_archive = self.archive.with_name("new.pst")
        mask = os.umask(0o027)
        try:
            result = package_station.cmd_pack(self.station, new_archive)
        finally:
            os.umask(mask)

        self.assertTrue(result["ok"], result)
        self.assertEqual(stat.S_IMODE(new_archive.stat().st_mode), 0o640)

    def unpack(self):
        return package_station.cmd_unpack(self.archive, self.dest, verify=True)

    def repack(self):
        result = package_station.cmd_pack(self.station, self.archive)
        self.assertTrue(result["ok"], result)

    def unpacked_contents(self):
        return {
            path.relative_to(self.dest): (stat.S_IMODE(path.stat().st_mode), path.read_bytes() if path.is_file() else None)
            for path in [self.dest, *self.dest.rglob("*")]
        }

    @unittest.skipUnless(os.name == "posix", "requires POSIX modes")
    def test_unpack_refuses_omitted_read_only_files(self):
        root = self.dest.parent
        for index, name in enumerate(("calibration.txt", "settings/calibration.txt")):
            with self.subTest(path=name):
                self.dest = root / f"unpacked-{index}"
                self.archive.write_bytes(self.original)
                self.assertTrue(self.unpack()["ok"])
                self.repack()
                calibration = self.dest / name
                calibration.parent.mkdir(exist_ok=True)
                calibration.write_bytes(b"offset = 12345678\n")
                calibration.chmod(0o444)
                before = self.unpacked_contents()

                result = self.unpack()

                self.assertFalse(result["ok"], result)
                self.assertIn(f"{name} is read-only", result["error"])
                self.assertEqual(self.unpacked_contents(), before)
                self.assertFalse(list(self.dest.parent.glob(f".{self.dest.name}.*-*")))

    @unittest.skipUnless(os.name == "posix", "requires POSIX modes")
    def test_unpack_removes_omitted_writable_files(self):
        self.assertTrue(self.unpack()["ok"])
        stale = self.dest / "calibration.txt"
        stale.touch()
        stale.chmod(0o644)
        manifest = self.dest / "station.toml"
        manifest.chmod(0o664)
        build = self.dest / "build"
        build.mkdir()
        cached = build / "cached"
        cached.write_bytes(b"build cache")
        cached.chmod(0o444)
        self.repack()

        result = self.unpack()

        self.assertTrue(result["ok"], result)
        self.assertFalse(stale.exists())
        self.assertEqual((self.dest / "source.bin").read_bytes(), self.source)
        self.assertEqual(stat.S_IMODE(manifest.stat().st_mode), 0o664)
        self.assertEqual(cached.read_bytes(), b"build cache")
        self.assertEqual(stat.S_IMODE(cached.stat().st_mode), 0o444)

    @unittest.skipUnless(os.name == "posix", "requires POSIX links and modes")
    def test_unpack_does_not_follow_links_in_destination(self):
        self.assertTrue(self.unpack()["ok"])
        outside = self.dest.parent / "outside"
        outside.mkdir()
        calibration = outside / "calibration.txt"
        calibration.write_text("outside", encoding="utf-8")
        calibration.chmod(0o444)
        (self.dest / "linked").symlink_to(outside, target_is_directory=True)
        (self.dest / "local.txt").symlink_to(calibration)
        (self.station / "linked").mkdir()
        (self.station / "linked" / calibration.name).write_text("inside", encoding="utf-8")
        self.repack()

        result = self.unpack()

        self.assertTrue(result["ok"], result)
        self.assertFalse((self.dest / "linked").is_symlink())
        self.assertFalse((self.dest / "local.txt").is_symlink())
        self.assertEqual((self.dest / "linked" / calibration.name).read_text(encoding="utf-8"), "inside")
        self.assertEqual(calibration.read_text(encoding="utf-8"), "outside")
        self.assertEqual(stat.S_IMODE(calibration.stat().st_mode), 0o444)


if __name__ == "__main__":
    unittest.main()
