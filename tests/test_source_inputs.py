"""Static source checks. Never execute the Windows programs under test."""
from pathlib import Path
import runpy
import sys

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "tools"))
from rescue_base import BASE, assemble, load_template, verify_inputs

package = runpy.run_path(str(root / "tools/package-source.py"))
shell = runpy.run_path(str(root / "tools/check-shell.py"))
members = verify_inputs()
for name, data in members.items():
    if name.lower().endswith(".exe") or data.startswith(b"MZ") or name == shell["VERSION_MEMBER"]:
        raise SystemExit(f"Generated member in rescue source: {name}")
for name in ("init", "zjfont.psf", "zjrestore-lite.sh"):
    if name not in members:
        raise SystemExit(f"Missing rescue input: {name}")
for name in ("bootfiles/zj-restore-boot.exe", "bootfiles/zj-ea-apply.exe",
             "bootfiles/initramfs-zjrestore.cpio.gz", ".github/workflows/publish.yml",
             "temp/result.txt", "build/x.o", "dist/test.dll", "backup.zip"):
    if not package["skipped"](Path(name)):
        raise SystemExit(f"Local output could enter the source ZIP: {name}")
if package["skipped"](BASE.relative_to(root)):
    raise SystemExit("Missing source template")
template = load_template()
dummy = assemble(template, b"test-helper", b"test-build\n")
if dummy.count(b"test-helper") != 1 or dummy.count(b"test-build\n") != 1:
    raise SystemExit("Failed to insert local build data")
try:
    assemble(template[:-1], b"test-helper", b"test-build\n")
except ValueError:
    pass
else:
    raise SystemExit("Corrupted base was accepted")
print("test_source_inputs: PASS (EXE-free rescue input, local outputs ignored)")
