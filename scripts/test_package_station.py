"""Exercise station pack failures without exhausting the filesystem."""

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


if __name__ == "__main__":
    unittest.main()
