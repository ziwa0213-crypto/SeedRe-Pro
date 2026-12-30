#include "imgsearch.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cwctype>

#include "../boot/grub.h"  // seedrecover::ExeDir()
#include "../common/logger.h"
#include "../common/pathutil.h"
#include "../common/relocate.h"  // seedrecover::LogBaseDir()

namespace {

struct Hit {
    std::wstring path;
    unsigned long long mtime = 0;  // ftLastWriteTime 转 64 位后比较用
};

constexpr size_t kCap = 500;
const int kDirCap = 20000;  // 单次搜索最多看这么多个目录（防卡死）  // 结果上限（列表过长没有意义，防误扫）

unsigned long long ToUll(const FILETIME& ft) {
    return (static_cast<unsigned long long>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

bool IsImageFile(const std::wstring& p) {
    size_t dot = p.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    return _wcsicmp(p.c_str() + dot, L".esd") == 0 ||
           _wcsicmp(p.c_str() + dot, L".wim") == 0 ||
           _wcsicmp(p.c_str() + dot, L".zje") == 0;
}

// 去尾 '\'; 取父目录；已在盘根（如 D:\ ）返回空（没有"上一级"可扫）。
std::wstring ParentDirOf(std::wstring p) {
    while (!p.empty() && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    size_t pos = p.find_last_of(L'\\');
    if (pos == std::wstring::npos) return L"";          // 形如 "D:"（盘根本身）
    std::wstring parent = p.substr(0, pos);
    if (parent.size() == 2 && parent[1] == L':') parent += L'\\';  // "C:" → "C:\"
    return parent;
}

thread_local bool g_cancelled = false;

bool TickProgress(const imgsearch::ProgressFn& progress, int* visited,
                  const std::wstring& dir) {
    if (g_cancelled) return false;
    if (visited) ++(*visited);
    if (progress && !progress(visited ? *visited : 0, dir)) {
        g_cancelled = true;
        return false;
    }
    return true;
}

// 扫 dir 一层（不递归），收集 .esd/.wim（排除隐藏/系统项）。
void AppendDir(const std::wstring& dirIn, std::vector<Hit>& out,
               const imgsearch::ProgressFn& progress, int* visited) {
    if (g_cancelled || out.size() >= kCap || dirIn.empty()) return;
    if (!TickProgress(progress, visited, dirIn)) return;
    std::wstring dir = dirIn;
    if (dir.back() != L'\\') dir += L'\\';
    WIN32_FIND_DATAW fd;
    HANDLE h = ::FindFirstFileW((dir + L'*').c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (g_cancelled || out.size() >= kCap) break;
        // 2026-12-06：备份目录 D:\SeedRecover 被程序隐藏，镜像文件本身通常
        // 不是隐藏属性；只跳过系统文件，不跳过隐藏文件，避免备份镜像消失。
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring full = dir + fd.cFileName;
        if (!IsImageFile(full)) continue;
        out.push_back({std::move(full), ToUll(fd.ftLastWriteTime)});
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
}

// 父进程 exe 的完整路径；取不到（系统进程/权限）返回空。
std::wstring ParentProcessExePath() {
    DWORD myPid = ::GetCurrentProcessId();
    DWORD ppid = 0;
    HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (::Process32FirstW(snap, &pe)) {
            do {
                if (pe.th32ProcessID == myPid) {
                    ppid = pe.th32ParentProcessID;
                    break;
                }
            } while (::Process32NextW(snap, &pe));
        }
        ::CloseHandle(snap);
    }
    if (!ppid) return L"";
    HANDLE hp = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ppid);
    if (!hp) return L"";
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD n = _countof(buf);
    BOOL ok = ::QueryFullProcessImageNameW(hp, 0, buf, &n);
    ::CloseHandle(hp);
    return ok ? std::wstring(buf, n) : L"";
}

// exe 是否位于 %TEMP% 下（单EXE 解压运行的特征）。
bool ExeUnderTemp(const std::wstring& exeDir) {
    wchar_t temp[MAX_PATH + 1] = {};
    if (::GetTempPathW(MAX_PATH, temp) == 0) return false;
    std::wstring t(temp);
    for (auto& c : t)
        if (c == L'/') c = L'\\';
    if (t.empty()) return false;
    return _wcsnicmp(exeDir.c_str(), t.c_str(), t.size()) == 0;
}

// 规则 2：所有非系统分区，盘根 + 二级子目录（用户 2026-12-07：三级太慢，改回二级）。
// 目录遍历有上限（kDirCap），避免半个盘的目录树把界面卡住。
void AppendSubdirs(const std::wstring& dir, int depth, std::vector<Hit>& out,
                   int* visited, const imgsearch::ProgressFn& progress) {
    if (g_cancelled || depth <= 0 || out.size() >= kCap ||
        *visited >= kDirCap) return;
    if (!TickProgress(progress, visited, dir)) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = ::FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (g_cancelled || out.size() >= kCap || *visited >= kDirCap) break;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) {
            // 程序自己隐藏的备份/日志家仍要能搜到（2026-12-06 现场：
            // D:\SeedRecover\*.esd 被隐藏，搜索永远看不到）。只放行这两个
            // 自有目录名，不遍历任意隐藏系统目录。
            if (_wcsicmp(fd.cFileName, L"SeedRecover") != 0 &&
                _wcsicmp(fd.cFileName, L"SeedRecover-logs") != 0)
                continue;
        }
        if (wcscmp(fd.cFileName, L".") == 0 ||
            wcscmp(fd.cFileName, L"..") == 0)
            continue;
        ++(*visited);
        const std::wstring sub = seedrecover::JoinPath(dir, fd.cFileName);
        AppendDir(sub, out, progress, visited);
        AppendSubdirs(sub, depth - 1, out, visited, progress);
    } while (::FindNextFileW(h, &fd));
    ::FindClose(h);
}

// 盘根下是否有一套 Windows 安装。正常系统里靠 GetWindowsDirectoryW 就能跳过
// 当前系统盘；但 PE 里它返回 X:\Windows，真正的离线系统盘（通常是 C:）会被
// 当成普通数据盘整盘扫描 —— 又慢又不可能放镜像。这里按内容判断，不写死盘符：
// 有 SYSTEM 蜂巢/引导加载器/内核任一即可认定是系统盘。
bool DriveHasWindows(const std::wstring& root) {
    const wchar_t* probes[] = {
        L"Windows\\System32\\config\\SYSTEM",
        L"Windows\\System32\\winload.exe",
        L"Windows\\System32\\winload.efi",
        L"Windows\\System32\\ntoskrnl.exe",
    };
    for (const wchar_t* rel : probes) {
        const DWORD a = ::GetFileAttributesW((root + rel).c_str());
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY))
            return true;
    }
    return false;
}

