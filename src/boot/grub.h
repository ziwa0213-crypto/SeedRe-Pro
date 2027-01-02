#pragma once
// GRUB4DOS 当前部署：本次目标分区根必需的 grldr.mbr/grldr/menu.lst（隐藏）
// + <部署分区>:\Program Files\SeedRecoverEasy\System\Rescue\*（PIT-058/059/332）；
// 日志按 LogBaseDir。启动器受 GRUB4DOS 限制仍在根目录，内核与 initramfs
// 不再另建 C:\SeedRecover。
#include <string>

namespace seedrecover {

constexpr wchar_t kRecoveryDir[] = L"SeedRecover";

// BIOS 部署盘上的救援载荷目录。GRUB4DOS 菜单中的空格用反斜杠转义。
std::wstring RescuePayloadDir(const std::wstring& deployDrive);

// 定位数据盘根目录（如 L"D:\\"），找不到返回空串。默认优先 D:；已知源盘时
// 优先选择不同物理磁盘，避免虚拟机在同一虚拟磁盘上读写争用，再回退到固定盘。
// avoidLetter（2026-10-18 Q1）：非 0 时跳过该盘符（还原时排除目标盘，防契约写进会被格式化的盘）。
std::wstring FindDataDrive(wchar_t avoidLetter = 0);

// 系统盘根目录（Windows 所在盘，如 L"C:\\"）。
std::wstring SystemDrive();

// 当前 exe 所在目录。
std::wstring ExeDir();

// 复制 exe 自带 bootfiles/grldr[.mbr] 到指定盘根目录。返回成功数（0-2）。
int DeployGrldr(const std::wstring& deployDrive, const std::wstring& exeDir,
                std::string& log);

// 生成 <deployDrive>\menu.lst（kernel + initrd，PIT-006）。
// temporary=true 写入 zjentry=temp（一次性暂存），否则 zjentry=menu（常驻菜单）；
// 救援层据此区分是否显示 5 秒镜像选择（2026-12-04）。
bool WriteMenuLst(const std::wstring& deployDrive, std::string& log,
                  bool temporary = false);

// 复制 vmlinuz/initramfs 到
// <deployDrive>\Program Files\SeedRecoverEasy\System\Rescue。
bool CopyBootFiles(const std::wstring& deployDrive, const std::wstring& exeDir,
                   std::string& log);

// NeedsInstall 四项检查：目录 + grldr.mbr + menu.lst + BCD 条目。
bool NeedsInstall(std::string& detail);

// 清除引导层（「清除引导项」按钮用）：删 BCD 恢复条目 + 清除 {bootmgr}
// 中属于本程序的 bootsequence 引用，保留其它单次选择；引用解除后才清救援文件。
bool RemoveBootLayer(std::string& log);

// 一键安装引导层到 deployDrive（含 BCD 条目创建）。返回 true 表示全部就绪。
// temporary=true：日常还原的一次性条目（独立 GUID/名称，首启自动清理）；
// temporary=false：用户显式「安装菜单」的常驻条目。
bool InstallBootLayer(const std::wstring& deployDrive,
                      const std::wstring& exeDir, std::string& log,
                      bool temporary = false);

// 升级自愈（beta.14，PIT-239）：已装过旧版菜单的机器，把 menu.lst 标题/内核参数
// 与 BCD 描述刷新成当前文案。只重写小文本、不重拷载荷；没装过则什么都不做。
bool RefreshBootLayerNames(const std::wstring& deployDrive,
                           const std::wstring& exeDir, std::string& log);

// 还原后自愈（beta.14，PIT-243）：救援层把载荷写回新系统根时留
// <系统盘>\SeedRecover\menu-redeploy.txt（bcd=pending）——BIOS 的启动项在
// \Boot\BCD，Linux 侧改不了。这里在 Windows 启动时补建 BCD 条目。
bool EnsureMenuAfterRestore(std::string& log);

// ── UEFI（GPT）分支 ──────────────────────────────────────────────
// 临时给 ESP 分配一个盘符（mountvol X: /s，需管理员）。成功返回 L"X:\\"。
std::wstring MountEsp(std::string& log);
void TrackTemporaryEspMount(const std::wstring& root);
void UnmountEsp(const std::wstring& espRoot, std::string& log);

}  // namespace seedrecover
