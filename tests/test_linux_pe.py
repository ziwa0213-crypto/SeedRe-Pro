"""Static PE checks use a locally built helper, when available as a fixture; no EXE is executed."""
from __future__ import annotations

import importlib.util
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("linux_pe", ROOT / "tools/check-linux-pe.py")
checker = importlib.util.module_from_spec(SPEC)
sys.modules[SPEC.name] = checker
SPEC.loader.exec_module(checker)


class LinuxPeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.fixture = ROOT / "temp/scratch/linux-build/dist/bootfiles/zj-ea-apply.exe"
        cls.data = cls.fixture.read_bytes() if cls.fixture.is_file() else None
        cls.policy = next(p for p in checker.artifacts("all")
                          if p.relative_path == "bootfiles/zj-ea-apply.exe")

    def setUp(self):
        if self.data is None and self._testMethodName not in {
                "test_manifest_parser_reads_namespaces_and_rejects_duplicates",
                "test_invalid_pe_reports_failure", "test_architecture_selection_matches_build_layout",
                "test_empty_dist_fails_and_writes_complete_report", "test_edition_version_fields"}:
            self.skipTest("run the x86 Linux build to supply the local helper")
        scratch = ROOT / "temp/scratch"
        scratch.mkdir(parents=True, exist_ok=True)
        self.tmp = tempfile.TemporaryDirectory(prefix="linux-pe-test-", dir=scratch)
        self.addCleanup(self.tmp.cleanup)
        self.path = Path(self.tmp.name) / "zj-ea-apply.exe"

    def check_bytes(self, data):
        self.path.write_bytes(data)
        return checker.check_artifact(self.path, self.policy, checker.expected_version())

    def test_edition_version_fields(self):
        expected = checker.expected_version()
        for field in ("FileVersion", "ProductVersion"):
            self.assertRegex(expected["Numeric" + field], r"^\d+\.\d+\.\d+\.\d+$")
            self.assertRegex(expected[field], r"^v\d+\.\d+\.\d+\.\d+-[1-9]\d*$")

    def test_local_helper_is_read_without_execution(self):
        result = self.check_bytes(self.data)
        self.assertEqual(result["errors"], [])
        self.assertEqual(result["observed"]["architecture"], "x86")
        self.assertEqual(result["observed"]["subsystem"], "console")
        self.assertEqual(result["observed"]["version"]["OriginalFilename"], self.path.name)

    def test_wrong_machine_is_rejected(self):
        data = bytearray(self.data)
        pe_offset = struct.unpack_from("<I", data, 0x3C)[0]
        struct.pack_into("<H", data, pe_offset + 4, 0x8664)
        result = self.check_bytes(data)
        self.assertTrue(any("machine" in e for e in result["errors"]), result)

    def test_wrong_subsystem_is_rejected(self):
        data = bytearray(self.data)
        pe_offset = struct.unpack_from("<I", data, 0x3C)[0]
        struct.pack_into("<H", data, pe_offset + 24 + 68, 2)
        result = self.check_bytes(data)
        self.assertTrue(any("subsystem" in e for e in result["errors"]), result)

    def test_stale_version_strings_are_rejected(self):
        current = checker.expected_version()["ProductVersion"]
        stale = "9" * len(current)
        old = current.encode("utf-16le")
        self.assertIn(old, self.data)
        result = self.check_bytes(self.data.replace(old, stale.encode("utf-16le")))
        self.assertTrue(any("ProductVersion" in e for e in result["errors"]), result)

    def test_original_filename_mismatch_is_rejected(self):
        old = "zj-ea-apply.exe".encode("utf-16le")
        self.assertIn(old, self.data)
        result = self.check_bytes(self.data.replace(old, "xj-ea-apply.exe".encode("utf-16le")))
        self.assertTrue(any("OriginalFilename" in e for e in result["errors"]), result)

    def test_numeric_version_mismatch_is_rejected(self):
        data = bytearray(self.data)
        with checker.pefile.PE(data=self.data) as pe:
            offset = pe.VS_FIXEDFILEINFO[0].get_field_absolute_offset("FileVersionLS")
        original = struct.unpack_from("<I", data, offset)[0]
        struct.pack_into("<I", data, offset, original + 1)
        result = self.check_bytes(data)
        self.assertTrue(any("numeric FileVersion" in e for e in result["errors"]), result)

    def test_missing_version_resource_is_rejected(self):
        data = bytearray(self.data)
        with checker.pefile.PE(data=self.data) as pe:
            entry = next(entry for entry in pe.DIRECTORY_ENTRY_RESOURCE.entries if entry.id == 16)
            offset = entry.struct.get_field_absolute_offset("Name")
        struct.pack_into("<I", data, offset, 10)  # Turn VERSION into ordinary RCDATA.
        result = self.check_bytes(data)
        self.assertTrue(any("VERSIONINFO" in e for e in result["errors"]), result)

    def test_missing_dynamic_libwim_is_rejected(self):
        self.path.write_bytes(self.data)
        policy = checker.Artifact(self.policy.relative_path, "x86", "console", libwim=True)
        result = checker.check_artifact(self.path, policy, checker.expected_version())
        self.assertTrue(any("libwim" in e for e in result["errors"]), result)

    def test_missing_required_icon_is_rejected(self):
        self.path.write_bytes(self.data)
        policy = checker.Artifact(self.policy.relative_path, "x86", "console", icon=True)
        result = checker.check_artifact(self.path, policy, checker.expected_version())
        self.assertTrue(any("icon" in e for e in result["errors"]), result)

    def test_missing_required_manifest_is_rejected(self):
        self.path.write_bytes(self.data)
        policy = checker.Artifact(self.policy.relative_path, "x86", "console",
                                  manifest="asInvoker")
        result = checker.check_artifact(self.path, policy, checker.expected_version())
        self.assertTrue(any("manifest" in e for e in result["errors"]), result)

    def test_manifest_parser_reads_namespaces_and_rejects_duplicates(self):
        valid = b'''<assembly xmlns="urn:schemas-microsoft-com:asm.v1">
          <trustInfo xmlns="urn:schemas-microsoft-com:asm.v3"><security>
          <requestedPrivileges><requestedExecutionLevel level="asInvoker" uiAccess="false"/>
          </requestedPrivileges></security></trustInfo></assembly>'''
        self.assertEqual(checker.manifest_level(valid), "asInvoker")
        with self.assertRaises(ValueError):
            checker.manifest_level(b"<assembly/>")
        with self.assertRaises(ValueError):
            checker.manifest_level(b'''<assembly><requestedExecutionLevel level="asInvoker"/>
              <requestedExecutionLevel level="requireAdministrator"/></assembly>''')

    def test_invalid_pe_reports_failure(self):
        result = self.check_bytes(b"not a PE file")
        self.assertTrue(result["errors"])

    def test_architecture_selection_matches_build_layout(self):
        self.assertEqual(len(checker.artifacts("all")), 12)
        self.assertEqual(len(checker.artifacts("x64")), 3)
        self.assertEqual(len(checker.artifacts("x86")), 9)
        updater = next(p for p in checker.artifacts("all")
                       if p.relative_path == "SeedRecoverUpdater.exe")
        self.assertFalse(updater.version_info)  # Existing updater has no resource input.

    def test_empty_dist_fails_and_writes_complete_report(self):
        report = Path(self.tmp.name) / "report.json"
        process = subprocess.run(
            [sys.executable, "-B", str(ROOT / "tools/check-linux-pe.py"), "--dist", self.tmp.name,
             "--arch", "x64", "--report", str(report)],
            capture_output=True, text=True, check=False)
        self.assertEqual(process.returncode, 1, process.stdout + process.stderr)
        data = json.loads(report.read_text(encoding="utf-8"))
        self.assertEqual(data["status"], "fail")
        self.assertEqual(len(data["artifacts"]), 3)
        self.assertTrue(all(p["errors"] for p in data["artifacts"]))


if __name__ == "__main__":
    unittest.main()
