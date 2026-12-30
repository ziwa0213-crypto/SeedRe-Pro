#!/usr/bin/env python3
"""Read Linux-built Windows PE files without executing them.

Requires pefile (Debian package python3-pefile). This checks binary metadata;
it does not replace Windows runtime, Explorer, GUI, or restore acceptance.
"""
from __future__ import annotations

import argparse
from dataclasses import asdict, dataclass
import importlib.util
import json
from pathlib import Path
import sys
import xml.etree.ElementTree as ET

try:
    import pefile
except ImportError:
    pefile = None

ROOT = Path(__file__).resolve().parents[1]
MACHINES = {"x86": 0x014C, "x64": 0x8664}
MAGICS = {"x86": 0x010B, "x64": 0x020B}
SUBSYSTEMS = {"console": 3, "windows": 2}


@dataclass(frozen=True)
class Artifact:
    relative_path: str
    architecture: str
    subsystem: str
    libwim: bool = False
    icon: bool = False
    manifest: str = "absent"
    version_info: bool = True


def artifacts(arch: str) -> list[Artifact]:
    """Match the existing Makefile's filenames, resources and fixed-x86 helpers."""
    selected = []
    for item in ("x64", "x86"):
        if arch not in (item, "all"):
            continue
        prefix = "x64/" if item == "x64" else ""
        suffix = "" if item == "x64" else "_x86"
        selected.extend([
            Artifact(f"{prefix}SeedRecover{suffix}.exe", item, "console",
                     libwim=True, manifest="asInvoker"),
            Artifact(f"{prefix}SeedRecoverUI{suffix}.exe", item, "windows",
                     libwim=True, icon=item == "x64", manifest="requireAdministrator"),
            Artifact(f"{prefix}SeedRecoverCheck{suffix}.exe", item, "console", libwim=True),
        ])
    if arch in ("x86", "all"):
        selected.extend([
            Artifact("SeedRecover.exe", "x86", "console", manifest="asInvoker"),
            Artifact("SeedRecoverUI.exe", "x86", "windows", icon=True,
                     manifest="requireAdministrator"),
            Artifact("SeedRecoverCheck.exe", "x86", "console"),
            # The existing updater target has no .rc input. Do not claim it has
            # version metadata or require a product change merely for this check.
            Artifact("SeedRecoverUpdater.exe", "x86", "windows", version_info=False),
            Artifact("bootfiles/zj-ea-apply.exe", "x86", "console"),
            Artifact("bootfiles/zj-restore-boot.exe", "x86", "console"),
        ])
    return selected


def expected_version() -> dict[str, str]:
    """Reuse the Windows check's source-of-truth reader, never its PS launcher."""
    spec = importlib.util.spec_from_file_location(
        "seedre_version_expectations", ROOT / "tools/check-versioninfo.py")
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module.expected()


def manifest_level(data: bytes) -> str:
    root = ET.fromstring(data.rstrip(b"\0"))
    levels = [element for element in root.iter()
              if element.tag.rsplit("}", 1)[-1] == "requestedExecutionLevel"]
    if len(levels) != 1:
        raise ValueError("manifest must contain exactly one requestedExecutionLevel")
    if levels[0].get("uiAccess", "false").lower() != "false":
        raise ValueError("manifest uiAccess must be false")
    level = levels[0].get("level")
    if not level:
        raise ValueError("manifest requestedExecutionLevel is empty")
    return level


def _text(value) -> str:
    return value.decode("utf-8", errors="strict") if isinstance(value, bytes) else str(value)


def _resource_blobs(pe, type_id: int) -> list[bytes]:
    root = getattr(pe, "DIRECTORY_ENTRY_RESOURCE", None)
    if root is None:
        return []
    blobs = []

    def visit(entry):
        directory = getattr(entry, "directory", None)
        if directory is not None:
            for child in directory.entries:
                visit(child)
            return
        data = getattr(entry, "data", None)
        if data is not None:
            value = pe.get_data(data.struct.OffsetToData, data.struct.Size)
            if len(value) != data.struct.Size:
                raise ValueError("truncated resource")
            blobs.append(value)

    for entry in root.entries:
        if entry.id == type_id:
            visit(entry)
    return blobs


