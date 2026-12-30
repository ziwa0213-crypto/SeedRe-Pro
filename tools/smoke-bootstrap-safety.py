"""Actual CRT-free bootstrap: concurrent fresh launch and no reparse traversal."""
import argparse
import os
import shutil
from pathlib import Path
import subprocess
import tempfile
import json
from version import derive,read_macros

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('package', type=Path)
parser.add_argument('--version', required=True)
args = parser.parse_args()
package = args.package.resolve()
meta=derive(read_macros())
if meta["internal"]!=args.version: raise ValueError("wrong build")
label=("SeedRe Standard "+meta["display"]).encode("utf-8")
scratch = ROOT/'temp/scratch'; scratch.mkdir(parents=True, exist_ok=True)


def environment(base):
    program_files = base/'ProgramFiles'
    env = os.environ.copy()
    env.update(SEEDRECOVER_LANG="en", TEMP=str(base), TMP=str(base),
               ProgramW6432=str(program_files), ProgramFiles=str(program_files))
    return env


def placed(base):
    product = base/'SeedRecover'; product.mkdir(parents=True)
    exe = product/'package.exe'; shutil.copyfile(package, exe)
    return exe


def rejected(exe, base):
    p = subprocess.run([str(exe), 'version'], env=environment(base), stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, creationflags=subprocess.CREATE_NO_WINDOW, timeout=30)
    if p.returncode == 0 or label in p.stdout:
        raise RuntimeError('unsafe bootstrap root was accepted')


try:
    with tempfile.TemporaryDirectory(prefix='bootstrap-safety-', dir=scratch) as tmp:
        root = Path(tmp)
        concurrent = root/'concurrent'; concurrent.mkdir()
        concurrent_exe = placed(concurrent)
        procs = [subprocess.Popen([str(concurrent_exe), 'version'], env=environment(concurrent),
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                 creationflags=subprocess.CREATE_NO_WINDOW) for _ in range(2)]
        for p in procs:
            try: out, err = p.communicate(timeout=45)
            except subprocess.TimeoutExpired:
                p.kill(); p.wait(); raise
            if p.returncode or out.strip()!=label:
                raise RuntimeError('concurrent launch failed: %r' % err)
        runtime = concurrent/'SeedRecover'/'Runtime'
        if json.loads((runtime/'app'/'version.json').read_text("utf8"))["version"] != args.version:
            raise RuntimeError("cached internal version mismatch")
        bootstrap = runtime/'bootstrap'
        if bootstrap.exists() and list(bootstrap.iterdir()): raise RuntimeError('owned bootstrap run not cleaned')
        protected = root/'protected'; protected.mkdir()
        marker = protected/'sentinel'; marker.write_bytes(b'unchanged')
        base = root/'junction-root'
        junction_exe = placed(base)
        junction = base/'SeedRecover'/'Runtime'/'bootstrap'
        junction.parent.mkdir(parents=True)
        subprocess.run(['cmd.exe','/d','/c','mklink','/J',str(junction),str(protected)], check=True,
                       capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW)
        try: rejected(junction_exe, base)
        finally: junction.rmdir()  # remove the junction itself, never the target
        if marker.read_bytes() != b'unchanged' or len(list(protected.iterdir())) != 1:
            raise RuntimeError('bootstrap escaped through junction')
        # Windows resolves dot-dot in GetModuleFileNameW before the product root
        # is chosen.  It may therefore run normally, but must never escape into
        # the protected target directory.
        dot_exe = placed(root/'dot-base')
        alias = root/'dot-base'/'..'/'dot-base'/'SeedRecover'/'package.exe'
        subprocess.run([str(alias), 'version'], env=environment(root/'dot-base'),
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                       creationflags=subprocess.CREATE_NO_WINDOW, timeout=30)
        if marker.read_bytes() != b'unchanged' or len(list(protected.iterdir())) != 1:
            raise RuntimeError('bootstrap accepted dot-dot traversal')
        # A single-file exe sitting beside unrelated files must create its own
        # SeedRecover program folder instead of writing Runtime into the
        # user's current folder.
        mixed = root/'mixed-folder'; mixed.mkdir()
        keep = mixed/'keep.txt'; keep.write_bytes(b'keep')
        mixed_exe = mixed/'portable.exe'; shutil.copyfile(package, mixed_exe)
        p = subprocess.run([str(mixed_exe), 'version'],
                           env=environment(mixed),
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           creationflags=subprocess.CREATE_NO_WINDOW, timeout=30)
        if p.returncode or p.stdout.strip() != label:
            raise RuntimeError('mixed-folder launch failed: %r' % p.stderr)
        standard = mixed/'ProgramFiles'/'SeedRecover'
        if not (standard/'Runtime'/'bootstrap').is_dir():
            raise RuntimeError('mixed-folder launch did not create the standard program folder')
        if (mixed/'Runtime').exists() or keep.read_bytes() != b'keep':
            raise RuntimeError('mixed-folder launch wrote into the current folder')
        # A portable file may be launched from a drive root.  Its wrapper must
        # turn C:\ into C:\SeedRecover (not C:\\SeedRecover), create that
        # product folder automatically, and run normally.
        root_drive = root/'root-drive'; root_drive.mkdir()
        letter = None
        for candidate in 'ZYXWVUTSRQPONMLKJIHGFED':
            probe = subprocess.run(
                ['subst.exe', candidate + ':', str(root_drive)],
                capture_output=True, creationflags=subprocess.CREATE_NO_WINDOW)
            if probe.returncode == 0:
                letter = candidate
                break
        if letter is None:
            raise RuntimeError('no free drive letter for drive-root launch smoke')
        try:
            root_exe = Path(letter + ':/package.exe')
            shutil.copyfile(package, root_exe)
            p = subprocess.run([str(root_exe), 'version'], env=environment(root_drive),
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                               creationflags=subprocess.CREATE_NO_WINDOW, timeout=30)
            if p.returncode or p.stdout.strip() != label:
                raise RuntimeError('drive-root launch failed: %r' % p.stderr)
            if not (root_drive/'ProgramFiles'/'SeedRecover'/'Runtime'/'bootstrap').is_dir():
                raise RuntimeError('drive-root launch did not create the standard product folder')
        finally:
            subprocess.run(['subst.exe', letter + ':', '/D'], capture_output=True,
                           creationflags=subprocess.CREATE_NO_WINDOW)
    print('smoke-bootstrap-safety: PASS (drive-root auto-create/fresh concurrency/reparse/dot-dot/owned cleanup)')
except (OSError, RuntimeError, subprocess.SubprocessError) as e:
    print('smoke-bootstrap-safety: FAIL '+str(e)); raise SystemExit(1)
