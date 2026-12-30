#!/usr/bin/env python3
"""Write the existing ZJF4/ZJF1 portable format without running Windows code."""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import lzma
from pathlib import Path
import shutil
import struct
import sys
import tempfile

from version import check, derive, read_macros

HEADER = struct.Struct("<4sIQQQ")
FOOTER = struct.Struct("<5s4sQ")
FILTER = dict(id=lzma.FILTER_LZMA1, preset=9, dict_size=1 << 23, lc=4, lp=0, pb=2)
PROPS = struct.pack("<BI", (2 * 5 + 0) * 9 + 4, 1 << 23)
MAX_FILE = 1 << 28
SIZE_LIMIT = 50_000_000


def sibling(name):
    spec = importlib.util.spec_from_file_location(name, Path(__file__).with_name(name + ".py"))
    module = importlib.util.module_from_spec(spec)
    sys.modules[name] = module
    spec.loader.exec_module(module)
    return module


def encode(data):
    # Same 5-byte properties, raw LZMA1 stream with EOS, 8 MiB dictionary as lzma_codec.cpp.
    if len(data) > MAX_FILE:
        raise ValueError("oversized file")
    if len(data) > 6:
        packed = PROPS + lzma.compress(data, format=lzma.FORMAT_RAW, filters=[FILTER])
        if len(packed) < len(data):
            return b"ZJF4", packed
    return b"ZJF1", data


def safe_name(name):
    """Keep the writer within the Windows reader's SafeEntryName limits."""
    if not name or len(name.encode("utf-16le")) > 440:
        return False
    top = name.split("/", 1)[0].casefold()
    if top in {"logs", "restore-task.conf", "restore-task.json", "pending-restore.txt",
               "zjrestore-status.txt", "zjrestore-last.log", "zjrestore-probe.txt",
               ".pending-restore-notice", ".last-rescue-status"} or (
            top.startswith("_seedre") and top.endswith(".log")):
        return False
    for part in name.split("/"):
        base = part.casefold().split(".", 1)[0]
        if (not part or part.endswith((" ", ".")) or part.casefold().startswith(".zj-")
                or base in {"con", "prn", "aux", "nul"}
                or (len(base) == 4 and base[:3] in {"com", "lpt"} and base[3] in "123456789")
                or any(c in '\\:*?"<>|' or ord(c) < 32 for c in part)):
            return False
    return True


def write_records(out, files):
    names = {n.casefold() for n in files}
    if len(names) != len(files) or any(
            parent.as_posix() in names for n in names for parent in Path(n).parents):
        raise ValueError("conflicting portable paths")
    total = 0
    for name, path in sorted(files.items()):
        if path.is_symlink() or not path.is_file() or path.stat().st_size > MAX_FILE:
            raise ValueError(f"invalid input: {name}")
        raw = path.read_bytes()
        total += len(raw)
        if total > 2**31 or len(files) > 8192:
            raise ValueError("portable manifest too large")
        magic, stored = encode(raw)
        key = name.encode("utf-8")
        if not 0 < len(key) <= 4096 or not safe_name(name):
            raise ValueError(f"unsafe entry name: {name}")
        mtime = path.stat().st_mtime_ns // 100 + 116444736000000000
        out.write(HEADER.pack(magic, len(key), len(stored), len(raw), mtime))
        out.write(key)
        out.write(stored)


def verify_records(stream, files):
    # Do not extract any paths. Compare against the staged allowlist and original bytes.
    for name, source in sorted(files.items()):
        record = stream.read(HEADER.size)
        if len(record) != HEADER.size:
            raise ValueError(f"short header: {name}")
        magic, length, stored, raw, _ = HEADER.unpack(record)
        if not 0 < length <= 4096 or stored > MAX_FILE or raw > MAX_FILE:
            raise ValueError(f"invalid sizes: {name}")
        if stream.read(length) != name.encode("utf-8"):
            raise ValueError(f"entry mismatch: {name}")
        data = stream.read(stored)
        if len(data) != stored:
            raise ValueError(f"short entry: {name}")
        if magic == b"ZJF4" and raw and data[:5] == PROPS:
            decoder = lzma.LZMADecompressor(format=lzma.FORMAT_RAW, filters=[FILTER])
            data = decoder.decompress(data[5:], max_length=raw+1)
            if not decoder.eof or decoder.unused_data:
                raise ValueError(f"invalid LZMA stream: {name}")
        elif magic != b"ZJF1":
            raise ValueError(f"unknown entry format: {name}")
        if len(data) != raw or data != source.read_bytes():
            raise ValueError(f"contents differ: {name}")


def inputs(build, pe, stage):
    dist = build / "dist"
    names = {entry.relative_path for entry in pe.artifacts("all")}
    for arch in ("x86", "x64"):
        names.update(stage.assets(build, arch))
    names.update({"bootfiles/initramfs-zjrestore.cpio.gz", "bootfiles/rescue-build.txt", "version.json"})
    for path in dist.rglob("*"):
        if path.is_symlink() or (not path.is_dir() and path.relative_to(dist).as_posix() not in names):
            raise ValueError(f"unexpected build output: {path}")
    return {n: dist / n for n in names}


def verify_package(path, stub, files):
    if path.stat().st_size >= SIZE_LIMIT:
        raise ValueError(f"{path.name} exceeds the upstream 50 MB limit")
    with path.open("rb") as stream:
        prefix = stub.read_bytes()
        if stream.read(len(prefix)) != prefix:
            raise ValueError(f"wrong startup image: {path.name}")
        verify_records(stream, files)
        if stream.read() != FOOTER.pack(b"ZJEND", b"ZJFT", len(prefix)):
            raise ValueError(f"bad portable footer: {path.name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    meta = read_macros()
    if check(meta):
        raise ValueError(check(meta))
    info = derive(meta)
    pe = sibling("check-linux-pe")
    files = inputs(args.build, pe, sibling("linux-build-files"))
    if (json.loads(files["version.json"].read_text())["version"] != info["internal"] or
            files["bootfiles/rescue-build.txt"].read_text().strip() != info["internal"]):
        raise ValueError("staged versions differ")
    if args.output.exists():
        raise FileExistsError(f"choose an unused output directory: {args.output}")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output.parent, prefix=".single-") as work:
        records = Path(work) / "entries"
        ready = Path(work) / "ready"
        ready.mkdir()
        sums = []
        with records.open("xb") as stream:
            write_records(stream, files)
        for arch in ("x86", "x64"):
            stub = args.build / arch / "portable/portable-stub-gui.exe"
            policy = pe.Artifact(stub.name, arch, "windows", icon=True, manifest="requireAdministrator")
            result = pe.check_artifact(stub, policy, pe.expected_version())
            if result["errors"]:
                raise ValueError(f"{arch}: {result['errors']}")
            stem = Path(info["filename"]).stem
            out = ready / (stem + ("-x64" if arch == "x64" else "") + ".exe")
            with out.open("xb") as stream, records.open("rb") as entries:
                stream.write(stub.read_bytes())
                shutil.copyfileobj(entries, stream)
                stream.write(FOOTER.pack(b"ZJEND", b"ZJFT", stub.stat().st_size))
            verify_package(out, stub, files)
            with out.open("rb") as stream:
                sums.append(f"{hashlib.file_digest(stream, 'sha256').hexdigest()}  {out.name}\n")
            print(f"{arch}  {out.name}  {out.stat().st_size:,} bytes  {len(files)} files verified")
        (ready / "SHA256SUMS.txt").write_text("".join(sums), encoding="utf-8")
        ready.rename(args.output)


if __name__ == "__main__":
    main()
