// CRT-free x86 or x64 outer entry. The transaction engine stays in portable_main.cpp.
// Only fixed embedded files are extracted; never overwrites the app cache.
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <stddef.h>

// GCC may lower struct initializers to these; no CRT import is permitted.
void *memset(void *p, int c, size_t n) {
    volatile unsigned char *q = (volatile unsigned char *)p;
    while (n--) *q++ = (unsigned char)c;
    return p;
}
void *memcpy(void *p, const void *s, size_t n) {
    volatile unsigned char *q = (volatile unsigned char *)p;
    const unsigned char *r = (const unsigned char *)s;
    while (n--) *q++ = *r++;
    return p;
}

struct BootFile { WORD id; LPCWSTR name; };
static const struct BootFile files[] = {
    {100, L"portable-worker.exe"},
#define BOOT_FILE(id, name) {id, name},
#include "portable_runtime_files.inc"
#undef BOOT_FILE
};
static const wchar_t title[] = L"SeedRe Easy";

static BOOL join(wchar_t *out, DWORD cap, LPCWSTR a, LPCWSTR b) {
    DWORD na = (DWORD)lstrlenW(a), nb = (DWORD)lstrlenW(b);
    BOOL hasSlash = na && (a[na - 1] == L'\\' || a[na - 1] == L'/');
    DWORD need = na + nb + (hasSlash ? 1 : 2);
    if (need > cap) { SetLastError(ERROR_FILENAME_EXCED_RANGE); return FALSE; }
    lstrcpyW(out, a);
    if (!hasSlash) { out[na++] = L'\\'; out[na] = 0; }
    lstrcpyW(out + na, b); return TRUE;
}
static BOOL directory_of(wchar_t *out, DWORD cap, LPCWSTR path) {
    DWORD n = (DWORD)lstrlenW(path), k = n;
    while (k && path[k - 1] != L'\\' && path[k - 1] != L'/') --k;
    if (!k || (k == 1 && n > 3)) { SetLastError(ERROR_BAD_PATHNAME); return FALSE; }
    if (k > 1) --k;
    if (k == 2 && path[1] == L':') k = 3;
    if (k + 1 > cap) { SetLastError(ERROR_FILENAME_EXCED_RANGE); return FALSE; }
    memcpy(out, path, k * sizeof(wchar_t)); out[k] = 0;
    return TRUE;
}
static BOOL product_root(wchar_t *out, DWORD cap, LPCWSTR origin) {
    DWORD n = (DWORD)lstrlenW(origin), slash = n;
    while (slash && origin[slash - 1] != L'\\' && origin[slash - 1] != L'/') --slash;
    if (slash < n && lstrcmpiW(origin + slash, L"SeedRecoverEasy") == 0) {
        if (n + 1 > cap) { SetLastError(ERROR_FILENAME_EXCED_RANGE); return FALSE; }
        lstrcpyW(out, origin); return TRUE;
    }
    /* Standard single-file launches install into the machine program folder.
       An explicit ...\SeedRecover folder was preserved above. */
    {
        static const wchar_t *names[] = { L"ProgramW6432", L"ProgramFiles" };
        wchar_t base[512]; DWORD i, m;
        for (i = 0; i < 2; ++i) {
            SetLastError(0);
            m = GetEnvironmentVariableW(names[i], base, 512);
            if (m && m < 512) {
                while (m > 3 && (base[m - 1] == L'\\' || base[m - 1] == L'/')) base[--m] = 0;
                if (m >= 3 && base[1] == L':' && (base[2] == L'\\' || base[2] == L'/'))
                    return join(out, cap, base, L"SeedRecoverEasy");
            }
        }
        SetLastError(ERROR_ENVVAR_NOT_FOUND);
        return FALSE;
    }
}
static BOOL plain_dir(LPCWSTR p) {
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) && !(a & FILE_ATTRIBUTE_REPARSE_POINT);
}
typedef BOOL (WINAPI *OpenTokenFn)(HANDLE, DWORD, PHANDLE);
typedef BOOL (WINAPI *TokenInfoFn)(HANDLE, TOKEN_INFORMATION_CLASS, LPVOID,
                                   DWORD, PDWORD);