void AppendNonSystemDrives(std::vector<Hit>& out,
                           const imgsearch::ProgressFn& progress,
                           int* visited) {
    wchar_t win[MAX_PATH] = {};
    ::GetWindowsDirectoryW(win, MAX_PATH);
    const wchar_t sysLetter = win[0];
    const DWORD mask = ::GetLogicalDrives();
    for (wchar_t c = L'A'; c <= L'Z' && out.size() < kCap && !g_cancelled; ++c) {
        if (!(mask & (1u << (c - L'A')))) continue;
        if (c == sysLetter) continue;
        const std::wstring root = {c, L':', L'\\'};
        const UINT type = ::GetDriveTypeW(root.c_str());
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) continue;
        // 用户 2026-12-07：搜索不能扫系统盘（PE 下 C: 也是离线系统盘）。
        if (DriveHasWindows(root)) {
            seedrecover::LogInfo("imgsearch: skip Windows system volume " +
                                 std::string(1, (char)c) + ":\\");
            continue;
        }
        AppendDir(root, out, progress, visited);
        AppendSubdirs(root, 2, out, visited, progress);  // 盘根下二级
    }
}

}  // namespace

std::vector<std::wstring> imgsearch::Search(ProgressFn progress) {
    g_cancelled = false;
    std::vector<std::wstring> out;
    std::vector<Hit> tier;
    int visited = 0;
    const std::wstring exeDir = seedrecover::ExeDir();

    auto append_tier = [&]() {
        std::stable_sort(tier.begin(), tier.end(),
                         [](const Hit& a, const Hit& b) { return a.mtime > b.mtime; });
        for (auto& hit : tier) {
            if (out.size() >= kCap) break;
            const bool duplicate = std::any_of(
                out.begin(), out.end(), [&](const std::wstring& existing) {
                    return _wcsicmp(existing.c_str(), hit.path.c_str()) == 0;
                });
            if (!duplicate) out.push_back(hit.path);
        }
        tier.clear();
    };

    // The original single-file folder (before extraction) is the strongest
    // context.  An already-extracted program uses its own directory.  Search
    // that directory and every parent first, nearest to farthest.  The
    // product's own visible root follows because default backups live there.
    std::wstring originalDir;
    wchar_t origin[MAX_PATH + 1] = {};
    if (::GetEnvironmentVariableW(L"ZJ_ORIGIN_DIR", origin, MAX_PATH) > 0 &&
        origin[0] != 0) {
        originalDir = origin;
    } else if (ExeUnderTemp(exeDir)) {
        // Compatibility with legacy single-file stubs that extracted into
        // %TEMP% and did not yet pass ZJ_ORIGIN_DIR.
        const std::wstring parentExe = ParentProcessExePath();
        if (!parentExe.empty()) originalDir = ParentDirOf(parentExe);
    }

    const std::wstring productRoot = seedrecover::LogBaseDir();
    const auto priorityDirs = imgsearch::PriorityDirs(
        exeDir, originalDir, productRoot);
    for (const auto& dir : priorityDirs) {
        if (g_cancelled) break;
        AppendDir(dir, tier, progress, &visited);
        append_tier();
    }

    // A matching image near the original/program folder does not suppress the
    // documented fallback: users should still see candidates on other local
    // non-system partitions.  This tier is always last, so the earlier
    // locations retain priority regardless of file timestamps.
    if (!g_cancelled) {
        AppendNonSystemDrives(tier, progress, &visited);
        append_tier();
    }
    return out;
}
