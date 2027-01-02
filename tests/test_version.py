#!/usr/bin/env python3
"""Check the public edition label separately from the machine build ID."""
import importlib.util
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
_spec = importlib.util.spec_from_file_location("zjversion", ROOT / "tools" / "version.py")
v = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(v)

_checks = 0
_fails = 0


def check(cond, msg):
    global _checks, _fails
    _checks += 1
    if not cond:
        _fails += 1
        print("  [FAIL] " + msg)


def eq(a, b, msg):
    check(a == b, "%s -> %r != %r" % (msg, a, b))


def macros(major, minor, patch, build, rc=0):
    return {
        "SEEDRECOVER_MAJOR": major,
        "SEEDRECOVER_MINOR": minor,
        "SEEDRECOVER_PATCH": patch,
        "SEEDRECOVER_BUILD": build,
        "SEEDRECOVER_RC": rc,
        "SEEDRECOVER_VERSION": "%d.%d.%d.%d" % (major, minor, patch, build),
        "SEEDRECOVER_DISPLAY": "",
    }


# Internal build numbers protect the boot protocol. Display labels are independent.
m=macros(1,0,1,85)
m.update(SEEDRECOVER_UPSTREAM="1.0.1.81",SEEDRECOVER_REVISION=1)
d=v.derive(m)
eq(d['internal'],'1.0.1.85','internal build kept')
eq(d['display'],'v1.0.1.81-1','formal upstream revision')
eq(d['filename'],'SeedRe-Pro.exe','formal executable')
eq(d['filename_x64'],'SeedRe-Pro-x64.exe','native x64 executable')
eq(d['source_filename'],'SeedRe-Pro-Source.zip','source archive')
m['SEEDRECOVER_REVISION']=11
eq(v.derive(m)['display'],'v1.0.1.81-11','multi-digit upstream revision')
m['SEEDRECOVER_UPSTREAM']='1.2.3.4'
eq(v.derive(m)['display'],'v1.2.3.4-11','another upstream')

for key in ('filename', 'filename_x64', 'source_filename'):
    eq(v.derive(m)[key], d[key], 'stable name after version change: '+key)

eq(v.derive(dict(m,SEEDRECOVER_RC=5))['display'],v.derive(m)['display'],'no upstream channel in product title')
for bad_revision in (0,-1):
    bad=dict(m,SEEDRECOVER_REVISION=bad_revision)
    check(bool(v.check(bad)), "invalid revision rejected")
check(bool(v.check(dict(m,SEEDRECOVER_UPSTREAM="1/2/3/4"))),"invalid upstream rejected")

# ---- 一致性校验 ----
good = macros(1, 0, 1, 0, rc=5)
good["SEEDRECOVER_VERSION"] = "1.0.1.0"
good.update(SEEDRECOVER_UPSTREAM="1.0.1.81",SEEDRECOVER_REVISION=1)
good["SEEDRECOVER_DISPLAY"] = v.derive(good)["display"]
eq(v.check(good), [], "current version passes check")

bad = dict(good)
bad["SEEDRECOVER_DISPLAY"] = "1.0 RC4"
check(len(v.check(bad)) > 0, "display mismatch must fail")

bad = dict(good)
bad["SEEDRECOVER_BUILD"] = 100
bad["SEEDRECOVER_VERSION"] = "1.0.1.100"
check(len(v.check(bad)) > 0, "build > 99 must fail")

bad = dict(good)
bad["SEEDRECOVER_RC"] = 100
check(len(v.check(bad)) > 0, "rc > 99 must fail")

rolled = v.bump_macros(dict(good, SEEDRECOVER_BUILD=99))
eq(v.derive(rolled)["internal"], "1.0.2.0", "carry at 99")
eq(rolled["SEEDRECOVER_RC"], 0, "reset RC on carry")
eq(rolled["SEEDRECOVER_REVISION"], 2, "edition revision after bump")
eq(good["SEEDRECOVER_BUILD"], 0, "original not mutated")
eq(v.check(v.read_macros()), [], "edition metadata consistent")

# ---- 读写往返（临时文件）----
with tempfile.TemporaryDirectory() as td:
    p = Path(td) / "version.h"
    p.write_text(
        "#pragma once\n"
        "#define SEEDRECOVER_MAJOR 1\n"
        "#define SEEDRECOVER_MINOR 0\n"
        "#define SEEDRECOVER_PATCH 1\n"
        "#define SEEDRECOVER_BUILD 0\n"
        "#define SEEDRECOVER_RC 5\n"
        '#define SEEDRECOVER_UPSTREAM "1.0.1.81"\n'
        "#define SEEDRECOVER_REVISION 1\n"
        '#define SEEDRECOVER_VERSION "1.0.1.0"\n'
        '#define SEEDRECOVER_DISPLAY "1.0 RC5"\n',
        encoding="utf-8", newline="\n")
    m = v.read_macros(p)
    eq(m["SEEDRECOVER_BUILD"], 0, "read_macros build")
    m["SEEDRECOVER_BUILD"] = 1
    v.write_macros(m, p)
    m2 = v.read_macros(p)
    eq(m2["SEEDRECOVER_BUILD"], 1, "write_macros round-trip build")
    eq(m2["SEEDRECOVER_VERSION"], "1.0.1.1", "write_macros syncs internal")
    eq(m2["SEEDRECOVER_DISPLAY"], good["SEEDRECOVER_DISPLAY"], "write_macros keeps edition display")
    m2["SEEDRECOVER_REVISION"]=2
    v.write_macros(m2,p)
    eq(v.read_macros(p)["SEEDRECOVER_REVISION"],2,"revision roundtrip")
    raw = p.read_bytes()
    check(b"\r\n" not in raw, "version.h must not be written as CRLF")

print("%d checks, %d failures" % (_checks, _fails))
sys.exit(1 if _fails else 0)
