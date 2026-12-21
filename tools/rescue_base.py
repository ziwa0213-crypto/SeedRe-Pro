"""Keep the upstream Linux rescue input separate from locally compiled files."""
import gzip
import hashlib
from pathlib import Path


BASE = Path(__file__).resolve().parents[1] / "bootfiles/initramfs-base.cpio.gz"
# Upstream 1.0.1.81 newc records, excluding only the Windows boot helper and build stamp.
BASE_SHA256 = "9491ffa1879780f959ba7ea5bdc90dd6dd5ed2f8fd0387589c85fa8ed2aadcbe"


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
    # The two insertion points precede zjfont.psf and zjrestore-lite.sh respectively.
    first, second = 126016, 151760
    return b"".join((template[:first], _regular_file("zj-restore-boot.exe", helper),
                     template[first:second], _regular_file("zjrescue-version", stamp),
                     template[second:]))
