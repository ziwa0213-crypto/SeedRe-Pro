#!/usr/bin/env python3
"""源码交付包范围：孵化中的子产品留在仓库，但不进入源码包。"""
import importlib.util
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "source_package", ROOT / "tools" / "package-source.py")
SOURCE_PACKAGE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(SOURCE_PACKAGE)


class SourcePackageScope(unittest.TestCase):
    def test_unintegrated_experiment_is_not_delivered(self):
        # 用户 2026-12-11 定稿：秒还原/多还原点子产品在 experiments/ 孵化，
        # 保留在主仓库，但源码交付包不包含该目录。
        self.assertTrue(SOURCE_PACKAGE.skipped(
            Path("experiments/restorepoint_lab/README.md")))
        self.assertTrue(SOURCE_PACKAGE.skipped(
            Path("experiments/restorepoint_lab/b_core/transaction.c")))
        self.assertTrue(SOURCE_PACKAGE.skipped(
            Path("experiments/restorepoint_lab/b_guest/runner.c")))

    def test_local_tools_lab_scripts_and_archive_are_not_delivered(self):
        for name in (
                "b-guest.sh", "bcheck.py", "test_bcheck.py",
                "在这里使用codex.bat", "vc140.pdb", "_NUL",
                "tools/debug.pdb", "archive/uwf-20261224/src/app/instant_restore.cpp",
                "lab-baseline-20261210/state.bin"):
            self.assertTrue(SOURCE_PACKAGE.skipped(Path(name)), name)

    def test_legacy_local_repo_path_is_redacted(self):
        data = SOURCE_PACKAGE.source_text(
            Path("docs/example.md"),
            "现场：D:\\Prog\\_Project\\SeedReol1\\用户反馈\\old\\x.zip".encode("utf-8"))
        self.assertIn(b"<legacy-feedback-archive>", data)
        self.assertNotIn(b"SeedReol1", data)
        legacy = SOURCE_PACKAGE.source_text(
            Path("docs/example.md"), "旧仓库 D:\\Prog\\_Project\\SeedReol1\\README.md".encode("utf-8"))
        self.assertIn(b"<legacy-repo>", legacy)
        self.assertNotIn(b"SeedReol1", legacy)

    def test_product_source_and_skin_remain_delivered(self):
        self.assertFalse(SOURCE_PACKAGE.skipped(Path("src/common/version.h")))
        self.assertFalse(SOURCE_PACKAGE.skipped(Path("skin/top-fixed-200.png")))
        self.assertTrue(SOURCE_PACKAGE.skipped(
            Path("docs/41-可靠性整改与易用性计划.md")))
        for name in ("README.md", "README.en.md", "docs/img/gui-home.png", "tools/build-linux.sh"):
            self.assertFalse(SOURCE_PACKAGE.skipped(Path(name)), name)
        for name in (".github/workflows/demo.yml", ".agents/skills/test/SKILL.md",
                     "tools/.env.local", "src/keys/client.pem", "src/../private.txt",
                     "docs/img/unrelated.png", "tools/other/file.pfx", "dist/SeedRecover.exe"):
            self.assertTrue(SOURCE_PACKAGE.skipped(Path(name)), name)
        self.assertFalse(SOURCE_PACKAGE.skipped(Path("tests/test_source_package.py")))
        self.assertFalse(SOURCE_PACKAGE.skipped(
            Path("tools/vmtest/bench_storage.py")))
        self.assertFalse(SOURCE_PACKAGE.skipped(
            Path("tests/test_bench_storage.py")))


if __name__ == "__main__":
    unittest.main()
