#!/usr/bin/env python3
"""本地单文件版。内部构建号供载荷和还原协议使用，各版的显示名称独立。
正式版使用 v上游版本-修订号，懒人版不展示版本。新上游的初次修订号为 1。
--bump 仅在准备新构建时调用；重编译同一份源码请直接运行 tools/build-linux.sh。
"""
from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VERSION_H = ROOT / "src" / "common" / "version.h"
PRODUCT_STEM = "SeedRe-Pro"

MACROS = {
    "SEEDRECOVER_UPSTREAM": r'#define\s+SEEDRECOVER_UPSTREAM\s+"([^"]+)"',
    "SEEDRECOVER_REVISION": r"#define\s+SEEDRECOVER_REVISION\s+(\d+)",
    "SEEDRECOVER_MAJOR": r"#define\s+SEEDRECOVER_MAJOR\s+(\d+)",
    "SEEDRECOVER_MINOR": r"#define\s+SEEDRECOVER_MINOR\s+(\d+)",
    "SEEDRECOVER_PATCH": r"#define\s+SEEDRECOVER_PATCH\s+(\d+)",
    "SEEDRECOVER_BUILD": r"#define\s+SEEDRECOVER_BUILD\s+(\d+)",
    "SEEDRECOVER_RC": r"#define\s+SEEDRECOVER_RC\s+(\d+)",
    "SEEDRECOVER_VERSION": r'#define\s+SEEDRECOVER_VERSION\s+"([^"]+)"',
    "SEEDRECOVER_DISPLAY": r'#define\s+SEEDRECOVER_DISPLAY\s+"([^"]+)"',
}
NUM_KEYS = ("SEEDRECOVER_REVISION", "SEEDRECOVER_MAJOR", "SEEDRECOVER_MINOR", "SEEDRECOVER_PATCH",
            "SEEDRECOVER_BUILD", "SEEDRECOVER_RC")


def read_macros(path: Path = VERSION_H) -> dict:
    text = Path(path).read_text(encoding="utf-8")
    out = {}
    for name, pat in MACROS.items():
        m = re.search(pat, text)
        if not m:
            sys.exit("ERROR: 在 %s 里找不到 %s" % (path, name))
        out[name] = int(m.group(1)) if name in NUM_KEYS else m.group(1)
    return out


def derive(m: dict) -> dict:
    """由版本字段派生 内部四段 / 显示串 / 文件名，并校验一致性。"""
    major = int(m["SEEDRECOVER_MAJOR"])
    minor = int(m["SEEDRECOVER_MINOR"])
    patch = int(m["SEEDRECOVER_PATCH"])
    build = int(m["SEEDRECOVER_BUILD"])
    internal = "%d.%d.%d.%d" % (major, minor, patch, build)
    rc = int(m.get("SEEDRECOVER_RC", 0))
    display = f"v{m['SEEDRECOVER_UPSTREAM']}-{m['SEEDRECOVER_REVISION']}"
    return {"internal": internal, "display": display,
            "filename": PRODUCT_STEM + ".exe", "filename_x64": PRODUCT_STEM + "-x64.exe",
            "source_filename": PRODUCT_STEM + "-Source.zip",
            "build": build, "rc": rc}


def write_macros(m: dict, path: Path = VERSION_H) -> None:
    path = Path(path)
    text = path.read_text(encoding="utf-8")
    prepared = dict(m,SEEDRECOVER_VERSION=derive(m)["internal"],SEEDRECOVER_DISPLAY=derive(m)["display"])
    problems=check(prepared)
    if problems: raise ValueError("; ".join(problems))
    for name in NUM_KEYS:
        text, n = re.subn(MACROS[name],
                          "#define %s %d" % (name, int(m[name])), text, count=1)
        if n != 1:
            sys.exit("ERROR: 写入 %s 失败（%s）" % (path, name))
    d = derive(m)
    for name, val in (("SEEDRECOVER_VERSION", d["internal"]),
                      ("SEEDRECOVER_DISPLAY", d["display"])):
        text, n = re.subn(MACROS[name],
                          '#define %s "%s"' % (name, val), text, count=1)
        if n != 1:
            sys.exit("ERROR: 写入 %s 失败（%s）" % (path, name))
    # 必须用 \n（C++ 源文件；Windows 文本模式会写成 \r\n）
    path.write_text(text, encoding="utf-8", newline="\n")