static BOOL is_elevated(void) {
    HMODULE advapi = LoadLibraryW(L"advapi32.dll");
    TOKEN_ELEVATION elevation = {0};
    HANDLE token = NULL;
    DWORD got = 0;
    BOOL ok = FALSE;
    OpenTokenFn open_token;
    TokenInfoFn token_info;
    if (!advapi) return FALSE;
    open_token = (OpenTokenFn)GetProcAddress(advapi, "OpenProcessToken");
    token_info = (TokenInfoFn)GetProcAddress(advapi, "GetTokenInformation");
    if (open_token && token_info &&
        open_token(GetCurrentProcess(), TOKEN_QUERY, &token) &&
        token_info(token, TokenElevation, &elevation, sizeof(elevation), &got))
        ok = elevation.TokenIsElevated != 0;
    if (token) CloseHandle(token);
    FreeLibrary(advapi);
    return ok;
}
static BOOL relaunch_elevated(LPCWSTR self, LPCWSTR args, LPCWSTR origin, DWORD *rc) {
    SHELLEXECUTEINFOW sei = {0};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = self;
    sei.lpParameters = (args && *args) ? args : NULL;
    sei.lpDirectory = origin;
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei) || !sei.hProcess) return FALSE;
    WaitForSingleObject(sei.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(sei.hProcess, &code);
    CloseHandle(sei.hProcess);
    if (rc) *rc = code;
    return TRUE;
}
static BOOL dirs(wchar_t *p) {
    DWORD n = (DWORD)lstrlenW(p), i, start = 3;
    if (n < 3 || p[1] != L':' || p[2] != L'\\') { SetLastError(ERROR_BAD_PATHNAME); return FALSE; }
    // Do not follow a reparse point in the volume root or any ancestor.
    { wchar_t c = p[3]; p[3] = 0; BOOL ok = plain_dir(p); p[3] = c;
      if (!ok) { SetLastError(ERROR_REPARSE_TAG_INVALID); return FALSE; } }
    for (i = 3; i <= n; ++i) {
        if (i != n && p[i] != L'\\') continue;
        if (i == 3 || p[i-1] == L'\\') { SetLastError(ERROR_BAD_PATHNAME); return FALSE; }
        if (p[i-1] == L'.' || p[i-1] == L' ' ||
            (i-start == 1 && p[start] == L'.') ||
            (i-start == 2 && p[start] == L'.' && p[start+1] == L'.')) {
            SetLastError(ERROR_BAD_PATHNAME); return FALSE;
        }
        wchar_t c = p[i]; p[i] = 0;
        if (!CreateDirectoryW(p, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) { p[i] = c; return FALSE; }
        BOOL ok = plain_dir(p); p[i] = c;
        if (!ok) { SetLastError(ERROR_REPARSE_TAG_INVALID); return FALSE; }
        start = i + 1;
    }
    return TRUE;
}
static BOOL extract(HMODULE module, LPCWSTR dir, const struct BootFile *f) {
    wchar_t p[512]; DWORD wr = 0;
    HRSRC r = FindResourceW(module, MAKEINTRESOURCEW(f->id), (LPCWSTR)RT_RCDATA);
    if (!r || !join(p, 512, dir, f->name)) return FALSE;
    DWORD n = SizeofResource(module, r);
    HGLOBAL blob = LoadResource(module, r);
    const void *data = blob ? LockResource(blob) : NULL;
    if (!data || !n) { SetLastError(ERROR_INVALID_DATA); return FALSE; }
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    BOOL ok = WriteFile(h, data, n, &wr, NULL) && wr == n && FlushFileBuffers(h);
    DWORD e = GetLastError(); if (!ok && !e) e = ERROR_WRITE_FAULT;
    CloseHandle(h); SetLastError(e);
    return ok;
}
static LPCWSTR arguments(LPCWSTR p) {
    while (*p == L' ' || *p == L'\t') ++p;
    if (*p == L'"') { ++p; while (*p && *p != L'"') ++p; if (*p) ++p; }
    else { while (*p && *p != L' ' && *p != L'\t') ++p; }
    while (*p == L' ' || *p == L'\t') ++p;
    return p;
}
// GUI stubs started from a batch have no console; GetStdHandle can be
// NULL/INVALID.  STARTF_USESTDHANDLES with such a value fails on Win7
// (ERROR_INVALID_HANDLE, "句柄无效") before the worker starts.  Duplicate a
// valid handle, or fall back to a NUL handle of the right direction.
static HANDLE inherit_std(DWORD kind, DWORD access) {
    HANDLE h = GetStdHandle(kind), d = NULL;
    if (h && h != INVALID_HANDLE_VALUE &&
        DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &d,
                        0, TRUE, DUPLICATE_SAME_ACCESS))
        return d;
    h = CreateFileW(L"NUL", access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    if (!DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &d,
                         0, TRUE, DUPLICATE_SAME_ACCESS))
        d = NULL;
    CloseHandle(h);
    return d;
}
static void report(DWORD e, BOOL cli) {
    wchar_t *message = NULL;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                   NULL, e, 0, (LPWSTR)&message, 0, NULL);
    if (message) {
        if (cli) {
            HANDLE out = GetStdHandle(STD_ERROR_HANDLE); DWORD wr = 0;
            if (!out || out == INVALID_HANDLE_VALUE) { AttachConsole(ATTACH_PARENT_PROCESS); out = GetStdHandle(STD_ERROR_HANDLE); }
            DWORD mode;
            if (out && out != INVALID_HANDLE_VALUE && GetConsoleMode(out, &mode))
                WriteConsoleW(out, message, (DWORD)lstrlenW(message), &wr, NULL);
            else if (out && out != INVALID_HANDLE_VALUE) {
                int n = WideCharToMultiByte(CP_UTF8, 0, message, -1, NULL, 0, NULL, NULL);
                char *text = n > 0 ? (char *)HeapAlloc(GetProcessHeap(), 0, (SIZE_T)n) : NULL;
                if (text) {
                    if (WideCharToMultiByte(CP_UTF8, 0, message, -1, text, n, NULL, NULL) == n)
                        WriteFile(out, text, (DWORD)(n-1), &wr, NULL);
                    HeapFree(GetProcessHeap(), 0, text);
                }
            }
        } else MessageBoxW(NULL, message, title, MB_OK | MB_ICONERROR);
        LocalFree(message);
    }
}

