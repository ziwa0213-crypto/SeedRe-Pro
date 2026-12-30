#!/usr/bin/env python3
"""Inventory and maintain the long-lived QEMU benchmark workspace.

The tool is deliberately conservative:

* ``report`` is read-only and resolves qcow2/VMDK/VHD backing chains.
* ``trim`` only removes completed leaf overlays under plugin-boot-uefi/runs.
* ``drop`` removes an explicitly named leaf image only after it has a backing
  file, no child images, and a completion/evidence marker in its directory.
* ``pack-overlay`` compresses an inactive leaf overlay in place while retaining
  its backing chain, verifies the logical image with ``qemu-img compare``, and
  then replaces the original.
* ``gzip-raw`` compresses completed raw evidence images to deterministic gzip
  files and records SHA-256 hashes; ``restore-raw`` reverses it on demand.

No command changes files unless ``--apply`` is supplied.
"""

from __future__ import annotations

import argparse
import ctypes
import gzip
import hashlib
import json
import os
from dataclasses import asdict, dataclass, field
from pathlib import Path
import subprocess
import sys
from typing import Iterable


ROOT = Path(__file__).resolve().parents[2]
DEFAULT_BENCH = ROOT / "temp" / "bench"
DEFAULT_QEMU_IMG = Path(r"D:\Prog\ProgIDE\Qemu\bin\qemu-img.exe")
IMAGE_SUFFIXES = {".qcow2", ".vhd", ".vhdx", ".vmdk"}
CHUNK = 8 * 1024 * 1024
RAW_MANIFEST = "raw-archive.json"
RETENTION_MANIFEST = "retention.json"


@dataclass
class ImageNode:
    path: str
    actual_bytes: int
    virtual_bytes: int
    format: str | None = None
    backing: str | None = None
    backing_format: str | None = None
    children: list[str] = field(default_factory=list)
    error: str | None = None

    @property
    def role(self) -> str:
        if self.error:
            return "broken"
        if self.backing and self.children:
            return "parent"
        if self.backing:
            return "leaf"
        if self.children:
            return "base"
        return "standalone"


def _resolved(path: Path) -> Path:
    return Path(os.path.abspath(os.path.normpath(str(path))))


def _key(path: Path) -> str:
    return os.path.normcase(str(_resolved(path)))


def is_under(path: Path, root: Path) -> bool:
    try:
        _resolved(path).relative_to(_resolved(root))
        return True
    except ValueError:
        return False


def retained_images(bench: Path) -> set[str]:
    manifest = _resolved(bench) / RETENTION_MANIFEST
    if not manifest.is_file():
        return set()
    if is_reparse_point(manifest):
        raise RuntimeError(f"retention manifest is a reparse point: {manifest}")
    payload = json.loads(manifest.read_text(encoding="utf-8"))
    rows = payload.get("keep_uncompressed", [])
    if not isinstance(rows, list) or not all(isinstance(row, str) for row in rows):
        raise ValueError("retention.json keep_uncompressed must be a string array")
    result = set()
    for row in rows:
        path = _resolved(bench / row)
        if not is_under(path, bench) or has_reparse_component(path, bench):
            raise ValueError(f"unsafe retained path in {manifest}: {row}")
        result.add(_key(path))
    return result


def is_reparse_point(path: Path) -> bool:
    if os.name == "nt":
        try:
            get_attrs = ctypes.windll.kernel32.GetFileAttributesW
            get_attrs.argtypes = (ctypes.c_wchar_p,)
            get_attrs.restype = ctypes.c_uint32
            attrs = get_attrs(str(path))
        except (AttributeError, OSError):
            return True
        if attrs == 0xFFFFFFFF:
            return False
        return bool(attrs & 0x400)  # FILE_ATTRIBUTE_REPARSE_POINT
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    checker = getattr(path, "is_junction", None)
    if checker is not None:
        try:
            return bool(checker())
        except OSError:
            return True
    return False


def has_reparse_component(path: Path, root: Path) -> bool:
    target = _resolved(path)
    base = _resolved(root)
    if not is_under(target, base):
        return True
    current = target
    while True:
        if is_reparse_point(current):
            return True
        if current == base:
            return False
        current = current.parent


