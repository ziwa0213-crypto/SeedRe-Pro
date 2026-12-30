#!/usr/bin/env python3
"""Create manifest.sig for a SeedRecover plugin package with OpenSSL CMS."""

import argparse
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


DOMAIN = b"seedre-plugin-package-v1"


def fail(message):
    raise SystemExit("sign-plugin-package: " + message)


def is_link(path):
    return path.is_symlink() or (hasattr(path, "is_junction") and path.is_junction())


def package_content_sha256(root):
    members = []
    for item in root.rglob("*"):
        if is_link(item):
            fail("package contains a link or reparse point: %s" % item)
        if not item.is_file():
            continue
        relative = item.relative_to(root)
        if relative.as_posix().lower() == "manifest.sig":
            continue
        members.append((relative, item))
    members.sort(key=lambda pair: str(pair[0]).replace("/", "\\").encode("utf-16-be"))
    digest = hashlib.sha256()
    for relative, item in members:
        digest.update(relative.as_posix().encode("utf-8"))
        digest.update(b"\0")
        with item.open("rb") as stream:
            for chunk in iter(lambda: stream.read(1024 * 1024), b""):
                digest.update(chunk)
        digest.update(b"\0")
    return digest.hexdigest()


def run(command, cwd):
    completed = subprocess.run(command, cwd=str(cwd), stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE)
    if completed.returncode != 0:
        detail = completed.stderr.decode("utf-8", "replace").strip()
        fail("OpenSSL failed: " + (detail or str(completed.returncode)))
    return completed.stdout


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", required=True, type=Path,
                        help="plugin package directory containing manifest.json")
    parser.add_argument("--cert", required=True, type=Path,
                        help="publisher X.509 certificate (PEM or DER)")
    parser.add_argument("--key", required=True, type=Path,
                        help="publisher private key; never copied or logged")
    parser.add_argument("--openssl", default="openssl", help="OpenSSL executable")
    args = parser.parse_args()

    root = args.package.resolve()
    cert = args.cert.resolve()
    key = args.key.resolve()
    if not root.is_dir() or is_link(root):
        fail("package is not a plain directory")
    manifest = root / "manifest.json"
    if not manifest.is_file() or is_link(manifest):
        fail("manifest.json is missing or not a plain file")
    if not cert.is_file() or not key.is_file():
        fail("certificate or private key file is missing")
    openssl = shutil.which(args.openssl) or args.openssl

    content_digest = package_content_sha256(root)
    envelope = DOMAIN + b"\0" + manifest.read_bytes() + b"\0" + content_digest.encode("ascii")
    repository = Path(__file__).resolve().parents[1]
    scratch = repository / "temp" / "scratch"
    scratch.mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(prefix="plugin-sign-", dir=str(scratch)))
    publish = root / "manifest.sig.tmp"
    try:
        envelope_path = work / "envelope.bin"
        signature_path = work / "manifest.sig"
        verified_path = work / "verified.bin"
        envelope_path.write_bytes(envelope)
        run([openssl, "cms", "-sign", "-binary", "-in", str(envelope_path),
             "-signer", str(cert), "-inkey", str(key), "-outform", "DER",
             "-out", str(signature_path)], work)
        run([openssl, "cms", "-verify", "-binary", "-inform", "DER",
             "-in", str(signature_path), "-content", str(envelope_path),
             "-noverify", "-out", str(verified_path)], work)
        if verified_path.read_bytes() != envelope:
            fail("OpenSSL verification output differs from the signed envelope")
        cert_der = run([openssl, "x509", "-in", str(cert), "-outform", "DER"], work)
        with publish.open("wb") as stream:
            stream.write(signature_path.read_bytes())
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(publish, root / "manifest.sig")
        print("content_sha256=" + content_digest)
        print("signer_sha256=" + hashlib.sha256(cert_der).hexdigest())
        print("signature=" + str(root / "manifest.sig"))
    finally:
        if publish.exists():
            publish.unlink()
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
