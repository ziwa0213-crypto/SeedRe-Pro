#!/usr/bin/env python3
"""Focused regression tests for tools/vmtest/bench_storage.py."""

from __future__ import annotations

import importlib.util
import json
import os
from pathlib import Path
import sys
import subprocess
import tempfile
import unittest
from unittest import mock


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("bench_storage", ROOT / "tools" / "vmtest" / "bench_storage.py")
assert SPEC and SPEC.loader
storage = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = storage
SPEC.loader.exec_module(storage)


class BenchStorageTests(unittest.TestCase):
    def test_human_bytes_uses_binary_units(self) -> None:
        self.assertEqual(storage.human_bytes(0), "0 B")
        self.assertEqual(storage.human_bytes(1024), "1.00 KiB")
        self.assertEqual(storage.human_bytes(5 * 1024**2), "5.00 MiB")
        self.assertEqual(storage.human_bytes(8 * 1024**3), "8.00 GiB")

    def test_trim_keeps_newest_completed_leaf_only(self) -> None:
        with tempfile.TemporaryDirectory(dir=ROOT / "temp" / "scratch") as name:
            bench = Path(name)
            runs = bench / "plugin-boot-uefi" / "runs"
            old = runs / "old" / "guest.qcow2"
            new = runs / "new" / "guest.qcow2"
            incomplete = runs / "incomplete" / "guest.qcow2"
            for path in (old, new, incomplete):
                path.parent.mkdir(parents=True)
                path.write_bytes(b"x")
            (old.parent / "timeline.json").write_text("{}", encoding="utf-8")
            (new.parent / "result.json").write_text("{}", encoding="utf-8")
            os.utime(old, (1, 1))
            os.utime(new, (2, 2))
            nodes = [
                storage.ImageNode(str(new), 1, 2, "qcow2", str(bench / "base.qcow2")),
                storage.ImageNode(str(old), 1, 2, "qcow2", str(bench / "base.qcow2")),
                storage.ImageNode(str(incomplete), 1, 2, "qcow2", str(bench / "base.qcow2")),
            ]
            candidates, kept = storage.trim_candidates(nodes, bench, keep=1)
            self.assertEqual([Path(node.path).name for node in kept], ["guest.qcow2"])
            self.assertEqual(Path(kept[0].path), new)
            self.assertEqual({Path(node.path) for node in candidates}, {old})

    def test_gzip_raw_is_reversible_and_checks_hashes(self) -> None:
        with tempfile.TemporaryDirectory(dir=ROOT / "temp" / "scratch") as name:
            bench = Path(name)
            run = bench / "restorepoint-lab" / "vm-demo"
            run.mkdir(parents=True)
            (run / "result.json").write_text("{}", encoding="utf-8")
            raw = run / "state.raw"
            payload = (b"SeedRe" * 4096) + bytes(65536) + bytes(range(256)) * 256
            raw.write_bytes(payload)
            expected = storage.sha256_file(raw)

            records = storage.gzip_raw_directory(run, bench, apply=True)
            self.assertEqual(len(records), 1)
            self.assertFalse(raw.exists())
            archive = run / "state.raw.gz"
            self.assertTrue(archive.is_file())
            manifest = json.loads((run / "raw-archive.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["files"][0]["sha256"], expected)

            restored = storage.restore_raw_directory(run, bench, apply=True, remove_archive=True)
            self.assertEqual(len(restored), 1)
            self.assertEqual(storage.sha256_file(raw), expected)
            self.assertFalse(archive.exists())

    def test_gzip_finishes_interrupted_publish_without_recompressing(self) -> None:
        with tempfile.TemporaryDirectory(dir=ROOT / "temp" / "scratch") as name:
            bench = Path(name)
            run = bench / "restorepoint-lab" / "vm-interrupted"
            run.mkdir(parents=True)
            (run / "result.json").write_text("{}", encoding="utf-8")
            raw = run / "state.raw"
            raw.write_bytes(b"payload" * 1000)
            storage.gzip_raw_directory(run, bench, apply=True)
            # Simulate a host interruption after the receipt was committed but
            # before the original raw file was removed.
            archive = run / "state.raw.gz"
            raw.write_bytes(b"payload" * 1000)
            storage.gzip_raw_directory(run, bench, apply=True)
            self.assertFalse(raw.exists())
            self.assertTrue(archive.is_file())

    def test_serial_only_run_is_not_a_completion_marker(self) -> None:
        with tempfile.TemporaryDirectory(dir=ROOT / "temp" / "scratch") as name:
            run = Path(name)
            (run / "boot.serial").write_text("partial", encoding="utf-8")
            self.assertFalse(storage.has_evidence_marker(run))
            (run / "timeline.json").write_text("{}", encoding="utf-8")
            self.assertTrue(storage.has_evidence_marker(run))

    def test_drop_refuses_a_reparse_component_between_bench_and_leaf(self) -> None:
        with tempfile.TemporaryDirectory(dir=ROOT / "temp" / "scratch") as name:
            bench = Path(name)
            link = bench / "escaped"
            leaf = link / "leaf.qcow2"
            leaf.parent.mkdir(parents=True)
            leaf.write_bytes(b"x")
            with mock.patch.object(
                    storage, "is_reparse_point",
                    side_effect=lambda path: Path(path) == link):
                with self.assertRaisesRegex(ValueError, "reparse point"):
                    storage.drop_image(leaf, bench, storage.DEFAULT_QEMU_IMG, False)

    def test_retention_manifest_protects_hot_images_from_drop(self) -> None:
        with tempfile.TemporaryDirectory(dir=ROOT / "temp" / "scratch") as name:
            bench = Path(name)
            leaf = bench / "hot" / "base.qcow2"
            leaf.parent.mkdir(parents=True)
            leaf.write_bytes(b"x")
            (bench / storage.RETENTION_MANIFEST).write_text(
                json.dumps({"keep_uncompressed": ["hot/base.qcow2"]}),
                encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "retained hot image"):
                storage.drop_image(leaf, bench, storage.DEFAULT_QEMU_IMG, False)

    @unittest.skipUnless(storage.DEFAULT_QEMU_IMG.is_file(),
                         "local qemu-img is unavailable")
    def test_pack_overlay_preserves_guest_visible_data(self) -> None:
        with tempfile.TemporaryDirectory(dir=ROOT / "temp" / "scratch") as name:
            bench = Path(name)
            qemu_img = storage.DEFAULT_QEMU_IMG
            qemu_io = qemu_img.with_name("qemu-io.exe")
            if not qemu_io.is_file():
                self.skipTest("local qemu-io is unavailable")
            base = bench / "base.qcow2"
            leaf = bench / "leaf.qcow2"
            subprocess.run(
                [str(qemu_img), "create", "-f", "qcow2", str(base), "32M"],
                check=True, capture_output=True)
            subprocess.run(
                [str(qemu_img), "create", "-f", "qcow2", "-F", "qcow2",
                 "-b", str(base), str(leaf), "32M"],
                check=True, capture_output=True)
            subprocess.run(
                [str(qemu_io), "-f", "qcow2", "-c",
                 "write -P 0x5a 0 4M", str(leaf)],
                check=True, capture_output=True)
            before = leaf.stat().st_size
            packed = storage.pack_overlay(leaf, bench, qemu_img, apply=True)
            self.assertEqual(packed["action"], "packed")
            self.assertLess(packed["after_bytes"], before)
            info = storage.qemu_info(qemu_img, leaf)
            self.assertEqual(info["format"], "qcow2")
            self.assertTrue(info.get("backing-filename"))
            subprocess.run(
                [str(qemu_io), "-f", "qcow2", "-c",
                 "read -P 0x5a 0 4M", str(leaf)],
                check=True, capture_output=True)


if __name__ == "__main__":
    unittest.main()