def human_bytes(value: int) -> str:
    amount = float(value)
    for unit in ("B", "KiB", "MiB", "GiB", "TiB"):
        if amount < 1024.0 or unit == "TiB":
            if unit == "B":
                return f"{int(amount)} {unit}"
            return f"{amount:.2f} {unit}"
        amount /= 1024.0
    return f"{value} B"


def sha256_file(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(CHUNK), b""):
            digest.update(block)
    return digest.hexdigest()


def qemu_info(qemu_img: Path, path: Path) -> dict:
    proc = subprocess.run(
        [str(qemu_img), "info", "--output=json", str(path)],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=30,
        check=False,
    )
    if proc.returncode != 0:
        detail = proc.stderr.decode("utf-8", "replace").strip()
        raise RuntimeError(detail or f"qemu-img info failed with {proc.returncode}")
    return json.loads(proc.stdout.decode("utf-8"))


def _backing_path(path: Path, info: dict) -> Path | None:
    raw = info.get("full-backing-filename") or info.get("backing-filename")
    if not raw:
        return None
    backing = Path(str(raw))
    return _resolved(backing if backing.is_absolute() else path.parent / backing)


def scan_images(bench: Path, qemu_img: Path) -> list[ImageNode]:
    images: list[Path] = []
    for directory, dirs, files in os.walk(bench, followlinks=False):
        base = Path(directory)
        dirs[:] = [name for name in dirs if not is_reparse_point(base / name)]
        for name in files:
            path = base / name
            if path.suffix.lower() in IMAGE_SUFFIXES and not is_reparse_point(path):
                images.append(path)

    nodes: dict[str, ImageNode] = {}
    for path in sorted(images, key=lambda p: str(p).lower()):
        try:
            actual = path.stat().st_size
            info = qemu_info(qemu_img, path)
            backing = _backing_path(path, info)
            nodes[_key(path)] = ImageNode(
                path=str(_resolved(path)),
                actual_bytes=int(info.get("actual-size") or actual),
                virtual_bytes=int(info.get("virtual-size") or actual),
                format=info.get("format"),
                backing=str(backing) if backing else None,
                backing_format=info.get("backing-filename-format"),
            )
        except FileNotFoundError:
            # Another lab process may retire an overlay while the report scans.
            continue
        except (OSError, ValueError, RuntimeError, json.JSONDecodeError) as exc:
            actual = path.stat().st_size if path.exists() else 0
            nodes[_key(path)] = ImageNode(
                path=str(_resolved(path)),
                actual_bytes=actual,
                virtual_bytes=actual,
                error=str(exc),
            )

    for node in nodes.values():
        if not node.backing:
            continue
        child_key = _key(Path(node.path))
        parent_key = _key(Path(node.backing))
        parent = nodes.get(parent_key)
        if parent is None:
            node.error = f"backing file is outside the scanned set or missing: {node.backing}"
            continue
        parent.children.append(str(_resolved(Path(node.path))))

    return sorted(nodes.values(), key=lambda item: (-item.actual_bytes, item.path.lower()))


def bench_summary(bench: Path) -> list[dict]:
    rows = []
    if not bench.is_dir():
        return rows
    for child in sorted(bench.iterdir(), key=lambda p: p.name.lower()):
        if not child.is_dir() or is_reparse_point(child):
            continue
        total = 0
        for directory, dirs, files in os.walk(child, followlinks=False):
            base = Path(directory)
            dirs[:] = [name for name in dirs if not is_reparse_point(base / name)]
            for name in files:
                path = base / name
                if not is_reparse_point(path):
                    try:
                        total += path.stat().st_size
                    except OSError:
                        pass
        if total:
            rows.append({"name": child.name, "bytes": total})
    return sorted(rows, key=lambda row: (-row["bytes"], row["name"].lower()))


def report_payload(bench: Path, nodes: list[ImageNode]) -> dict:
    roles: dict[str, int] = {}
    role_bytes: dict[str, int] = {}
    for node in nodes:
        role = node.role
        roles[role] = roles.get(role, 0) + 1
        role_bytes[role] = role_bytes.get(role, 0) + node.actual_bytes
    return {
        "schema": "seedre-bench-storage-report-1",
        "bench": str(_resolved(bench)),
        "benches": bench_summary(bench),
        "roles": roles,
        "role_bytes": role_bytes,
        "images": [asdict(node) | {"role": node.role} for node in nodes],
    }


