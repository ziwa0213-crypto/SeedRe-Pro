"""Keep the upstream Linux rescue input separate from locally compiled files."""
import gzip
import hashlib
from pathlib import Path


BASE = Path(__file__).resolve().parents[1] / "bootfiles/initramfs-base.cpio.gz"
# Upstream 1.0.2.1 newc records, excluding only the Windows boot helper and build stamp.
BASE_SHA256 = "eee985a5c0990237a05e077a27c57001e2b727f9a2b55d8deaa260ab3b38ccaa"


def load_template():
    raw = gzip.decompress(BASE.read_bytes())
    if hashlib.sha256(raw).hexdigest() != BASE_SHA256:
        raise ValueError("rescue source template does not match the verified upstream records")
    return raw


def _regular_file(name, content):
    """Encode a reproducible root-owned file with the upstream newc metadata."""
    filename = name.encode("ascii") + b"\0"
    fields = (0, 0o100644, 0, 0, 1, 0, len(content), 0, 0, 0, 0, len(filename), 0)
    head = b"070701" + b"".join(b"%08x" % value for value in fields) + filename
    return head + b"\0" * (-len(head) % 4) + content + b"\0" * (-len(content) % 4)


def assemble(template, helper, stamp):
    """Preserve the original order. Offsets refer only to the pinned template above."""
    if hashlib.sha256(template).hexdigest() != BASE_SHA256:
        raise ValueError("unexpected rescue template")
    if not helper or not stamp:
        raise ValueError("missing local helper or version")
    # The two insertion points precede zjbootdispatch.sh and zjrestore-lite.sh respectively.
    first, second = 137508, 193060
    return b"".join((template[:first], _regular_file("zj-restore-boot.exe", helper),
                     template[first:second], _regular_file("zjrescue-version", stamp),
                     template[second:]))


def verify_inputs():
    """Check all original rescue inputs without requiring a locally built helper."""
    import runpy
    root = BASE.parents[1]
    check = runpy.run_path(str(root / "tools/check-shell.py"))
    load_template()
    members = check["_cpio_members"](BASE)
    if check["VERSION_MEMBER"] in members or any(
            name.lower().endswith(".exe") or data.startswith(b"MZ") for name, data in members.items()):
        raise ValueError("unexpected generated record in rescue template")
    for name, rel in check["INITRAMFS_MEMBERS"].items():
        if name == "zj-restore-boot.exe":
            continue
        normalize = bytes if name in check["BINARY_MEMBERS"] else check["_normalize"]
        if name not in members or normalize(members[name]) != normalize((root / rel).read_bytes()):
            raise ValueError(f"rescue input mismatch: {name}")
    return members
