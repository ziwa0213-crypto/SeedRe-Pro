"""Verify a local single-file build and its independent source-only archive."""
from pathlib import Path
import argparse
import hashlib
import importlib.util
import struct
import zipfile
import runpy

from version import derive, read_macros

ROOT=Path(__file__).resolve().parents[1]


def check(condition, reason):
    if not condition:
        raise SystemExit("Local release verification failed: "+reason)


def sha(filename):
    with filename.open("rb") as fd:
        return hashlib.file_digest(fd,"sha256").hexdigest()


def gui_payload(path, expected_machine, stub):
    b=path.read_bytes()
    check(12<len(b)<50_000_000 and b[:2]==b"MZ",f"size or signature of {path}")
    pe=struct.unpack_from("<I",b,60)[0]
    check(b[pe:pe+4]==b"PE\0\0","not a Windows executable")
    check(struct.unpack_from("<H",b,pe+4)[0]==expected_machine,"wrong EXE architecture")
    opt=pe+24
    check(struct.unpack_from("<H",b,opt+68)[0]==2,"not a GUI EXE")
    check(b[-12:-8]==b"ZJFT","portable footer missing")
    start=struct.unpack_from("<Q",b,len(b)-8)[0]
    check(0<start<len(b)-17 and b[:start]==stub.read_bytes(),"different outer program")
    check(b[start:start+4] in (b"ZJF1",b"ZJF2",b"ZJF3",b"ZJF4"),"manifest missing")
    check(b[-17:-12]==b"ZJEND","manifest end missing")
    return hashlib.sha256(b[start:-12]).hexdigest()


def main():
    ap=argparse.ArgumentParser()
    ap.add_argument("directory",type=Path)
    args=ap.parse_args()
    out=args.directory.resolve(strict=True)
    info=derive(read_macros())
    exe=out/info["filename"]
    x64=out/info["filename_x64"]
    archive=out/info["source_filename"]
    for file in [exe,x64,archive]:
        check(file.is_file(),str(file)+" missing")
    check(sha(exe)==sha(ROOT/"dist/SeedRecover-Portable.exe"),"x86 compatibility copy")
    check(sha(x64)==sha(ROOT/"build/SeedRecover-Portable-x64.exe"),"native x64 copy")
    one=gui_payload(exe,0x014c,ROOT/"build/portable_stub_gui.exe")
    two=gui_payload(x64,0x8664,ROOT/"build/portable_x64_gui.exe")
    check(one==two,"launchers contain different payloads")
    vi_spec=importlib.util.spec_from_file_location("vi", ROOT/"tools/check-versioninfo.py")
    vi=importlib.util.module_from_spec(vi_spec)
    vi_spec.loader.exec_module(vi)
    errors=vi.check([exe,x64],strict_name=False)
    check(not errors,str(errors))
    package = runpy.run_path(str(ROOT / "tools/package-source.py"))
    package["verify_archive"](archive, package["source_manifest"]())
    with zipfile.ZipFile(archive) as z:
        entries=z.namelist()
        check(len(set(entries))==len(entries),"duplicate member")
        check(SOURCE_ROOT+"/bootfiles/initramfs-base.cpio.gz" in entries, "missing rescue source")
        check(SOURCE_ROOT+"/bootfiles/initramfs-zjrestore.cpio.gz" not in entries, "built archive in source")
        for n in entries:
            p=Path(n)
            check(not p.is_absolute() and len(p.parts)>1 and ".." not in p.parts,"unsafe path")
            check(p.parts[0]==SOURCE_ROOT,"incorrect source directory")
            check(p.suffix.lower() not in {".exe",".zip",".o",".log",".pdb",".obj"},"binary artifact in source")
            check(not set(p.parts[1:]).intersection({".git",".github","__pycache__"}),"repository metadata in ZIP")
            check(p.parts[1] not in {"build","build-x86","dist","temp","out","outputs"},"local output in ZIP")
            local=ROOT.joinpath(*p.parts[1:])
            check(local.resolve().is_relative_to(ROOT) and local.is_file(),n+" missing")
            check(z.read(n)==package["contents"](local.relative_to(ROOT)),n+" differs from tested input")
        check((SOURCE_ROOT+"/src/app/quick_install.cpp" in entries)==(SOURCE_ROOT=="SeedRe-Easy"),
              "wrong edition")
    print(f"Local release: PASS ({len(entries)} source entries, same payload x86/x64, independent single files)")
    for f in (exe,x64,archive):
        print(sha(f)," ",f.name)


if __name__=="__main__":
    SOURCE_ROOT="SeedRe-Standard"
    main()
