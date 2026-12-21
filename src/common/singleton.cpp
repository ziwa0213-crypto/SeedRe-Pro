// 单实例互斥实现。
#include "singleton.h"

#include <windows.h>

namespace seedrecover {
namespace {
// Nested restore operations on the same worker share the original lease.
// A separate worker must still acquire the named OS lock.
thread_local HANDLE g_held = nullptr;
thread_local unsigned g_depth = 0;
}

bool AcquireOpLock() {
    if (g_held) {
        ++g_depth;
        return true;
    }
    HANDLE m = CreateMutexW(nullptr, TRUE, OpLockName());
    if (!m)
        return false;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(m);
        return false;
    }
    g_held = m;
    g_depth = 1;
    return true;
}

void ReleaseOpLock() {
    if (!g_held)
        return;
    if (--g_depth) return;
    ReleaseMutex(g_held);
    CloseHandle(g_held);
    g_held = nullptr;
}

}  // namespace seedrecover
