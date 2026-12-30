#!/usr/bin/env bash
# Linux -> Windows. No Windows shell or product process is involved.
set -euo pipefail
repo_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
action=
arch=
jobs=2
toolchain=${LINUX_TOOLCHAIN:-temp/scratch/linux-toolchain/root/usr}
build_dir=temp/scratch/linux-build
python=${PYTHON:-python3}
output=
dry_run=false

usage() {
    cat <<'EOF'
Usage: bash tools/build-linux.sh [build|preview|doctor|verify] [options]
  preview             Isolated sample-data wizard only (default x64)
  --arch all|x64|x86  Production defaults to both; a single production arch is for development
  --jobs N            Parallel compilation jobs (default: 2)
  --toolchain DIR     MinGW-w64 POSIX prefix containing bin/ (or LINUX_TOOLCHAIN)
  --output DIR        New portable output directory (default: temp/evidence/<timestamp>)
  --dry-run           Query tool versions and show the plan; no compilation, files or network
  --help              Show this help
Requires Bash, GNU make, flock, Python 3.11+, pefile and native MinGW GCC 14.2.
The version is read from src/common/version.h. No automatic bump or upload.
EOF
}
invalid() { printf '%s\n' "$*" >&2; exit 2; }
while (($#)); do
    case "$1" in
        build|preview|doctor|verify)
            [[ -z "$action" ]] || invalid "Choose one action."
            action=$1; shift ;;
        --arch|--jobs|--toolchain|--output)
            [[ -n "${2:-}" && $2 != --* ]] || invalid "Missing value for $1"
            case "$1" in
                --arch) arch=$2 ;;
                --jobs) jobs=$2 ;;
                --toolchain) toolchain=$2 ;;
                --output) output=$2 ;;
            esac
            shift 2 ;;
        --dry-run) dry_run=true; shift ;;
        --help|-h) usage; exit 0 ;;
        *) invalid "Unknown argument: $1" ;;
    esac
done
action=${action:-build}
target=linux-all
if [[ $action == preview ]]; then
    arch=${arch:-x64}
    target=linux-preview
    build_dir=temp/scratch/linux-preview
else
    arch=${arch:-all}
fi
case "$arch" in all|x64|x86) ;; *) invalid "Invalid architecture: $arch" ;; esac
[[ $jobs =~ ^[1-9][0-9]{0,2}$ ]] || invalid "Jobs must be an integer from 1 to 999."
if [[ -n "$output" ]]; then
    [[ $action == preview || ( $action == build && $arch == all ) ]] || invalid "--output requires preview or build --arch all."
    [[ $output == /* ]] || output="$PWD/$output"
    [[ ! -e "$output" && ! -L "$output" ]] || invalid "Output already exists: $output"
fi
[[ $action == build || $action == preview || $dry_run == false ]] || invalid "--dry-run requires build or preview."
cd -- "$repo_root"
unset MAKEFLAGS MFLAGS GNUMAKEFLAGS MAKEFILES
export PYTHONUTF8=1 PYTHONIOENCODING=utf-8 PYTHONDONTWRITEBYTECODE=1
local_python="$repo_root/temp/scratch/linux-python/root/usr/lib/python3/dist-packages"
if [[ -d "$local_python" ]]; then export PYTHONPATH="$local_python${PYTHONPATH:+:$PYTHONPATH}"; fi
"$python" -c 'import sys, lzma, pefile; sys.exit("Python 3.11+ required") if sys.version_info < (3,11) else None'
"$python" tools/version.py --check
version=$("$python" tools/version.py)
verify() {
    "$python" tools/check-linux-pe.py --dist "$build_dir/dist" --arch "$arch" --report "$build_dir/pe-report.json"
}
if ! "$dry_run"; then
    mkdir -p "$build_dir"
    exec 8>"$build_dir/.lock"
    flock -n 8 || { printf 'Another operation is using %s\n' "$build_dir" >&2; exit 1; }
fi
if [[ $action == verify ]]; then verify; exit 0; fi
command -v make >/dev/null
check_compiler() {
    local driver=$1 target=$2 machine reported actual plugin header details
    machine=$("$driver" -dumpmachine) || invalid "Cannot query compiler target: $driver"
    [[ $machine == "$target" ]] || invalid "Wrong compiler target: $driver reports $machine, expected $target"
    reported=$("$driver" -dumpfullversion) || invalid "Cannot query GCC version: $driver"
    actual=$reported
    # Debian MinGW reports the ABI directory name, even in __VERSION__.
    # Read the numeric release from this driver's own GCC build header.
    if [[ $reported == 14-posix ]]; then
        plugin=$("$driver" -print-file-name=plugin) || invalid "Cannot locate GCC headers: $driver"
        header="$plugin/include/bversion.h"
        [[ $plugin != plugin && -r $header ]] || invalid "Cannot verify GCC $reported: missing $header ($driver)"
        actual=$(awk '
            $1 == "#define" && $2 == "BUILDING_GCC_MAJOR" { major=$3 }
            $1 == "#define" && $2 == "BUILDING_GCC_MINOR" { minor=$3 }
            $1 == "#define" && $2 == "BUILDING_GCC_PATCHLEVEL" { patch=$3 }
            END { print major "." minor "." patch }
        ' "$header")
    fi
    [[ $actual == 14.2.0 ]] || invalid "Expected GCC 14.2.0: $driver, found $actual (reported $reported)"
    details=$(LC_ALL=C "$driver" -v 2>&1) || invalid "Cannot query GCC thread model: $driver"
    grep -Fxq 'Thread model: posix' <<< "$details" || invalid "Expected GCC POSIX threads: $driver"
    printf 'GCC %s (%s, POSIX) -> %s\n' "$actual" "$reported" "${driver##*/}"
}
architectures=(x64 x86)
if [[ $arch != all ]]; then architectures=("$arch"); fi
declare -A targets=([x64]=x86_64-w64-mingw32 [x86]=i686-w64-mingw32)
for current in "${architectures[@]}"; do
    triple=${targets[$current]}
    for executable in gcc-posix g++-posix ar windres objdump; do
        path="$toolchain/bin/$triple-$executable"
        [[ -x "$path" ]] || { printf 'Missing native cross tool: %s\n' "$path" >&2; exit 1; }
    done
    check_compiler "$toolchain/bin/$triple-gcc-posix" "$triple"
    check_compiler "$toolchain/bin/$triple-g++-posix" "$triple"
