#!/usr/bin/env python3
"""Check an isolated wizard before copying it to a new local directory."""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import sys
from pathlib import Path
from xml.etree import ElementTree as ET

from version import derive, read_macros

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("preview_pe", ROOT / "tools/check-linux-pe.py")
pe = importlib.util.module_from_spec(spec)
sys.modules[spec.name] = pe
spec.loader.exec_module(pe)
EMBEDDED = {101: "skin/main.xml", 102: "lang/en.lang", 103: "skin/confirm.xml", 104: "skin/passwd.xml"}
INPUTS = (*EMBEDDED.values(), "resources/SeedRecover.ico", "tests/wizard_preview.manifest",
          "tests/wizard_preview.rc", "tests/wizard_preview.cpp", "tests/preview_session.h",
          "src/gui/ui_skin.cpp", "src/gui/wizard_paint.cpp", "src/gui/wizard_view.cpp",
          "src/common/i18n.cpp", "src/gui/initdisk_dlg.cpp", "src/gui/confirm_dlg.cpp", "src/gui/passwd_dlg.cpp")
FORBIDDEN_DLLS = {"winhttp.dll", "wininet.dll", "libwim-15.dll", "wimgapi.dll", "vssapi.dll",
                  "virtdisk.dll", "urlmon.dll", "bcd.dll", "setupapi.dll", "libwinpthread-1.dll",
                  "libgcc_s_seh-1.dll", "libgcc_s_dw2-1.dll", "libstdc++-6.dll"}
FORBIDDEN_CALLS = ("CreateProcess", "ShellExecute", "WinExec", "InitiateSystemShutdown",
                   "ExitWindowsEx", "SetSystemPowerState", "SetFirmwareEnvironmentVariable",
                   "RegSetValue", "RegCreateKey", "RegDelete", "AdjustTokenPrivileges",
                   "SetVolumeMountPoint", "DeleteVolumeMountPoint", "SetVolumeLabel",
                   "OpenSCManager", "CreateService", "CreateScheduledTask",
                   "ChangeWindowMessageFilter", "DragAcceptFiles", "DeviceIoControl",
                   "GetLogicalDrives", "GetLogicalDriveStrings", "GetVolumeInformation",
                   "GetOpenFileName", "GetSaveFileName", "GetDiskFreeSpace")


def filename(arch: str) -> str:
    return Path(derive(read_macros())["filename"]).stem + f"-预览版-{arch}.exe"


def preflight() -> None:
    for name in INPUTS:
        path = ROOT / name
        if not path.is_file() or path.is_symlink() or not path.resolve().is_relative_to(ROOT):
            raise ValueError("Missing or indirect preview input: " + name)
    for name in EMBEDDED.values():
        if name.endswith(".xml") and ET.parse(ROOT / name).getroot().tag != "Window":
            raise ValueError("Invalid window: " + name)
    if pe.manifest_level((ROOT / "tests/wizard_preview.manifest").read_bytes()) != "asInvoker":
        raise ValueError("Preview cannot request elevation")
    print("已核对预览资源：主界面、确认框、密码框、英文词典、图标、asInvoker。")


def check_payload(imports, calls, resources):
    denied = FORBIDDEN_DLLS.intersection(imports)
    denied.update(name for name in calls if name.startswith(FORBIDDEN_CALLS))
    if denied:
        raise ValueError("Unexpected preview imports: " + ", ".join(sorted(denied)))
    if set(resources) != set(EMBEDDED):
        raise ValueError("Unexpected preview resource IDs")
    for key, name in EMBEDDED.items():
        if resources[key] != (ROOT / name).read_bytes():
            raise ValueError("Missing or stale embedded resource: " + name)


def checked_binary(build: Path, arch: str) -> bytes:
    path = build / arch / "preview/SeedRe-Demo.exe"
    if path.is_symlink() or not path.resolve().is_relative_to(build.resolve()):
        raise ValueError("Unexpected preview path")
    expected = pe.expected_version()
    edition = "Easy" if expected["ProductVersion"] == "懒人版" else "Standard"
    expected.update(ProductName=f"SeedRe {edition} Demo (unofficial)", InternalName="SeedRe-Demo",
                    FileDescription=f"SeedRe {edition} - Sample data only")
    policy = pe.Artifact(path.name, arch, "windows", icon=True, manifest="asInvoker")
    result = pe.check_artifact(path, policy, expected)
    if result["errors"]:
        raise ValueError(f"{path}: " + "; ".join(result["errors"]))
    data = path.read_bytes()
    binary = pe.pefile.PE(data=data)
    try:
        calls = []
        imports = []
        for kind in ("DIRECTORY_ENTRY_IMPORT", "DIRECTORY_ENTRY_DELAY_IMPORT"):
            for module in getattr(binary, kind, []):
                imports.append(module.dll.decode("ascii").lower())
                calls.extend(item.name.decode("ascii") for item in module.imports if item.name)
        resources = {}
        for group in binary.DIRECTORY_ENTRY_RESOURCE.entries:
            if group.id != 10:  # RCDATA
                continue
            for item in group.directory.entries:
                entries = item.directory.entries
                if len(entries) != 1 or item.id in resources:
                    raise ValueError("Ambiguous preview resource")
                meta = entries[0].data.struct
                resources[item.id] = binary.get_data(meta.OffsetToData, meta.Size)
        check_payload(imports, calls, resources)
    finally:
        binary.close()
    return data


def publish(build: Path, arch: str, output: Path) -> None:
    targets = ("x64", "x86") if arch == "all" else (arch,)
    binaries = {filename(cpu): checked_binary(build, cpu) for cpu in targets}
    output.mkdir(parents=True, exist_ok=False)
    sums = []
    for name, data in binaries.items():
        with (output / name).open("xb") as stream:
            stream.write(data)
        sums.append(hashlib.sha256(data).hexdigest() + "  " + name + "\n")
        print("预览程序：" + str(output / name))
    (output / "SHA256SUMS.txt").write_text("".join(sums), encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--arch", choices=("all", "x64", "x86"), required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    preflight()
    if args.output is not None:
        publish(args.build, args.arch, args.output)


if __name__ == "__main__":
    main()