def print_report(payload: dict, limit: int) -> None:
    print(f"Bench: {payload['bench']}")
    print("\nTop-level labs:")
    for row in payload["benches"][:limit]:
        print(f"  {human_bytes(row['bytes']):>11}  {row['name']}")
    print("\nDisk-image roles (actual virtual-disk bytes):")
    for role in sorted(payload["role_bytes"], key=lambda key: -payload["role_bytes"][key]):
        print(
            f"  {human_bytes(payload['role_bytes'][role]):>11}  "
            f"{payload['roles'][role]:>3}  {role}"
        )
    print("\nLargest disk images:")
    for image in payload["images"][:limit]:
        rel = Path(image["path"]).relative_to(Path(payload["bench"]))
        print(
            f"  {human_bytes(image['actual_bytes']):>11}  {image['role']:<10}  "
            f"children={len(image['children']):<2}  {rel}"
        )


def qemu_processes_running() -> bool:
    if os.name == "nt":
        proc = subprocess.run(
            ["tasklist", "/FO", "CSV", "/NH"],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            timeout=15,
            check=False,
        )
        text = proc.stdout.decode("mbcs", "replace")
        return any('"qemu' in line.lower() for line in text.splitlines())
    proc = subprocess.run(
        ["pgrep", "-af", "qemu"],
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        timeout=15,
        check=False,
    )
    return proc.returncode == 0


def has_evidence_marker(directory: Path) -> bool:
    for name in ("result.json", "summary.json", "timeline.json"):
        if (directory / name).is_file():
            return True
    return any(directory.glob("*.complete.json"))


def _node_map(nodes: Iterable[ImageNode]) -> dict[str, ImageNode]:
    return {_key(Path(node.path)): node for node in nodes}


def trim_candidates(nodes: list[ImageNode], bench: Path, keep: int = 1) -> tuple[list[ImageNode], list[ImageNode]]:
    """Return (candidates, kept) for completed plugin-boot-uefi run overlays."""
    runs = _resolved(bench / "plugin-boot-uefi" / "runs")
    retained = retained_images(bench)
    ranked: list[tuple[float, ImageNode]] = []
    for node in nodes:
        path = _resolved(Path(node.path))
        if not is_under(path, runs):
            continue
        if path.name.lower() != "guest.qcow2" or node.role != "leaf":
            continue
        if not has_evidence_marker(path.parent):
            continue
        if _key(path) in retained:
            continue
        try:
            ranked.append((path.stat().st_mtime, node))
        except OSError:
            continue
    ranked.sort(key=lambda item: (item[0], item[1].path.lower()), reverse=True)
    eligible = [node for _mtime, node in ranked]
    keep = max(0, keep)
    return eligible[keep:], eligible[:keep]


def _require_idle(apply: bool) -> None:
    if apply and qemu_processes_running():
        raise RuntimeError("a QEMU process is running; refuse to change benchmark disks")


def drop_image(path: Path, bench: Path, qemu_img: Path, apply: bool) -> dict:
    path = _resolved(path)
    if not is_under(path, bench) or has_reparse_component(path, bench):
        raise ValueError(f"refusing path outside bench or through reparse point: {path}")
    if _key(path) in retained_images(bench):
        raise ValueError(f"refusing retained hot image: {path}")
    if path.suffix.lower() not in IMAGE_SUFFIXES:
        raise ValueError(f"not a supported disk image: {path}")
    if not path.is_file():
        raise FileNotFoundError(path)
    nodes = scan_images(bench, qemu_img)
    node = _node_map(nodes).get(_key(path))
    if node is None:
        raise RuntimeError(f"image was not indexed: {path}")
    if node.role != "leaf":
        raise ValueError(f"refusing {node.role} image (only leaves with a backing file are removable): {path}")
    if not has_evidence_marker(path.parent):
        raise ValueError(f"no result/summary/timeline/complete/serial marker in {path.parent}")
    _require_idle(apply)
    size = node.actual_bytes
    action = "removed" if apply else "would remove"
    if apply:
        path.unlink()
    print(f"{action}: {path} ({human_bytes(size)})")
    return {"path": str(path), "bytes": size, "action": action}


def _replace_with_backup(source: Path, replacement: Path) -> None:
    # Both files are already on the same NTFS volume.  os.replace uses
    # MoveFileEx(MOVEFILE_REPLACE_EXISTING) on Windows and is atomic for the
    # directory entry, so an interruption leaves either the verified old image
    # or the verified compressed image, never a half-renamed pair.
    replacement.replace(source)


