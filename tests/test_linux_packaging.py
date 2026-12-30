"""In-memory records and small temporary text inputs only; no Windows build."""
import hashlib
import io
import lzma
from pathlib import Path
import random
import struct
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import importlib.util
import version


def tool(name):
    spec = importlib.util.spec_from_file_location(name, ROOT / "tools" / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


portable = tool("linux-portable")
source = tool("package-source")
builder = tool("linux-build-files")


class PortableFormat(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.files = {}
        for name, data in [("empty", b""), ("folder/随机", random.Random(1).randbytes(256)),
                           ("目录/重复.txt", "芥子还原".encode() * 500)]:
            path = self.root / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data)
            self.files[name] = path
        buffer = io.BytesIO()
        portable.write_records(buffer, self.files)
        self.raw = buffer.getvalue()

    def test_reader_format(self):
        stream = io.BytesIO(self.raw)
        for i, (name, path) in enumerate(sorted(self.files.items())):
            magic, n, size, raw, ticks = struct.unpack("<4sIQQQ", stream.read(32))
            self.assertEqual(stream.read(n).decode("utf-8"), name)
            self.assertEqual(raw, path.stat().st_size)
            self.assertEqual(ticks, 116444736000000000 + path.stat().st_mtime_ns // 100)
            data = stream.read(size)
            if i < 2:
                self.assertEqual(magic, b"ZJF1")
            else:
                self.assertEqual(magic, b"ZJF4")
                self.assertEqual(data[:5], b"\x5e\x00\x00\x80\x00")
                # The legacy .lzma reader also requires a complete EOS marker.
                data = lzma.decompress(data[:5] + b"\xff" * 8 + data[5:], format=lzma.FORMAT_ALONE)
            self.assertEqual(data, path.read_bytes())
        self.assertEqual(stream.read(), b"")

    def test_footer_and_originals(self):
        stub, item = self.root / "text", self.root / "container"
        stub.write_bytes(b"test")
        body = b"test" + self.raw + b"ZJENDZJFT" + struct.pack("<Q", 4)
        item.write_bytes(body)
        portable.verify_package(item, stub, self.files)
        for invalid in (body[1:], body[:-1], body + b"extra", body[:-8] + bytes(8)):
            item.write_bytes(invalid)
            with self.assertRaises(ValueError):
                portable.verify_package(item, stub, self.files)
        item.write_bytes(body)
        self.files["empty"].write_bytes(b"changed")
        with self.assertRaises(ValueError):
            portable.verify_package(item, stub, self.files)

    def test_rejects_corruption(self):
        for bad in (b"", self.raw[:30], self.raw[:-1], b"BAD!" + self.raw[4:],
                    self.raw.replace(b"empty", b"other"), self.raw[:-1] + bytes([self.raw[-1] ^ 1])):
            with self.assertRaises((ValueError, lzma.LZMAError)):
                portable.verify_records(io.BytesIO(bad), self.files)

    def test_names_windows_cannot_extract(self):
        for names in (("../tmp",), ("foo", "Foo"), ("bar", "BAR/x"), ("nul.txt",),
                      ("dir/Con",), ("AUX",), ("logs/run",), ("a\\b",), ("a" * 221,)):
            with self.assertRaises(ValueError):
                portable.write_records(io.BytesIO(), {n: self.files["empty"] for n in names})

    def test_staged_guide_tracks_edition(self):
        macros = version.bump_macros(version.read_macros())
        guide = builder.runtime_readme((ROOT / "resources/README.txt").read_text(encoding="utf-8"), macros)
        info = version.derive(macros)
        self.assertIn(info["filename"], guide)
        self.assertIn(Path(info["filename"]).stem + "-x64.exe", guide)
        if source.SOURCE_ROOT == "SeedRe-Easy":
            self.assertNotRegex(guide.split("先做准备")[0], r"\d+\.\d+\.\d+\.\d+")
        else:
            self.assertIn(info["display"], guide.splitlines()[0])


class SourceArchive(unittest.TestCase):
    def test_source_integrity_and_edition(self):
        name = "tools/入口.sh"
        data = b"example text"
        manifest = {name: (hashlib.sha256(data).hexdigest(), 0o755)}

        def fixture(prefix=source.SOURCE_ROOT, content=data, mode=0o100755, extra=False):
            buffer = io.BytesIO()
            with zipfile.ZipFile(buffer, "w") as z:
                entry = zipfile.ZipInfo(prefix + "/" + name)
                entry.create_system = 3
                entry.external_attr = mode << 16
                z.writestr(entry, content)
                if extra:
                    z.writestr(prefix + "/private", "example")
            buffer.seek(0)
            return buffer
        source.verify_archive(fixture(), manifest)
        for bad in (fixture(prefix="Other"), fixture(content=b"other"), fixture(mode=0o100644),
                    fixture(mode=0o120755), fixture(extra=True)):
            with self.assertRaises(ValueError):
                source.verify_archive(bad, manifest)


if __name__ == "__main__":
    unittest.main()
