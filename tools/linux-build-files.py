#!/usr/bin/env python3
"""Prepare Linux build headers and copy resources without CMD/PowerShell."""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def configure(build: Path, arch: str, toolchain: Path) -> None:
    triple = "i686-w64-mingw32" if arch == "x86" else "x86_64-w64-mingw32"
    files = [ROOT / name for name in ("Makefile", "tools/linux.mk", "tools/duilib.mk")]
    prefix = toolchain.resolve()
    files.extend(prefix / "bin" / f"{triple}-{name}" for name in
                 ("gcc-posix", "g++-posix", "ar", "windres"))
    # Account for an in-place compiler replacement, not just a changed prefix.
    files.extend(sorted((prefix / "lib/gcc" / triple).glob("*/cc1*")))
    record = {
        "toolchain": str(prefix),
        "values": os.environ.get("LNX_CONFIG_VALUES", ""),
        "files": {str(path): hashlib.sha256(path.read_bytes()).hexdigest()
                  for path in files},
    }
    content = json.dumps(record, sort_keys=True, indent=2) + "\n"
    target = build / arch / "config.json"
    target.parent.mkdir(parents=True, exist_ok=True)
    if not target.exists() or target.read_text(encoding="utf-8") != content:
        pending = target.with_suffix(".tmp")
        pending.write_text(content, encoding="utf-8")
        pending.replace(target)


def prepare(build: Path) -> None:
    compat = build / "compat"
    compat.mkdir(parents=True, exist_ok=True)
    aliases = {name: name.lower() for name in ("GdiPlus.h", "ExDisp.h", "ExDispid.h")}
    aliases["stdafx.h"] = "StdAfx.h"
    for name, target in aliases.items():
        path = compat / name
        content = f"// Header case alias for Linux builds.\n#include <{target}>\n"
        if not path.exists() or path.read_text() != content:
            path.write_text(content, encoding="utf-8")


# Explicit staging list. Never package source templates, local logs or a previous run.
BOOT = ("mbr-boot-code.bin", "ntfs-boot-code.bin", "ntfs-boot-cont.bin",
        "bcd/bios.bcd", "bcd/uefi.bcd", "grldr", "grldr.mbr", "vmlinuz-zjrestore",
        "zjrestore-lite.sh", "zjlog.sh", "zjtarget.sh", "sb/shimx64.efi",
        "sb/grubx64.efi", "sb/grub.cfg")
RESOURCES = ("resources/themes/default/global.xml", "resources/themes/default/main/main.xml",
             "resources/SeedRecover.ico", "lang/en.lang", "LICENSE", "NOTICE", "THIRD_PARTY_LICENSES.txt")
SKIN = ("main.xml", "main-chrome.png", "title-logo.png", "top-100.png", "top-200.png",
        "top-fixed-100.png", "top-fixed-200.png", "top-band.png", "bottom-band.png",
        "instance.xml", "confirm.xml", "passwd.xml")


def assets(build: Path, arch: str) -> dict[str, Path]:
    prefix = "x64/" if arch == "x64" else ""
    wim = ROOT / "third_party/wimlib"
    if arch == "x86":
        wim /= "x86"
    items = {prefix + "libwim-15.dll": wim / "libwim-15.dll"}
    runtime = ROOT / "third_party/ucrt" / arch
    names = re.findall(r'BOOT_FILE\(\d+, L"([^"]+)"\)',
                       (ROOT / "src/tools/portable_runtime_files.inc").read_text(encoding="utf-8"))
    if len(set(names)) != 16:
        raise ValueError("unexpected UCRT resource list")
    items.update({prefix + name: runtime / name for name in names})
    for rel in (*RESOURCES, *("skin/" + n for n in SKIN), *("bootfiles/" + n for n in BOOT)):
        items[rel] = ROOT / rel
    items["README.txt"] = ROOT / "resources/README.txt"
    items["Drivers/README.txt"] = ROOT / "bootfiles/Drivers-README.txt"
    if arch == "x86":
        for stub in ("portable-stub.exe", "portable-stub-gui.exe"):
            items["bootfiles/" + stub] = build / arch / "portable" / stub
    return items


def check_inputs(build: Path, arch: str) -> None:
    from rescue_base import verify_inputs
    verify_inputs()
    arches = ("x64", "x86") if arch == "all" else (arch,)
    pending = {"bootfiles/portable-stub.exe", "bootfiles/portable-stub-gui.exe"}
    expected = {rel: src for cpu in arches for rel, src in assets(build, cpu).items()
                if rel not in pending}
    for rel, source in expected.items():
        if source.is_symlink() or not source.is_file() or not source.resolve().is_relative_to(ROOT):
            raise ValueError(f"missing or indirect input: {rel}")
    from version import read_macros
    runtime_readme(expected["README.txt"].read_text(encoding="utf-8"), read_macros())
    print(f"已核对 {len(expected)} 项资源及救援模板（{arch}）")



def runtime_readme(text: str, macros: dict) -> str:
    """Only the staged user guide changes on a local revision bump."""
    from version import derive
    info = derive(macros)
    upstream = "v" + macros["SEEDRECOVER_UPSTREAM"]
    text = re.sub(r"(?<=releases/tag/)v[0-9.]+", upstream, text)
    if info["display"] != "懒人版":
        text = re.sub(r"(?<=基于 SeedRe )v[0-9.]+", upstream, text)
        text = re.sub(r"v[0-9]+(?:\.[0-9]+){3}-[0-9]+", info["display"], text)
    stem = Path(info["filename"]).stem
    if any(name not in text for name in (stem + ".exe", stem + "-x64.exe")):
        raise ValueError("runtime guide and edition filenames do not match")
    return text


def stage(build: Path, arch: str) -> None:
    from version import read_macros
    dist = build / "dist"
    for rel, source in assets(build, arch).items():
        target = dist / rel
        if not source.is_file() or source.is_symlink() or target.is_symlink():
            raise ValueError(f"missing or indirect asset: {source}")
        target.parent.mkdir(parents=True, exist_ok=True)
        if rel == "README.txt":
            target.write_text(runtime_readme(source.read_text(encoding="utf-8"), read_macros()),
                              encoding="utf-8")
        else:
            shutil.copy2(source, target)
    if arch == "x86":
        ver = read_macros()["SEEDRECOVER_VERSION"]
        (dist / "bootfiles/rescue-build.txt").write_text(ver + "\n", encoding="ascii")
        (dist / "version.json").write_text(json.dumps(
            {"name": "SeedRecover", "version": ver, "arch": "x86+x64"}) + "\n", encoding="utf-8")


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("prepare", "stage", "config", "check"))
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--arch", choices=("x64", "x86", "all"))
    parser.add_argument("--toolchain", type=Path)
    args = parser.parse_args()
    if args.action == "check":
        check_inputs(args.build, args.arch or "all")
    elif args.arch == "all":
        parser.error("choose one architecture")
    elif args.action == "prepare":
        prepare(args.build)
    elif args.action == "config":
        if args.arch is None or args.toolchain is None:
            parser.error("config requires --arch and --toolchain")
        configure(args.build, args.arch, args.toolchain)
    elif args.arch is None:
        parser.error("stage requires --arch")
    else:
        stage(args.build, args.arch)


if __name__ == "__main__":
    main()