def pack_overlay(path: Path, bench: Path, qemu_img: Path, apply: bool) -> dict:
    path = _resolved(path)
    if (not is_under(path, bench) or has_reparse_component(path, bench)
            or not path.is_file()):
        raise ValueError(f"overlay is missing or outside bench: {path}")
    if _key(path) in retained_images(bench):
        raise ValueError(f"refusing to compress retained hot image: {path}")
    nodes = scan_images(bench, qemu_img)
    node = _node_map(nodes).get(_key(path))
    if node is None or node.role != "leaf":
        raise ValueError(f"only leaf images can be packed: {path}")
    if node.format != "qcow2" or not node.backing:
        raise ValueError(f"only qcow2 overlays with a backing file are supported: {path}")
    _require_idle(apply)
    temp = path.with_name(path.name + ".packing.qcow2")
    if temp.exists():
        raise RuntimeError(f"temporary output already exists: {temp}")
    before = node.actual_bytes
    print(f"pack overlay: {human_bytes(before)}  {path}")
    if not apply:
        print(f"  would convert to compressed qcow2; backing: {node.backing}")
        return {"path": str(path), "before_bytes": before, "action": "would pack"}
    try:
        converted = subprocess.run(
            [
                str(qemu_img),
                "convert",
                "-c",
                "-m",
                "4",
                "-f",
                "qcow2",
                "-O",
                "qcow2",
                "-b",
                str(node.backing),
                "-F",
                node.backing_format or "qcow2",
                str(path),
                str(temp),
            ],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=3600,
            check=False,
        )
        if converted.returncode != 0:
            raise RuntimeError(
                "qemu-img convert failed: "
                + converted.stderr.decode("utf-8", "replace").strip()
            )
        info = qemu_info(qemu_img, temp)
        if info.get("format") != "qcow2":
            raise RuntimeError("compressed output is not qcow2")
        check = subprocess.run(
            [str(qemu_img), "check", str(temp)],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=1800,
            check=False,
        )
        if check.returncode != 0:
            raise RuntimeError("qemu-img check failed on compressed overlay: " + check.stderr.decode("utf-8", "replace"))
        compare = subprocess.run(
            [str(qemu_img), "compare", "-f", "qcow2", "-F", "qcow2", str(path), str(temp)],
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=3600,
            check=False,
        )
        if compare.returncode != 0:
            raise RuntimeError("qemu-img compare failed after compression: " + compare.stdout.decode("utf-8", "replace"))
        after = temp.stat().st_size
        _replace_with_backup(path, temp)
        print(f"  packed: {human_bytes(before)} -> {human_bytes(after)} (saved {human_bytes(max(0, before - after))})")
        return {"path": str(path), "before_bytes": before, "after_bytes": after, "action": "packed"}
    except Exception:
        if temp.exists():
            temp.unlink()
        raise


def _gzip_raw_one(source: Path, apply: bool) -> dict | None:
    if not source.is_file() or source.suffix.lower() != ".raw" or is_reparse_point(source):
        return None
    target = source.with_name(source.name + ".gz")
    if target.exists():
        raise RuntimeError(f"gzip output already exists: {target}")
    before = source.stat().st_size
    if not apply:
        print(f"would gzip: {human_bytes(before):>11}  {source}")
        return {"path": str(source), "bytes": before, "action": "would gzip"}
    temp = source.with_name(source.name + ".gz.tmp")
    digest = hashlib.sha256()
    compressed_digest = hashlib.sha256()
    try:
        with source.open("rb") as src, temp.open("wb") as raw_out:
            with gzip.GzipFile(filename="", mode="wb", fileobj=raw_out, compresslevel=1, mtime=0) as gz:
                for block in iter(lambda: src.read(CHUNK), b""):
                    digest.update(block)
                    gz.write(block)
        with temp.open("rb") as stream:
            for block in iter(lambda: stream.read(CHUNK), b""):
                compressed_digest.update(block)
        # Verify that the compressed stream expands back to the original bytes.
        verify_digest = hashlib.sha256()
        verify_size = 0
        with gzip.open(temp, "rb") as gz:
            for block in iter(lambda: gz.read(CHUNK), b""):
                verify_digest.update(block)
                verify_size += len(block)
        if verify_size != before or verify_digest.hexdigest() != digest.hexdigest():
            raise RuntimeError(f"gzip verification failed: {source}")
        archive_size = temp.stat().st_size
        temp.replace(target)
    except Exception:
        if temp.exists():
            temp.unlink()
        raise
    print(f"gzipped: {human_bytes(before):>11} -> {human_bytes(archive_size):>11}  {source}")
    return {
        "path": str(source),
        "bytes": before,
        "sha256": digest.hexdigest(),
        "archive": str(target),
        "archive_bytes": archive_size,
        "archive_sha256": compressed_digest.hexdigest(),
        "action": "gzipped",
    }


