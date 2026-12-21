#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Build a stand-alone source-only ZIP. No EXE, CI workflow or publishing step."""
from __future__ import annotations

import argparse
import hashlib
import subprocess
import sys
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SOURCE_ROOT = "SeedRe-Standard"


def version() -> str:
    out = subprocess.check_output(
        [sys.executable, str(ROOT / "tools" / "version.py")], cwd=ROOT)
    return out.decode("utf-8", "replace").strip()


def sha(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


# Paths that are not source, private, or generated. Keep the real build source
# and the assets needed to rebuild the rescue layer.
TOP_SKIP = {
    "temp", "build", "build-x86", "dist", "dist-x86", "用户反馈", "界面设计",
    ".git", ".github", ".claude", "keys", "log", "archive", "out", "outputs", "release", ".vs", ".idea",
}
FILE_SKIP = {
    "ClaudeCode.bat", "在这里使用codex.bat", "SOURCE-PACKAGE-README.txt", "desktop.ini", "restore-task.conf", "restore-task.json",
    "latest.json", "SHA256SUMS.txt",
}
SEGMENT_SKIP = {
    ("tools", "vmtest", "base"), ("tools", "vmtest", "dl"),
    ("tools", "vmtest", "logs"), ("tools", "vmtest", "stage"),
    ("tools", "vmtest", "media"), ("tools", "vmtest", "drill-images"),
    ("tests", "crash-out"),
    ("third_party", "duilib-master", "共享Demo"),
    ("third_party", "duilib-master", "bin"),
    ("third_party", "duilib-master", "doc"),
    ("third_party", "duilib-master", "ScrCapture"),
    ("third_party", "duilib-master", "FileTree"),
    ("third_party", "duilib-master", "TestApp1"),
    ("docs", "老旧文档暂存"),
    ("docs", "archive", "graveyard"),
}
PRIVATE_DOCS = {
    "16-客户故障调查（还原后桌面卡死）.md",
    "49-用户冷备份失败根因分析.md",
}

REDACT = [
    ("C:\\Users\\user", "C:\\Users\\<user>"),
    ("user", "user"),
    ("<customer-file>", "<customer-file>"),
    ("<customer-PC>", "<customer-PC>"),
    ("<customer-PC>", "<customer-PC>"),
    ("<machine-SID>", "<machine-SID>"),
]
TEXT_EXT = {".md", ".txt", ".cpp", ".h", ".c", ".py", ".ps1", ".sh",
            ".json", ".yml", ".yaml", ".lang", ".inl"}


def skipped(rel: Path) -> bool:
    parts = rel.parts
    if rel.as_posix() == "bootfiles/initramfs-zjrestore.cpio.gz":
        return True
    if any(part.casefold() in {".git", ".github", "__pycache__"} for part in parts):
        return True
    if not parts or parts[0] in TOP_SKIP:
        return True
    if parts[-1] in FILE_SKIP or parts[-1].endswith(".pyc"):
        return True
    if rel.suffix.lower() in {".log", ".log1", ".log2", ".dmp", ".exe", ".zip", ".7z", ".o",
                               ".obj", ".pdb", ".iso", ".wim", ".esd", ".vhd", ".vhdx", ".zje"} or rel.name == ".env":
        return True
    if "__pycache__" in parts:
        return True
    for i in range(1, min(4, len(parts) + 1)):
        if parts[:i] in SEGMENT_SKIP:
            return True
    if parts[0] == "tools" and len(parts) >= 4 and parts[1] == "vmtest" and \
            parts[2] == "e2e" and parts[-1].lower().endswith((".exe", ".log")):
        return True
    if len(parts) == 1 and parts[0].lower().endswith(".exe"):
        return True
    return False


def source_text(rel: Path, data: bytes) -> bytes:
    if rel.suffix.lower() not in TEXT_EXT:
        return data
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError:
        return data
    if rel.as_posix().startswith("docs/") and rel.name == "README.md":
        lines = []
        for line in text.splitlines(keepends=True):
            if "16-客户故障调查" in line or "49-用户冷备份失败根因分析" in line:
                continue
            if "老旧文档暂存" in line or "archive/graveyard" in line:
                continue
            lines.append(line)
        text = "".join(lines)
    for old, new in REDACT:
        text = text.replace(old, new)
    return text.encode("utf-8")


def make_source_zip(version_text: str, out: Path, include_private: bool) -> Path:
    from rescue_base import load_template
    load_template()
    from version import derive,read_macros
    info = derive(read_macros())
    if info["internal"] != version_text:
        raise ValueError("source/build version mismatch")
    name = Path(info["filename"]).stem + "-源码.zip"
    dst = out / name
    with zipfile.ZipFile(dst, "x", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for path in sorted(ROOT.rglob("*")):
            if not path.is_file():
                continue
            rel = path.relative_to(ROOT)
            if skipped(rel):
                continue
            if not include_private and len(rel.parts) >= 2 and \
                    rel.parts[0] == "docs" and rel.name in PRIVATE_DOCS:
                continue
            data = path.read_bytes()
            data = source_text(rel, data)
            zi = zipfile.ZipInfo.from_file(path, SOURCE_ROOT + "/" + rel.as_posix())
            zi.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(zi, data)
        guide = ROOT / "SOURCE-PACKAGE-README.txt"
        z.writestr(SOURCE_ROOT + "/" + guide.name, guide.read_bytes())
    with zipfile.ZipFile(dst) as z:
        names=z.namelist()
        files={n.removeprefix(SOURCE_ROOT + "/") for n in names}
        if (len(names)!=len(files) or z.testzip() is not None or
                any(not n.startswith(SOURCE_ROOT+"/") for n in names) or
                any(n.lower().endswith(".exe") or n.startswith((".github/",".git/","temp/","build/","dist/"))
                    for n in files)):
            raise RuntimeError("unexpected entry in source ZIP")
        required={"Makefile","LICENSE","README.md","WIZARD.md","build-wizard.ps1",".gitignore",
                  ".gitattributes","src/gui/main_win.cpp","src/common/version.h","tools/portable-pack.py",
                  "tools/gen-bootstrap-resources.py","tests/wizard_live.cpp","bootfiles/vmlinuz-zjrestore",
                  "tools/rescue_base.py","tools/repack-rescue.py","bootfiles/initramfs-base.cpio.gz",
                  "src/tools/restore_boot_main.cpp","src/tools/ea_apply_main.cpp","tests/test_source_inputs.py"}
        if required-files:
            raise RuntimeError(f"source incomplete: {sorted(required-files)}")
        quick = {"src/app/quick_install.cpp", "src/app/quick_install.h", "src/app/quick_plan.h",
                 "src/app/quick_media.cpp", "src/disk/quick_disk.cpp", "src/disk/quick_disk.h",
                 "src/gui/main_form_quick.cpp", "tests/test_quick_install.py", "tests/test_quick_plan.cpp",
                 "docs/img/wizard-quick.png"}
        if any((path in files) != (SOURCE_ROOT=="SeedRe-Easy") for path in quick):
            raise RuntimeError("wrong edition in source")
    return dst


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out-dir",default=str(ROOT/"temp/evidence/release"))
    ap.add_argument("--version",default="")
    args=ap.parse_args()
    out=Path(args.out_dir)
    out.mkdir(parents=True,exist_ok=True)
    src=make_source_zip(args.version.strip() or version(),out,False)
    print(f"Source-only: {src}  SHA256 {sha(src)}")
    return 0


if __name__=="__main__":
    raise SystemExit(main())
