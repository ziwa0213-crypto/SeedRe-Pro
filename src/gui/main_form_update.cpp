// SeedRe Easy is built locally. It has no online release channel.
#include "common/i18n.h"
#include "main_form.h"
#include <windows.h>

void CMainForm::ShowLocalEditionInfo() {
    ::MessageBoxW(m_hWnd,
        seedrecover::Tr(L"懒人版仅由源码在本地构建。需要更新时，请用新的源码重新编译。\n\n一键装机只在 Windows PE 中执行，只格式化选定的 NTFS 分区，保留其他分区。"),
        seedrecover::Tr(L"芥子还原 · 懒人版"),MB_OK | MB_ICONINFORMATION);
}