def bump_macros(m: dict) -> dict:
    """构建号 +1；构建号超过 99 时进位到批次号（PATCH+1, BUILD=0, RC=0）。"""
    out = dict(m)
    build = int(out["SEEDRECOVER_BUILD"])
    if build >= 99:
        out["SEEDRECOVER_PATCH"] = int(out["SEEDRECOVER_PATCH"]) + 1
        out["SEEDRECOVER_BUILD"] = 0
        out["SEEDRECOVER_RC"] = 0
    else:
        out["SEEDRECOVER_BUILD"] = build + 1
    out["SEEDRECOVER_REVISION"] += 1
    return out


def check(m: dict) -> list[str]:
    d = derive(m)
    bad = []
    if not re.fullmatch(r"[0-9]+(?:\.[0-9]+){3}",m["SEEDRECOVER_UPSTREAM"]):
        bad.append("上游版本需为四段数字")
    if not 1 <= m["SEEDRECOVER_REVISION"] <= 999999:
        bad.append("修订号必须为正整数且最多六位")
    if m["SEEDRECOVER_VERSION"] != d["internal"]:
        bad.append("SEEDRECOVER_VERSION=%r != %r"
                   % (m["SEEDRECOVER_VERSION"], d["internal"]))
    if m["SEEDRECOVER_DISPLAY"] != d["display"]:
        bad.append("SEEDRECOVER_DISPLAY=%r != %r"
                   % (m["SEEDRECOVER_DISPLAY"], d["display"]))
    build = int(m["SEEDRECOVER_BUILD"])
    if not 0 <= build <= 99:
        bad.append("构建号必须在 0..99，超过 99 用 --bump 进位")
    rc = int(m.get("SEEDRECOVER_RC", 0))
    if rc > 99:
        bad.append("RC 号必须在 0..99")
    if int(m["SEEDRECOVER_PATCH"]) < 0:
        bad.append("批次号不能为负")
    return bad


def main() -> None:
    ap = argparse.ArgumentParser(description="SeedRecover 版本号工具")
    ap.add_argument("--bump", action="store_true", help="构建号 +1")
    ap.add_argument("--release", action="store_true",
                    help="清除历史 RC 标记，保留当前显示规则")
    ap.add_argument("--rc", type=int, metavar="N",
                    help="兼容旧脚本，仅记录内部 RC 字段，不改界面版号")
    ap.add_argument("--patch", type=int, metavar="N",
                    help="开新批次：PATCH=N、BUILD=0、RC=0")
    ap.add_argument("--display", action="store_true", help="打印界面显示串")
    ap.add_argument("--filename", action="store_true", help="打印通用版 EXE 文件名")
    ap.add_argument("--check", action="store_true", help="只校验一致性")
    a = ap.parse_args()

    m = read_macros()
    if a.check:
        bad = check(m)
        if bad:
            sys.exit("ERROR: 版本字段不一致:\n  - " + "\n  - ".join(bad))
        print("OK %s (%s)" % (m["SEEDRECOVER_VERSION"], m["SEEDRECOVER_DISPLAY"]))
        return
    if a.display:
        print(derive(m)["display"])
        return
    if a.filename:
        print(derive(m)["filename"])
        return
    if a.patch is not None:
        if a.patch < 0:
            sys.exit("ERROR: 批次号不能为负")
        m["SEEDRECOVER_PATCH"] = a.patch
        m["SEEDRECOVER_BUILD"] = 0
        m["SEEDRECOVER_RC"] = 0
        write_macros(m)
        print(derive(m)["filename"])
        return
    if a.rc is not None:
        if a.rc < 0 or a.rc > 99:
            sys.exit("ERROR: RC 号必须在 0..99")
        m["SEEDRECOVER_RC"] = a.rc
        write_macros(m)
        print(derive(m)["filename"])
        return
    if a.release:
        m["SEEDRECOVER_RC"] = 0
        write_macros(m)
        print(derive(m)["filename"])
        return
    if a.bump:
        m = bump_macros(m)
        write_macros(m)
        print(derive(m)["filename"])
        return

    bad = check(m)
    if bad:
        sys.exit("ERROR: 版本字段不一致:\n  - " + "\n  - ".join(bad))
    print(m["SEEDRECOVER_VERSION"])


if __name__ == "__main__":
    main()
