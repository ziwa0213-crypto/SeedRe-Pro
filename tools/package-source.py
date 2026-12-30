#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Build a stand-alone source-only ZIP. No EXE, CI workflow or publishing step."""
from __future__ import annotations

import argparse
import hashlib
import os
import tempfile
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
    "experiments", "lab-baseline-20261210", "temp", "build", "build-x86", "dist", "dist-x86", "用户反馈", "界面设计",
    ".git", ".github", ".claude", "keys", "log", "archive", "out", "outputs", "release", ".vs", ".idea",
}
FILE_SKIP = {
    "ClaudeCode.bat", "在这里使用codex.bat", "SOURCE-PACKAGE-README.txt", "desktop.ini", "restore-task.conf", "restore-task.json",
    "_NUL", "vc140.pdb", "b-guest.sh", "bcheck.py", "test_bcheck.py",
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
    ("D:\\Prog\\_Project\\SeedReol1\\用户反馈\\old", "<legacy-feedback-archive>"),
    ("D:\\Prog\\_Project\\SeedReol1", "<legacy-repo>"),
    ("SeedReol1\\用户反馈\\old", "<legacy-feedback-archive>"),
    ("SeedReol1\\用户反馈", "<legacy-feedback>"),
]
TEXT_EXT = {".md", ".txt", ".cpp", ".h", ".c", ".py", ".ps1", ".sh",
            ".json", ".yml", ".yaml", ".lang", ".inl"}


SOURCE_DIRS = {"src", "tests", "tools", "skin", "lang", "resources", "third_party", "bootfiles"}
ROOT_FILES = {"Makefile", "LICENSE", "NOTICE", "THIRD_PARTY_LICENSES.txt", "README.md",
              "README.en.md", ".gitignore", ".gitattributes", "build-wizard.ps1"}
SCREENSHOTS = {"docs/img/gui-" + n + ".png" for n in ("home", "reinstall", "restore", "backup")}
QUICK = {"src/app/quick_install.cpp", "src/app/quick_install.h", "src/app/quick_plan.h",
         "src/app/quick_media.cpp", "src/disk/quick_disk.cpp", "src/disk/quick_disk.h",
         "src/gui/main_form_quick.cpp", "tests/test_quick_install.py", "tests/test_quick_plan.cpp"}
REQUIRED = ROOT_FILES | SCREENSHOTS | {
    "src/gui/main_win.cpp", "src/common/version.h", "src/tools/restore_boot_main.cpp",
    "src/tools/ea_apply_main.cpp", "tools/portable-pack.py", "tools/gen-bootstrap-resources.py",
    "tests/wizard_preview.cpp", "tests/wizard_preview.manifest", "tests/wizard_preview.rc",
    "src/gui/initdisk_dlg.cpp", "src/gui/initdisk_dlg.h", "tests/test_linux_preview.py",
    "tests/preview_session.h", "tools/linux-preview.py", "skin/confirm.xml", "skin/passwd.xml",
    "lang/en.lang", "resources/SeedRecover.ico", "src/gui/wizard_view.cpp", "src/gui/wizard_paint.cpp",
    "src/gui/ui_skin.cpp", "src/gui/confirm_dlg.cpp", "src/gui/passwd_dlg.cpp",
    "tests/wizard_live.cpp", "bootfiles/vmlinuz-zjrestore", "tools/rescue_base.py",
    "tools/repack-rescue.py", "bootfiles/initramfs-base.cpio.gz", "tests/test_source_inputs.py",
    "tools/build-linux.sh", "tools/linux.mk", "tools/linux-build-files.py", "tools/linux-portable.py",
    "tools/check-linux-pe.py", "tools/check-portable-imports.py", "tools/package-source.py",
    "tools/version.py", "tools/check-versioninfo.py", "tools/gen-versioninfo.py", "tools/check-shell.py",
    "tools/duilib.mk", "skin/main.xml", "src/plugin/package_manager.cpp", "resources/README.txt",
}
BLOCK_DIRS = {".git", ".github", ".claude", ".idea", ".vscode", ".vs", "__pycache__",
              ".venv", ".cache", "node_modules", "keys", "logs", "secrets", ".pytest_cache"}
BLOCK_SUFFIX = {".log", ".log1", ".log2", ".dmp", ".exe", ".zip", ".7z", ".o", ".a", ".d",
                ".obj", ".pdb", ".iso", ".wim", ".swm", ".esd", ".vhd", ".vhdx", ".zje", ".pyc",
                ".key", ".pem", ".p12", ".pfx", ".jks", ".keystore", ".tmp", ".bak", ".swp",
                ".orig", ".rej", ".qcow2", ".raw", ".patch", ".diff"}
SKIP_NAMES = {s.casefold() for s in FILE_SKIP | PRIVATE_DOCS}


def skipped(rel: Path) -> bool:
    parts = rel.parts
    if not parts or rel.is_absolute() or ".." in parts or parts[0] in TOP_SKIP:
        return True
    name = rel.as_posix()
    if parts[0] == "docs":
        return name not in SCREENSHOTS and name not in {"docs", "docs/img"}
    if parts[0] not in SOURCE_DIRS and name not in ROOT_FILES:
        return True
    if name == "bootfiles/initramfs-zjrestore.cpio.gz":
        return True
    if any(part.casefold() in BLOCK_DIRS or part.casefold().startswith(".env")
           or (part.startswith(".") and part not in {".gitignore", ".gitattributes"}) for part in parts):
        return True
    if parts[-1].casefold() in SKIP_NAMES or rel.suffix.lower() in BLOCK_SUFFIX or name.endswith("~"):
        return True
    return any(parts[:len(prefix)] == prefix for prefix in SEGMENT_SKIP)


