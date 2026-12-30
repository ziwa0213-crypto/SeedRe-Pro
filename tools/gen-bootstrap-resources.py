"""Embed the fixed architecture-matched runtime + worker in the CRT-free portable outer entry."""
from pathlib import Path
import argparse
import re
import struct

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('worker', type=Path)
parser.add_argument('out', type=Path)
parser.add_argument('--arch',choices=['x86','x64'],default='x86')
parser.add_argument('--relative', action='store_true', help='Use project-relative resource paths for windres')
args = parser.parse_args()
files = re.findall(r'BOOT_FILE\((\d+), L"([^"]+)"\)',
                   (ROOT/'src/tools/portable_runtime_files.inc').read_text(encoding='utf-8'))
paths = [(100, args.worker.resolve())] + [(int(i), ROOT/'third_party/ucrt'/args.arch/n) for i, n in files]
if len(files) != 16 or any(not p.is_file() for _, p in paths):
    raise SystemExit('bootstrap: fixed runtime/worker incomplete')
for _, path in paths:
    data = path.read_bytes()
    offset = struct.unpack_from('<I',data,60)[0]
    machine = 0x8664 if args.arch == 'x64' else 0x14c
    if data[:2] != b'MZ' or data[offset:offset+4] != b'PE\0\0' or struct.unpack_from('<H',data,offset+4)[0] != machine:
        raise SystemExit(f'bootstrap: {args.arch} required for {path.name}')
if args.relative:
    paths = [(i, p.relative_to(ROOT)) for i, p in paths]
args.out.parent.mkdir(parents=True, exist_ok=True)
args.out.write_text('\n'.join('%d RCDATA "%s"' % (i, p.as_posix()) for i, p in paths)+'\n', encoding='utf-8')
