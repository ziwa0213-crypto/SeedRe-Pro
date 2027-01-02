#include "pathutil.h"

#include <windows.h>

#include "selfarch.h"  // AppDir()（PIT-206 驱动导出目录）

#include <cwchar>
#include <cwctype>
#include <iterator>
#include <mutex>

#include "portable_cache.h"  // 救援资产按需物化（单文件首启优化）
#include "logger.h"

namespace seedrecover {
namespace {

std::wstring TrimSpaces(const std::wstring& s) {
    size_t b = 0, e = s.size();
    while (b < e && iswspace(s[b])) ++b;
    while (e > b && iswspace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

}  // namespace

bool IsVolumeRoot(const std::wstring& p0) {
    std::wstring p = TrimSpaces(p0);
    if (p.size() < 2 || p[1] != L':')
        return false;
    if (p.size() == 2)
        return true;
    return p.size() == 3 && (p[2] == L'\\' || p[2] == L'/');
}

std::wstring NormalizeVolumeRoot(const std::wstring& p0) {
    if (!IsVolumeRoot(p0))
        return p0;
    std::wstring p = TrimSpaces(p0);
    if (p[0] >= L'a' && p[0] <= L'z')
        p[0] = static_cast<wchar_t>(p[0] - (L'a' - L'A'));
    return p.substr(0, 2) + L"/";
}

std::wstring ParentDir(const std::wstring& path) {
    size_t i = path.find_last_of(L"\\/");
    if (i == std::wstring::npos)
        return std::wstring();
    if (i == 2 && path.size() > 2 && path[1] == L':')
        return path.substr(0, 3);  // `D:\a.wim` → `D:\`（盘符根目录要带分隔符）
    return path.substr(0, i);
}

std::wstring JoinPath(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) return name;
    if (name.empty()) return dir;
    if (dir.back() == L'\\' || dir.back() == L'/') return dir + name;
    return dir + L"\\" + name;
}

bool MakeDirTree(const std::wstring& dir) {
    if (dir.empty())
        return false;
    DWORD attr = GetFileAttributesW(dir.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES)
        return (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    std::wstring parent = ParentDir(dir);
    if (!parent.empty() && parent != dir && !MakeDirTree(parent))
        return false;
    if (!CreateDirectoryW(dir.c_str(), nullptr) &&
        GetLastError() != ERROR_ALREADY_EXISTS)
        return false;
    return GetFileAttributesW(dir.c_str()) != INVALID_FILE_ATTRIBUTES;
}


bool IsPortableRuntime() {
    wchar_t origin[MAX_PATH + 1] = {};
    return GetEnvironmentVariableW(L"ZJ_ORIGIN_DIR", origin, MAX_PATH) > 0 &&
           origin[0] != 0;
}

std::wstring PortableOriginDir() {
    wchar_t origin[MAX_PATH + 1] = {};
    if (GetEnvironmentVariableW(L"ZJ_ORIGIN_DIR", origin, MAX_PATH) <= 0 ||
        !origin[0])
        return std::wstring();
    std::wstring d(origin);
    while (d.size() > 3 && (d.back() == L'\\' || d.back() == L'/'))
        d.pop_back();
    if (d.size() == 2 && d[1] == L':')
        d += L'\\';
    return d;
}

std::wstring PortableSourcePath() {
    wchar_t src[MAX_PATH + 1] = {};
    if (GetEnvironmentVariableW(L"ZJ_PORTABLE_SOURCE", src, MAX_PATH) <= 0 ||
        !src[0])
        return std::wstring();
    if (GetFileAttributesW(src) == INVALID_FILE_ATTRIBUTES)
        return std::wstring();
    return std::wstring(src);
}

std::wstring DefaultProductRoot() {
    wchar_t value[32768] = {};
    std::wstring base;
    for (const wchar_t* name : {L"ProgramW6432", L"ProgramFiles"}) {
        const DWORD n = GetEnvironmentVariableW(name, value,
                                                static_cast<DWORD>(std::size(value)));
        if (n == 0 || n >= std::size(value)) continue;
        std::wstring candidate = TrimSpaces(std::wstring(value, n));
        while (candidate.size() > 3 &&
               (candidate.back() == L'\\' || candidate.back() == L'/'))
            candidate.pop_back();
        if (candidate.size() >= 3 && candidate[1] == L':' &&
            (candidate[2] == L'\\' || candidate[2] == L'/')) {
            base = std::move(candidate);
            break;
        }
    }
    if (base.empty()) {
        wchar_t windows[32768] = {};
        const UINT n = GetWindowsDirectoryW(windows,
                                            static_cast<UINT>(std::size(windows)));
        if (n >= 3 && n < std::size(windows) && windows[1] == L':') {
            base = std::wstring(1, windows[0]) + L":\\Program Files";
        }
    }
    return base.empty() ? std::wstring() : JoinPath(base, L"SeedRecoverEasy");
}

std::wstring ProductRootFromOrigin(const std::wstring& originDir) {
    std::wstring origin = TrimSpaces(originDir);
    while (origin.size() > 3 &&
           (origin.back() == L'\\' || origin.back() == L'/'))
        origin.pop_back();
    const size_t slash = origin.find_last_of(L"\\/");
    const std::wstring leaf = slash == std::wstring::npos
                                  ? origin
                                  : origin.substr(slash + 1);
    if (_wcsicmp(leaf.c_str(), L"SeedRecoverEasy") == 0 && origin.size() >= 3)
        return origin;

    // Easy single-file launches install into the machine-wide Program
    // Files location. An explicitly named SeedRecoverEasy folder was preserved
    // above as a user-selected portable installation.
    return DefaultProductRoot();
}

std::wstring ProductRootDir() {
    if (IsPortableRuntime()) {
        const std::wstring origin = PortableOriginDir();
        if (!origin.empty()) {
            return ProductRootFromOrigin(origin);
        }
    }
    return AppDir();
}

bool PortableSourceOutsideTarget(const std::wstring& sourcePath,
                                 wchar_t targetLetter) {
    if (sourcePath.size() < 2 || sourcePath[1] != L':')
        return false;
    const wchar_t s = (wchar_t)towupper(sourcePath[0]);
    const wchar_t t = (wchar_t)towupper(targetLetter);
    if (s < L'A' || s > L'Z' || t < L'A' || t > L'Z')
        return false;
    return s != t;
}

std::wstring PickBootAssetRoot(bool appHasBootfiles, bool portable,
                               bool originHasBootfiles,
                               const std::wstring& appDir,
                               const std::wstring& originDir) {
    if (appHasBootfiles)
        return appDir;
    if (portable && originHasBootfiles && !originDir.empty())
        return originDir;
    return appDir;
}

namespace {

bool IsDirW(const std::wstring& p) {
    const DWORD attr = GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES &&
           (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

}  // namespace

std::wstring BootAssetDir() {
    const std::wstring app = AppDir();
    if (IsDirW(app + L"\\bootfiles")) return app;
    // Portable single-file: the first launch only extracts the shared core and
    // the native architecture, so rescue assets (kernel, grldr, BCD templates)
    // are materialized here the first time an operation actually needs them.
    // Failure keeps the previous fallback (origin dir) and only logs once.
    if (IsPortableRuntime()) {
        static std::once_flag once;
        static std::wstring result;
        std::call_once(once, [&] {
            const std::wstring source = PortableSourcePath();
            if (source.empty()) return;  // installed layout / external bootfiles
            std::string err;
            if (portable::Materialize(app, source, portable::kAuxBoot, err) &&
                IsDirW(app + L"\\bootfiles")) {
                result = app;
            } else {
                LogInfo("rescue assets not materialized (" + err +
                        "); using fallback bootfiles dir");
            }
        });
        if (!result.empty()) return result;
    }
    const std::wstring origin = PortableOriginDir();
    return PickBootAssetRoot(false, IsPortableRuntime(),
                             !origin.empty() && IsDirW(origin + L"\\bootfiles"),
                             app, origin);
}

std::wstring BootAssetPath(const wchar_t* relative) {
    return BootAssetDir() + L"\\bootfiles\\" + (relative ? relative : L"");
}

std::wstring BootAssetDirFor(const std::wstring& preferred) {
    if (!preferred.empty() && IsDirW(preferred + L"\\bootfiles")) return preferred;
    return BootAssetDir();
}

std::wstring CurrentUserName() {
    wchar_t buf[256] = {};
    DWORD n = 256;
    if (GetUserNameW(buf, &n) && buf[0]) return buf;
    return L"User";
}

std::wstring DriversRoot() {
    const std::wstring root = ProductRootDir();
    if (root.empty()) return std::wstring();
    return JoinPath(root, L"Drivers");
}

}  // namespace seedrecover
