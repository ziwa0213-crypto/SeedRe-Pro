#include "tiny_test.h"

#include <cstdio>

#include <windows.h>

#include "common/i18n.h"

int main() {
    // Several legacy tests intentionally use fixed scratch paths. Serialize
    // concurrent x64/x86 or parallel-agent runs so fixtures cannot collide.
    HANDLE testLock = CreateMutexW(nullptr, FALSE, L"Local\\SeedRecover.UnitTests.Temp");
    if (!testLock) {
        std::printf("cannot create unit-test serialization mutex\n");
        return 2;
    }
    const DWORD wait = WaitForSingleObject(testLock, 5u * 60u * 1000u);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        std::printf("timed out waiting for another unit-test process\n");
        CloseHandle(testLock);
        return 2;
    }
    // 钉死中文界面：断言写的是源语言文本，不能受跑测试那台机器的区域设置影响。
    seedrecover::InitI18n("zh");
    for (const auto& c : tinytest::Registry()) {
        int before = tinytest::FailCount();
        c.fn();
        if (tinytest::FailCount() > before) {
            std::printf("FAIL %s\n", c.name);
        } else {
            std::printf("ok   %s\n", c.name);
        }
    }
    std::printf("\n%d cases, %d checks, %d failures\n",
                (int)tinytest::Registry().size(), tinytest::CheckCount(),
                tinytest::FailCount());
    const int result = tinytest::FailCount() ? 1 : 0;
    ReleaseMutex(testLock);
    CloseHandle(testLock);
    return result;
}