done
if [[ $action == preview ]]; then
    "$python" tools/linux-preview.py --arch "$arch" --build "$build_dir"
else
    "$python" tools/linux-build-files.py check --arch "$arch" --build "$build_dir"
fi
if [[ $action == doctor ]]; then
    "$python" -c 'import sys, pefile; print("Python",sys.version.split()[0],"pefile",pefile.__version__)'
    exit 0
fi

make_options=(-f tools/linux.mk --no-print-directory -j "$jobs" "LNX_TOOLCHAIN=$toolchain" "PYTHON=$python" "VERSION=$version")
if "$dry_run"; then
    make_options+=(-n "LNX_BUILD=$build_dir-plan")
else
    make_options+=("LNX_BUILD=$build_dir")
    export TMPDIR="$repo_root/$build_dir/tmp"
    mkdir -p "$TMPDIR"
    "$python" tools/linux-build-files.py prepare --build "$build_dir"
fi
for current in "${architectures[@]}"; do
    printf '\n%s: Windows %s\n' "$action" "$current"
    make "${make_options[@]}" "ARCH=$current" "$target"
    if "$dry_run" || [[ $action == preview ]]; then continue; fi
    stub_dir="$build_dir/$current/portable"
    stubs=("$stub_dir/portable-stub-gui.exe")
    if [[ $current == x86 ]]; then stubs+=("$stub_dir/portable-stub.exe"); fi
    "$python" tools/check-portable-imports.py --arch "$current" \
        --objdump "$toolchain/bin/${targets[$current]}-objdump" "${stubs[@]}"
    "$python" tools/linux-build-files.py stage --build "$build_dir" --arch "$current"
    if [[ $current == x86 ]]; then
        "$python" tools/repack-rescue.py --boot-dir "$build_dir/dist/bootfiles"
    fi
done
if "$dry_run"; then
    printf '预演结束：已核对工具链，未编译或生成文件。\n'
    exit 0
fi
if [[ $action == preview ]]; then
    output=${output:-"$repo_root/temp/evidence/preview-$(date +%Y%m%d-%H%M%S)-$$"}
    "$python" tools/linux-preview.py --arch "$arch" --build "$build_dir" --output "$output"
    exit 0
fi
verify
if [[ $arch == all ]]; then
    output=${output:-"$repo_root/temp/evidence/$(date +%Y%m%d-%H%M%S)-$$"}
    "$python" tools/linux-portable.py --build "$build_dir" --output "$output"
    printf '单文件输出：%s\n' "$output"
else
    printf '单架构开发文件：%s/%s/dist\n' "$repo_root" "$build_dir"
fi