def source_text(rel: Path, data: bytes) -> bytes:
    if rel.suffix.lower() not in TEXT_EXT:
        return data
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError:
        return data
    for old, new in REDACT:
        text = text.replace(old, new)
    return text.encode("utf-8")


def source_files():
    """Walk only the project inputs. Fail on aliases, unsafe names and special files."""
    def walk(directory):
        for path in sorted(directory.iterdir()):
            rel = path.relative_to(ROOT)
            if skipped(rel):
                continue
            if path.is_symlink() or not path.resolve().is_relative_to(ROOT):
                raise ValueError(f"indirect source path: {rel}")
            if (any(c in '\\:*?"<>|' or ord(c) < 32 for c in path.name)
                    or path.name.endswith((" ", "."))):
                raise ValueError(f"unsafe source path: {rel}")
            if path.is_dir():
                yield from walk(path)
            elif path.is_file():
                yield rel
            else:
                raise ValueError(f"not a regular file: {rel}")
    yield from walk(ROOT)


def contents(rel: Path) -> bytes:
    path = ROOT / rel
    if path.is_symlink() or path.resolve() != path or not path.is_file():
        raise ValueError(f"invalid source file: {rel}")
    return source_text(rel, path.read_bytes())


def source_manifest():
    """Digest the exact bytes to be published; never include private files."""
    from rescue_base import verify_inputs
    from version import check, read_macros
    macros = read_macros()
    if problems := check(macros):
        raise ValueError("; ".join(problems))
    verify_inputs()
    manifest = {}
    folded = set()
    for rel in source_files():
        name = rel.as_posix()
        if name.casefold() in folded:
            raise ValueError(f"duplicate source name: {name}")
        folded.add(name.casefold())
        # Windows batch files may have gained execute bits during extraction.
        executable = rel.suffix.casefold() not in {".bat", ".cmd"} and (ROOT / rel).stat().st_mode & 0o111
        mode = 0o755 if executable else 0o644
        manifest[name] = (hashlib.sha256(contents(rel)).hexdigest(), mode)
    missing = REQUIRED - manifest.keys()
    if missing:
        raise ValueError(f"incomplete source: {sorted(missing)}")
    easy = SOURCE_ROOT == "SeedRe-Easy"
    if any((n in manifest) != easy for n in QUICK) or (macros["SEEDRECOVER_DISPLAY"] == "懒人版") != easy:
        raise ValueError("wrong edition in source")
    return manifest


def verify_archive(path, manifest):
    """Read back the exact membership, prefix, file types, modes, CRC and digests."""
    prefix = SOURCE_ROOT + "/"
    with zipfile.ZipFile(path) as z:
        if len(z.infolist()) != len(manifest) or set(z.namelist()) != {prefix + n for n in manifest}:
            raise ValueError("wrong source ZIP entries or edition")
        for item in z.infolist():
            name = item.filename[len(prefix):]
            digest, mode = manifest[name]
            if (item.external_attr >> 16 != (0o100000 | mode)
                    or hashlib.sha256(z.read(item)).hexdigest() != digest):
                raise ValueError(f"source ZIP mismatch: {name}")


def make_source_zip(version_text: str, out: Path, include_private: bool = False) -> Path:
    from version import derive, read_macros
    if include_private:
        raise ValueError("private files are not supported")
    info = derive(read_macros())
    if info["internal"] != version_text:
        raise ValueError("source/build version mismatch")
    before = source_manifest()
    out.mkdir(parents=True, exist_ok=True)
    dst = out / (Path(info["filename"]).stem + "-源码.zip")
    if dst.exists() or dst.is_symlink():
        raise FileExistsError(dst)
    with tempfile.TemporaryDirectory(dir=out, prefix=".source-") as tmp:
        pending = Path(tmp) / "source.zip"
        with zipfile.ZipFile(pending, "x", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for name, (_, mode) in before.items():
                item = zipfile.ZipInfo(SOURCE_ROOT + "/" + name)
                item.create_system = 3
                item.external_attr = (0o100000 | mode) << 16
                z.writestr(item, contents(Path(name)), compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)
        verify_archive(pending, before)
        if before != source_manifest() or version() != version_text:
            raise RuntimeError("source changed while packaging")
        # The destination is never overwritten, even by concurrent invocations.
        os.link(pending, dst)
    return dst


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--out-dir", type=Path, default=ROOT / "temp/evidence/release")
    ap.add_argument("--version", default="")
    ap.add_argument("--dry-run", action="store_true", help="Check source inputs without creating a ZIP")
    args = ap.parse_args()
    wanted = args.version.strip() or version()
    if args.dry_run:
        if version() != wanted:
            raise ValueError("version mismatch")
        print(f"{SOURCE_ROOT}: {len(source_manifest())} source files checked; no ZIP created")
        return 0
    src = make_source_zip(wanted, args.out_dir)
    print(f"Source-only: {src}  SHA256 {sha(src)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