def _write_json_atomic(path: Path, payload: dict) -> None:
    temp = path.with_name(path.name + ".tmp")
    temp.write_text(json.dumps(payload, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    temp.replace(path)


def gzip_raw_directory(directory: Path, bench: Path, apply: bool) -> list[dict]:
    directory = _resolved(directory)
    _require_idle(apply)
    if (not is_under(directory, bench)
            or has_reparse_component(directory, bench)
            or not directory.is_dir()):
        raise ValueError(f"directory is missing or outside bench: {directory}")
    if not has_evidence_marker(directory):
        raise ValueError(f"directory has no completed evidence marker: {directory}")
    retained = retained_images(bench)
    manifest_path = directory / RAW_MANIFEST
    payload = {"schema": "seedre-raw-archive-1", "files": []}
    if manifest_path.is_file():
        payload = json.loads(manifest_path.read_text(encoding="utf-8"))
    existing = {Path(entry["archive"]).name: entry for entry in payload.get("files", [])}
    records = []
    for source in sorted(directory.glob("*.raw"), key=lambda p: p.name.lower()):
        if _key(source) in retained:
            print(f"kept retained hot raw: {source}")
            continue
        target = source.with_name(source.name + ".gz")
        if target.exists():
            entry = existing.get(target.name)
            if not apply:
                print(f"would finish interrupted gzip: {source} -> {target.name}")
                continue
            if not entry or sha256_file(source) != entry.get("sha256"):
                raise RuntimeError(f"interrupted gzip output has no matching receipt: {target}")
            if sha256_file(target) != entry.get("archive_sha256"):
                raise RuntimeError(f"interrupted gzip archive receipt mismatch: {target}")
            source.unlink()
            print(f"finalized interrupted gzip: {source} -> {target}")
            continue
        record = _gzip_raw_one(source, apply)
        if record is not None:
            records.append(record)
            if apply:
                existing[target.name] = {
                    "raw": source.name,
                    "bytes": record["bytes"],
                    "sha256": record["sha256"],
                    "archive": target.name,
                    "archive_bytes": record["archive_bytes"],
                    "archive_sha256": record["archive_sha256"],
                }
                payload["files"] = [existing[name] for name in sorted(existing)]
                try:
                    _write_json_atomic(manifest_path, payload)
                    source.unlink()
                except Exception:
                    # Preserve the source when the receipt cannot be committed.
                    if source.exists() and target.exists():
                        target.unlink()
                    raise
    if apply and records:
        payload["files"] = [existing[name] for name in sorted(existing)]
        _write_json_atomic(manifest_path, payload)
    return records


def restore_raw_directory(directory: Path, bench: Path, apply: bool, remove_archive: bool) -> list[dict]:
    directory = _resolved(directory)
    _require_idle(apply)
    if (not is_under(directory, bench)
            or has_reparse_component(directory, bench)
            or not directory.is_dir()):
        raise ValueError(f"directory is missing or outside bench: {directory}")
    manifest_path = directory / RAW_MANIFEST
    entries: dict[str, dict] = {}
    if manifest_path.is_file():
        payload = json.loads(manifest_path.read_text(encoding="utf-8"))
        entries = {entry["archive"]: entry for entry in payload.get("files", [])}
    records = []
    for archive in sorted(directory.glob("*.raw.gz"), key=lambda p: p.name.lower()):
        raw = directory / archive.name[:-3]
        entry = entries.get(archive.name, {})
        if raw.exists():
            if entry.get("sha256") and sha256_file(raw) != entry["sha256"]:
                raise RuntimeError(f"existing raw file differs from archive receipt: {raw}")
            print(f"already restored: {raw}")
            continue
        if not apply:
            print(f"would restore: {archive} -> {raw.name}")
            records.append({"archive": str(archive), "raw": str(raw), "action": "would restore"})
            continue
        temp = raw.with_name(raw.name + ".restore.tmp")
        digest = hashlib.sha256()
        size = 0
        try:
            with gzip.open(archive, "rb") as gz, temp.open("wb") as out:
                for block in iter(lambda: gz.read(CHUNK), b""):
                    out.write(block)
                    digest.update(block)
                    size += len(block)
            if entry.get("sha256") and (digest.hexdigest() != entry["sha256"] or size != entry.get("bytes")):
                raise RuntimeError(f"restored raw file differs from receipt: {raw}")
            temp.replace(raw)
            print(f"restored: {archive} -> {raw} ({human_bytes(size)})")
            if remove_archive:
                archive.unlink()
        except Exception:
            if temp.exists():
                temp.unlink()
            raise
        records.append({"archive": str(archive), "raw": str(raw), "bytes": size, "action": "restored"})
    return records


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bench", type=Path, default=DEFAULT_BENCH, help="benchmark workspace root")
    parser.add_argument("--qemu-img", type=Path, default=DEFAULT_QEMU_IMG, help="qemu-img executable")
    sub = parser.add_subparsers(dest="command", required=True)

    report = sub.add_parser("report", help="show lab usage and backing-chain roles")
    report.add_argument("--limit", type=int, default=25)
    report.add_argument("--output", type=Path, help="also write the JSON report")

    trim = sub.add_parser("trim", help="remove completed plugin-boot-uefi run overlays except the newest")
    trim.add_argument("--keep", type=int, default=1, help="keep the newest N run overlays")
    trim.add_argument("--apply", action="store_true")

    drop = sub.add_parser("drop", help="remove explicitly named completed leaf overlays")
    drop.add_argument("images", nargs="+", type=Path)
    drop.add_argument("--apply", action="store_true")

    pack = sub.add_parser("pack-overlay", help="compress an inactive qcow2 leaf overlay in place")
    pack.add_argument("image", type=Path)
    pack.add_argument("--apply", action="store_true")

    gzip_raw = sub.add_parser("gzip-raw", help="compress completed raw evidence files")
    gzip_raw.add_argument("directory", type=Path)
    gzip_raw.add_argument("--apply", action="store_true")

    restore_raw = sub.add_parser("restore-raw", help="restore compressed raw evidence files")
    restore_raw.add_argument("directory", type=Path)
    restore_raw.add_argument("--apply", action="store_true")
    restore_raw.add_argument("--remove-archive", action="store_true")
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    bench = _resolved(args.bench)
    qemu_img = _resolved(args.qemu_img)
    try:
        if args.command == "report":
            if not bench.is_dir():
                raise FileNotFoundError(bench)
            nodes = scan_images(bench, qemu_img)
            payload = report_payload(bench, nodes)
            print_report(payload, args.limit)
            if args.output:
                _write_json_atomic(_resolved(args.output), payload)
                print(f"\nwrote JSON report: {args.output}")
            return 0
        if args.command == "trim":
            nodes = scan_images(bench, qemu_img)
            candidates, kept = trim_candidates(nodes, bench, args.keep)
            _require_idle(args.apply)
            print("kept run overlays:")
            for node in kept:
                print(f"  {human_bytes(node.actual_bytes):>11}  {node.path}")
            print("reclaimable run overlays:")
            for node in candidates:
                action = "removed" if args.apply else "would remove"
                if args.apply:
                    try:
                        _resolved(Path(node.path)).unlink()
                    except FileNotFoundError:
                        print(f"  already gone: {node.path}")
                        continue
                print(f"  {action}: {human_bytes(node.actual_bytes):>11}  {node.path}")
            if not candidates:
                print("  (none)")
            return 0
        if args.command == "drop":
            for image in args.images:
                drop_image(image, bench, qemu_img, args.apply)
            return 0
        if args.command == "pack-overlay":
            pack_overlay(args.image, bench, qemu_img, args.apply)
            return 0
        if args.command == "gzip-raw":
            gzip_raw_directory(args.directory, bench, args.apply)
            return 0
        if args.command == "restore-raw":
            restore_raw_directory(args.directory, bench, args.apply, args.remove_archive)
            return 0
        return 2
    except (OSError, ValueError, RuntimeError, subprocess.SubprocessError) as exc:
        print(f"bench_storage: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