void WINAPI PortableEntry(void) {
    wchar_t self[512], origin[512], product[512], runtime[512], root[512],
            run[512], worker[512], leaf[96];
    BOOL owned = FALSE, cli; DWORD rc = 1, error = ERROR_SUCCESS, i, n;
    HMODULE module = GetModuleHandleW(NULL);
    LPCWSTR args = arguments(GetCommandLineW()); cli = *args != 0;
    n = GetModuleFileNameW(NULL, self, 512);
    if (!n || n >= 512) { error = ERROR_FILENAME_EXCED_RANGE; goto done; }
    if (!directory_of(origin, 512, self) || !product_root(product, 512, origin)) {
        error = GetLastError(); goto done;
    }
    if (lstrlenW(product) > 180 ||
        !join(runtime, 512, product, L"Runtime") ||
        !join(root, 512, runtime, L"bootstrap") || !dirs(root)) {
        error = GetLastError();
        if (!cli && error == ERROR_ACCESS_DENIED && !is_elevated() &&
            relaunch_elevated(self, args, origin, &rc)) {
            ExitProcess(rc);
        }
        goto done;
    }
    for (i = 0; i < 16; ++i) {
        wsprintfW(leaf, L"run-%lu-%lu-%lu", GetCurrentProcessId(), GetTickCount(), i);
        if (!join(run, 512, root, leaf)) { error = GetLastError(); goto done; }
        if (CreateDirectoryW(run, NULL)) { owned = TRUE; break; }
        error = GetLastError();
        if (error == ERROR_ACCESS_DENIED && !cli && !is_elevated() &&
            relaunch_elevated(self, args, origin, &rc)) {
            ExitProcess(rc);
        }
        if (error != ERROR_ALREADY_EXISTS) goto done;
    }
    if (!owned) { error = ERROR_ALREADY_EXISTS; goto done; }
    if (!plain_dir(run)) { error = ERROR_REPARSE_TAG_INVALID; goto done; }
    for (i = 0; i < sizeof(files)/sizeof(files[0]); ++i)
        if (!extract(module, run, &files[i])) { error = GetLastError(); goto done; }
    if (!join(worker, 512, run, files[0].name) || !SetEnvironmentVariableW(L"ZJ_PORTABLE_SOURCE", self)) { error = GetLastError(); goto done; }
    {
        SIZE_T chars = (SIZE_T)lstrlenW(worker) + (SIZE_T)lstrlenW(args) + 5;
        wchar_t *cmd = (wchar_t *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, chars * sizeof(wchar_t));
        if (!cmd) { error = ERROR_NOT_ENOUGH_MEMORY; goto done; }
        lstrcpyW(cmd, L"\""); lstrcatW(cmd, worker); lstrcatW(cmd, L"\" "); lstrcatW(cmd, args);
        STARTUPINFOW si = {0}; PROCESS_INFORMATION pi = {0}; si.cb = sizeof(si);
        HANDLE inherited[3] = {NULL, NULL, NULL};
        // Preserve redirected stdout/stderr exactly; GUI mode stays console-free.
        if (cli) {
            DWORD kinds[3] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
            DWORD access[3] = {GENERIC_READ, GENERIC_WRITE, GENERIC_WRITE};
            for (i = 0; i < 3; ++i) {
                inherited[i] = inherit_std(kinds[i], access[i]);
                if (!inherited[i]) {
                    error = GetLastError();
                    for (DWORD k = 0; k < i; ++k) if (inherited[k]) CloseHandle(inherited[k]);
                    HeapFree(GetProcessHeap(), 0, cmd); goto done;
                }
            }
            si.dwFlags = STARTF_USESTDHANDLES; si.hStdInput = inherited[0];
            si.hStdOutput = inherited[1]; si.hStdError = inherited[2];
        }
        if (!CreateProcessW(worker, cmd, NULL, NULL, cli, 0, NULL, run, &si, &pi)) {
            error = GetLastError();
            for (i = 0; i < 3; ++i) if (inherited[i]) CloseHandle(inherited[i]);
            HeapFree(GetProcessHeap(), 0, cmd); goto done;
        }
        for (i = 0; i < 3; ++i) if (inherited[i]) CloseHandle(inherited[i]);
        HeapFree(GetProcessHeap(), 0, cmd);
        CloseHandle(pi.hThread); WaitForSingleObject(pi.hProcess, INFINITE);
        if (!GetExitCodeProcess(pi.hProcess, &rc)) { rc = 1; error = GetLastError(); }
        CloseHandle(pi.hProcess);
    }
done:
    // Bounded cleanup of this launch only; never follows or recursively deletes a tree.
    if (owned && plain_dir(run)) {
        for (i = 0; i < sizeof(files)/sizeof(files[0]); ++i) {
            if (join(worker, 512, run, files[i].name)) DeleteFileW(worker);
        }
        RemoveDirectoryW(run);
    }
    if (error) report(error, cli);
    ExitProcess(rc);
}
