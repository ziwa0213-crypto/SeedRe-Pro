"""Offline checks. Never compile or run a Windows binary."""
import importlib.util
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
spec = importlib.util.spec_from_file_location("preview", ROOT / "tools/linux-preview.py")
preview = importlib.util.module_from_spec(spec)
spec.loader.exec_module(preview)


class Preview(unittest.TestCase):
    def test_preview_name_distinguishes_edition_and_architecture(self):
        self.assertEqual(preview.filename("x64"), "SeedRe-Easy-Preview-x64.exe")
        self.assertEqual(preview.filename("x86"), "SeedRe-Easy-Preview-x86.exe")

    def test_resources_are_embedded_and_fail_closed(self):
        preview.preflight()
        assets = {n: (ROOT / path).read_bytes() for n, path in preview.EMBEDDED.items()}
        preview.check_payload(["kernel32.dll"], ["GetModuleHandleW"], assets)
        broken = dict(assets)
        del broken[103]
        for blob in (broken, {**assets, 101: b"stale"}, {**assets, 200: b"extra"}):
            with self.assertRaises(ValueError):
                preview.check_payload([], [], blob)
        for dll in ("winhttp.dll", "libwim-15.dll", "vssapi.dll", "libwinpthread-1.dll"):
            with self.assertRaises(ValueError):
                preview.check_payload([dll], [], assets)
        for call in ("ShellExecuteExW", "CreateProcessW", "ExitWindowsEx", "RegSetValueExW",
                     "SetVolumeMountPointW", "AdjustTokenPrivileges", "CreateServiceA",
                     "ChangeWindowMessageFilterEx", "DragAcceptFiles", "DeviceIoControl",
                     "GetLogicalDrives", "GetVolumeInformationW", "GetOpenFileNameW",
                     "GetSaveFileNameW", "GetDiskFreeSpaceExW"):
            with self.assertRaises(ValueError):
                preview.check_payload([], [call], assets)

    def test_no_release_on_a_failed_check(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "output"
            with patch.object(preview, "checked_binary", side_effect=[b"sample", ValueError("invalid")]):
                with self.assertRaises(ValueError):
                    preview.publish(Path(tmp), "all", out)
            self.assertFalse(out.exists())
            out.mkdir()
            with patch.object(preview, "checked_binary", return_value=b"sample"):
                with self.assertRaises(FileExistsError):
                    preview.publish(Path(tmp), "x64", out)
            self.assertFalse(list(out.iterdir()))

    @unittest.skipUnless(os.name == "posix", "Linux build plan")
    def test_preview_only_links_the_interactive_wizard(self):
        # -n with a nonexistent toolchain: this cannot create an executable.
        env = {k: v for k, v in os.environ.items()
               if k not in {"MAKEFLAGS", "MAKEFILES", "MFLAGS", "GNUMAKEFLAGS"}}
        units = {"tests/wizard_preview.cpp", "src/common/i18n.cpp",
                 "src/gui/ui_skin.cpp", "src/gui/wizard_paint.cpp", "src/gui/wizard_view.cpp",
                 "src/gui/confirm_dlg.cpp", "src/gui/passwd_dlg.cpp", "src/gui/initdisk_dlg.cpp"}
        for cpu in ("x86", "x64"):
            plan = subprocess.check_output(
                ["make", "--no-print-directory", "-n", "-f", "tools/linux.mk", "ARCH="+cpu,
                 "LNX_BUILD=temp/test-preview-plan", "LNX_TOOLCHAIN=/nonexistent", "VERSION=1",
                 "PYTHON="+sys.executable, "linux-preview"], cwd=ROOT, env=env, text=True)
            commands = [shlex.split(line) for line in plan.splitlines()]
            sources = {cmd[cmd.index("-c")+1] for cmd in commands if "-c" in cmd}
            self.assertEqual({name for name in sources if not name.startswith(
                "third_party/duilib-master/DuiLib/")}, units)
            for name in ("libapp.a", "libwim", "WIZARD_CAPTURE", "bootfiles/", "main_form",
                         "portable-stub", "winhttp", "tools/repack-rescue", "SeedRecoverUpdater"):
                self.assertNotIn(name, plan)
            links = [cmd for cmd in commands if "-mwindows" in cmd]
            self.assertEqual(len(links), 1)
            inputs = {Path(token).name for token in links[0] if token.endswith((".o", ".a"))}
            self.assertEqual(inputs, {Path(path).stem+".o" for path in units} |
                             {"libduilib.a", "preview_rc.o"})
            self.assertTrue(links[0][links[0].index("-o")+1].endswith("/"+cpu+"/preview/SeedRe-Demo.exe"))
            self.assertIn("tests/wizard_preview.rc", plan)
            self.assertIn("-DSEEDRE_PREVIEW", plan)


if __name__ == "__main__":
    unittest.main()
