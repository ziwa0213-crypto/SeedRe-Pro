"""Exercise native build preparation without compiling or running any product."""
from __future__ import annotations

import importlib.util
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "linux_build_files", ROOT / "tools/linux-build-files.py")
builder = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = builder
SPEC.loader.exec_module(builder)


class LinuxBuildTests(unittest.TestCase):
    def setUp(self):
        scratch = ROOT / "temp/scratch"
        scratch.mkdir(parents=True, exist_ok=True)
        self.tmp = tempfile.TemporaryDirectory(prefix="linux-build-test-", dir=scratch)
        self.addCleanup(self.tmp.cleanup)
        self.base = Path(self.tmp.name)
        self.build = self.base / "build with spaces"

    def fixture_toolchain(self):
        repo = self.base / "fixture repo"
        for relative in ("Makefile", "tools/linux.mk", "tools/duilib.mk"):
            path = repo / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(f"# fixture {relative}\n", encoding="utf-8")
        toolchain = self.base / "toolchain with spaces"
        for triple in ("x86_64-w64-mingw32", "i686-w64-mingw32"):
            for name in ("gcc-posix", "g++-posix", "ar", "windres"):
                path = toolchain / "bin" / f"{triple}-{name}"
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(f"fixture tool {triple}-{name}\n".encode())
            backend = toolchain / "lib/gcc" / triple / "14-posix/cc1plus"
            backend.parent.mkdir(parents=True, exist_ok=True)
            backend.write_bytes(b"fixture compiler backend\n")
        root_patch = patch.object(builder, "ROOT", repo)
        root_patch.start()
        self.addCleanup(root_patch.stop)
        values_patch = patch.dict(os.environ, {"LNX_CONFIG_VALUES": "flags=-O1"})
        values_patch.start()
        self.addCleanup(values_patch.stop)
        return repo, toolchain

    def configure(self, toolchain, arch="x64"):
        builder.configure(self.build, arch, toolchain)
        return self.build / arch / "config.json"

    def pin_mtime(self, path):
        timestamp = 1_600_000_000_000_000_000
        os.utime(path, ns=(timestamp, timestamp))
        return path.stat().st_mtime_ns

    def test_prepare_writes_case_sensitive_alias_targets(self):
        builder.prepare(self.build)
        expected = {
            "GdiPlus.h": "gdiplus.h",
            "ExDisp.h": "exdisp.h",
            "ExDispid.h": "exdispid.h",
            "stdafx.h": "StdAfx.h",
        }
        for name, target in expected.items():
            with self.subTest(name=name):
                text = (self.build / "compat" / name).read_text(encoding="utf-8")
                self.assertEqual(text.splitlines()[-1], f"#include <{target}>")
                self.assertFalse(text.startswith("\ufeff"))

    def test_prepare_unchanged_alias_preserves_mtime(self):
        builder.prepare(self.build)
        paths = list((self.build / "compat").iterdir())
        before = {path: (path.read_bytes(), self.pin_mtime(path)) for path in paths}
        builder.prepare(self.build)
        for path, (content, mtime) in before.items():
            with self.subTest(name=path.name):
                self.assertEqual(path.read_bytes(), content)
                self.assertEqual(path.stat().st_mtime_ns, mtime)

    def test_prepare_repairs_stale_alias(self):
        builder.prepare(self.build)
        alias = self.build / "compat/GdiPlus.h"
        alias.write_text("#include <wrong.h>\n", encoding="utf-8")
        builder.prepare(self.build)
        self.assertIn("#include <gdiplus.h>", alias.read_text(encoding="utf-8"))

    def test_configure_noop_keeps_stamp_content_and_mtime(self):
        _, toolchain = self.fixture_toolchain()
        stamp = self.configure(toolchain)
        before = stamp.read_bytes()
        mtime = self.pin_mtime(stamp)
        self.configure(toolchain)
        self.assertEqual(stamp.read_bytes(), before)
        self.assertEqual(stamp.stat().st_mtime_ns, mtime)
        self.assertFalse(stamp.with_suffix(".tmp").exists())

    def test_configure_flag_change_updates_stamp(self):
        _, toolchain = self.fixture_toolchain()
        stamp = self.configure(toolchain)
        before = stamp.read_bytes()
        mtime = self.pin_mtime(stamp)
        with patch.dict(os.environ, {"LNX_CONFIG_VALUES": "flags=-O2"}):
            self.configure(toolchain)
        self.assertNotEqual(stamp.read_bytes(), before)
        self.assertNotEqual(stamp.stat().st_mtime_ns, mtime)
        self.assertEqual(json.loads(stamp.read_text())["values"], "flags=-O2")

    def test_configure_in_place_tool_change_updates_stamp(self):
        _, toolchain = self.fixture_toolchain()
        stamp = self.configure(toolchain)
        before = stamp.read_bytes()
        mtime = self.pin_mtime(stamp)
        tool = toolchain / "bin/x86_64-w64-mingw32-g++-posix"
        tool.write_bytes(b"replacement compiler\n")
        self.configure(toolchain)
        self.assertNotEqual(stamp.read_bytes(), before)
        self.assertNotEqual(stamp.stat().st_mtime_ns, mtime)

    def test_configure_backend_change_updates_stamp(self):
        _, toolchain = self.fixture_toolchain()
        stamp = self.configure(toolchain)
        before = stamp.read_bytes()
        backend = toolchain / "lib/gcc/x86_64-w64-mingw32/14-posix/cc1plus"
        backend.write_bytes(b"replacement compiler backend\n")
        self.configure(toolchain)
        self.assertNotEqual(stamp.read_bytes(), before)

    def test_configure_makefile_change_updates_stamp(self):
        repo, toolchain = self.fixture_toolchain()
        stamp = self.configure(toolchain)
        before = stamp.read_bytes()
        (repo / "Makefile").write_text("CXXFLAGS = -O3\n", encoding="utf-8")
        self.configure(toolchain)
        self.assertNotEqual(stamp.read_bytes(), before)

    def test_configure_architectures_have_independent_stamps(self):
        _, toolchain = self.fixture_toolchain()
        x64 = self.configure(toolchain, "x64")
        x86 = self.configure(toolchain, "x86")
        self.assertNotEqual(x64, x86)
        self.assertNotEqual(x64.read_bytes(), x86.read_bytes())
        before = x64.read_bytes()
        (toolchain / "bin/i686-w64-mingw32-ar").write_bytes(b"new x86 archiver\n")
        self.configure(toolchain, "x86")
        self.assertEqual(x64.read_bytes(), before)

    def shell_environment(self):
        marker = self.base / "unexpected-tool-execution"
        trap = self.base / "must-not-run"
        trap.write_text(
            '#!/bin/sh\nprintf "unexpected execution\\n" >> "$LINUX_BUILD_TEST_MARKER"\n'
            'exit 97\n', encoding="utf-8")
        trap.chmod(0o755)
        toolchain = self.base / "trap-toolchain"
        (toolchain / "bin").mkdir(parents=True)
        for triple in ("x86_64-w64-mingw32", "i686-w64-mingw32"):
            for name in ("gcc-posix", "g++-posix", "ar", "windres", "objdump"):
                (toolchain / "bin" / f"{triple}-{name}").symlink_to(trap)
        env = os.environ.copy()
        env.update(PYTHON=str(trap), LINUX_TOOLCHAIN=str(toolchain),
                   LINUX_BUILD_TEST_MARKER=str(marker))
        return env, marker

    def check_dry_run(self, *, version="14-posix", minor=2, target="x86_64-w64-mingw32",
                      model="posix", expected_error=None):
        """The plan must enforce the same compiler rules before running make."""
        chain = self.base / "fake MinGW"
        tools = chain / "bin"
        tools.mkdir(parents=True, exist_ok=True)
        header = chain / "plugin/include/bversion.h"
        header.parent.mkdir(parents=True, exist_ok=True)
        if minor is not None:
            header.write_text(f"#define BUILDING_GCC_MAJOR 14\n#define BUILDING_GCC_MINOR {minor}\n"
                              "#define BUILDING_GCC_PATCHLEVEL 0\n", encoding="ascii")
        else:
            header.unlink(missing_ok=True)
        for name in ("gcc-posix", "g++-posix", "ar", "windres", "objdump"):
            program = tools / ("x86_64-w64-mingw32-" + name)
            program.write_text(
                '#!/bin/sh\ncase "$1" in\n'
                f'  -dumpmachine) echo {target} ;;\n'
                f'  -dumpfullversion) echo {version} ;;\n'
                '  -print-file-name=plugin) echo "$LINUX_TOOLCHAIN/plugin" ;;\n'
                f'  -v) echo "Thread model: {model}" >&2 ;;\n'
                '  *) exit 97 ;;\nesac\n', encoding="ascii")
            program.chmod(0o755)
        # No PE is opened in a dry run. Keep this test usable without pefile installed.
        (chain / "pefile.py").touch()
        env = dict(os.environ, LINUX_TOOLCHAIN=str(chain), PYTHON=sys.executable,
                   PYTHONPATH=str(chain))
        proc = subprocess.run(["bash", str(ROOT / "tools/build-linux.sh"), "preview", "--dry-run"],
                              cwd=self.base, env=env, text=True, capture_output=True, timeout=20)
        if expected_error:
            self.assertEqual(proc.returncode, 2, proc.stderr)
            self.assertIn(expected_error, proc.stderr)
            self.assertNotIn("preview: Windows", proc.stdout)
        else:
            self.assertEqual(proc.returncode, 0, proc.stderr)
            self.assertEqual(proc.stdout.count("GCC 14.2.0 ("), 2)
            self.assertIn("preview: Windows x64", proc.stdout)

    def test_dry_run_recognizes_debian_posix_and_numeric_versions(self):
        self.check_dry_run()
        self.check_dry_run(version="14.2.0", minor=None)

    def test_dry_run_rejects_wrong_or_unverifiable_compilers(self):
        self.check_dry_run(minor=1, expected_error="found 14.1.0")
        self.check_dry_run(minor=None, expected_error="Cannot verify GCC")
        self.check_dry_run(version="15-posix", expected_error="found 15-posix")
        self.check_dry_run(target="i686-w64-mingw32", expected_error="Wrong compiler target")
        self.check_dry_run(model="win32", expected_error="Expected GCC POSIX threads")

    def test_invalid_shell_arguments_fail_before_tools_run(self):
        env, marker = self.shell_environment()
        for args in (("--arch", "arm"), ("--jobs", "0"), ("--jobs", "-1"),
                     ("--jobs", "many"), ("--arch",), ("--jobs",),
                     ("--toolchain",), ("--unknown",)):
            with self.subTest(args=args):
                result = subprocess.run(
                    ["/bin/bash", str(ROOT / "tools/build-linux.sh"), *args],
                    cwd=self.base, env=env, capture_output=True, text=True, timeout=10)
                self.assertEqual(result.returncode, 2, result.stdout + result.stderr)
                self.assertFalse(marker.exists(), result.stdout + result.stderr)
                self.assertNotIn("Building Windows", result.stdout)

    def test_help_works_from_another_directory_without_running_tools(self):
        env, marker = self.shell_environment()
        outside = self.base / "outside checkout"
        outside.mkdir()
        result = subprocess.run(
            ["/bin/bash", str(ROOT / "tools/build-linux.sh"), "--help"],
            cwd=outside, env=env, capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("Usage: bash tools/build-linux.sh", result.stdout)
        self.assertFalse(marker.exists())


if __name__ == "__main__":
    unittest.main()