def read_pe(path: Path) -> dict:
    if pefile is None:
        raise RuntimeError("pefile is required (Debian package python3-pefile)")
    pe = pefile.PE(str(path), fast_load=False)
    try:
        machine = pe.FILE_HEADER.Machine
        subsystem = pe.OPTIONAL_HEADER.Subsystem
        versions = []
        for group in getattr(pe, "FileInfo", []):
            for item in group:
                if item.Key == b"StringFileInfo":
                    for table in item.StringTable:
                        versions.append({_text(key): _text(value)
                                         for key, value in table.entries.items()})
        fixed_versions = []
        for fixed in getattr(pe, "VS_FIXEDFILEINFO", []):
            fixed_versions.append({
                "FileVersion": [fixed.FileVersionMS >> 16, fixed.FileVersionMS & 0xFFFF,
                                fixed.FileVersionLS >> 16, fixed.FileVersionLS & 0xFFFF],
                "ProductVersion": [fixed.ProductVersionMS >> 16, fixed.ProductVersionMS & 0xFFFF,
                                   fixed.ProductVersionLS >> 16, fixed.ProductVersionLS & 0xFFFF],
            })
        imports = sorted({_text(entry.dll).lower()
                          for entry in getattr(pe, "DIRECTORY_ENTRY_IMPORT", [])})
        return {
            "machine": machine,
            "architecture": next((name for name, value in MACHINES.items()
                                  if machine == value), "unknown"),
            "optional_header_magic": pe.OPTIONAL_HEADER.Magic,
            "subsystem_id": subsystem,
            "subsystem": next((name for name, value in SUBSYSTEMS.items()
                               if subsystem == value), "unknown"),
            "imports": imports,
            "has_group_icon": bool(_resource_blobs(pe, 14)),
            "has_icon_image": bool(_resource_blobs(pe, 3)),
            "manifests": [manifest_level(blob) for blob in _resource_blobs(pe, 24)],
            "version": versions[0] if versions else {},
            "version_tables": versions,
            "fixed_versions": fixed_versions,
        }
    finally:
        pe.close()


def check_artifact(path: Path, policy: Artifact, expected: dict[str, str]) -> dict:
    result = {"path": policy.relative_path, "expected": asdict(policy),
              "observed": {}, "errors": []}
    errors = result["errors"]
    if not path.is_file():
        errors.append("missing file")
        return result
    try:
        observed = read_pe(path)
    except Exception as error:
        # Each malformed PE is an explicit failure; it must not stop reporting
        # the remaining requested files or leave a partial success report.
        errors.append(f"cannot read PE metadata: {error}")
        return result
    result["observed"] = observed
    if observed["machine"] != MACHINES[policy.architecture]:
        errors.append(f"machine 0x{observed['machine']:04x} != {policy.architecture}")
    if observed["optional_header_magic"] != MAGICS[policy.architecture]:
        errors.append(f"optional header is not {policy.architecture}")
    if observed["subsystem_id"] != SUBSYSTEMS[policy.subsystem]:
        errors.append(f"subsystem {observed['subsystem_id']} != {policy.subsystem}")
    has_wim = "libwim-15.dll" in observed["imports"]
    if has_wim != policy.libwim:
        errors.append(f"dynamic libwim-15.dll import {has_wim} != {policy.libwim}")
    has_group = observed["has_group_icon"]
    has_image = observed["has_icon_image"]
    if (policy.icon and not (has_group and has_image)) or (
            not policy.icon and (has_group or has_image)):
        errors.append(f"icon group/image {has_group}/{has_image} != {policy.icon}")
    expected_manifests = [] if policy.manifest == "absent" else [policy.manifest]
    if observed["manifests"] != expected_manifests:
        errors.append(f"manifest levels {observed['manifests']} != {expected_manifests}")
    if policy.version_info:
        if not observed["version_tables"]:
            errors.append("missing VERSIONINFO string table")
        for table in observed["version_tables"]:
            for field, value in expected.items():
                if field.startswith("Numeric"):
                    continue
                if table.get(field, "").strip() != value:
                    errors.append(f"{field}={table.get(field)!r} != {value!r}")
            for field in ("FileDescription", "InternalName"):
                if not table.get(field, "").strip():
                    errors.append(f"{field} is empty")
            if table.get("OriginalFilename", "").strip() != path.name:
                errors.append(f"OriginalFilename={table.get('OriginalFilename')!r} != {path.name!r}")
        if not observed["fixed_versions"]:
            errors.append("missing VS_FIXEDFILEINFO")
        for fixed in observed["fixed_versions"]:
            for field in ("FileVersion", "ProductVersion"):
                numeric = [int(part) for part in expected["Numeric" + field].split(".")]
                if fixed[field] != numeric:
                    errors.append(f"numeric {field} {fixed[field]} != {numeric}")
    return result


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dist", type=Path, default=ROOT / "temp/scratch/linux-build/dist")
    parser.add_argument("--arch", choices=("all", "x64", "x86"), default="all")
    parser.add_argument("--report", type=Path)
    args = parser.parse_args(argv)
    if pefile is None:
        print("check-linux-pe: pefile is required; install python3-pefile or add its "
              "usr/lib/python3/dist-packages to PYTHONPATH", file=sys.stderr)
        return 2
    expected = expected_version()
    results = [check_artifact(args.dist / policy.relative_path, policy, expected)
               for policy in artifacts(args.arch)]
    failures = sum(bool(item["errors"]) for item in results)
    report = {"schema_version": 1, "status": "fail" if failures else "pass",
              "arch": args.arch, "dist": str(args.dist.resolve()),
              "source_version": expected["ProductVersion"], "pefile_version": pefile.__version__,
              "scope": "static PE metadata only; no Windows executable was run",
              "artifacts": results}
    if args.report:
        args.report.parent.mkdir(parents=True, exist_ok=True)
        args.report.write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    for item in results:
        print(f"{'FAIL' if item['errors'] else 'PASS'} {item['path']}")
        for error in item["errors"]:
            print(f"  {error}")
    print(f"check-linux-pe: {'FAIL' if failures else 'PASS'} "
          f"({len(results)} files, {failures} failed; static metadata only)")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
