#pragma once
// 运行目录搬迁（用户 2026-10-03 规格）—— 把日志统一到「程序目录\logs」一个位置：
//   · 程序在**光盘/写保护介质**上：无法写日志 → 复制整包到本地固定分区再运行；
//   · 程序在**U盘**上（即便可写）：GUI 询问、CLI 自动复制（GUI 保留"留在原处"选项）；
//   · 目的地 = **装了 Windows 的分区之外的第一顺序可写固定分区**（系统在 C: 就选 D:，
//     在 D: 就选 C:；含本机离线 Windows 分区，PE 下同样避开未来还原目标）；
//     没有别的可写分区时退回系统分区本身（GUI 文案会说明日志保不住）。
// 复制跳过 `logs\`（目的地已有日志只增不减）；新副本由原进程启动后原进程退出
// （GUI 不等待、互斥由副本接手；CLI 等待并透传退出码）。
#include <string>
#include <vector>

namespace seedrecover {

struct RelocatePlan {
    bool needed = false;          // 是否应搬迁（CD / U盘 / 目录不可写）
    std::wstring why;             // "cdrom" / "removable" / "readonly"
    std::wstring destDrive;       // 目标盘根（"D:\\"）；空 = 没有可用目的地
    std::wstring destRoot;        // 目标目录（"D:\\SeedRecover"）；空 = 没有可用目的地
    bool onlySystemDrive = false; // 目的地是系统分区（单分区机器；还原系统盘时保不住）
    unsigned long long needBytes = 0;
};

// 纯逻辑（单测）：候选取"系统分区之外的第一顺序"；都在系统分区上则用系统分区。
// 大小写不敏感；返回 0 = 无可用。avoidTarget（可选）= 目标盘符（还原时跳过）。
wchar_t SelectRelocateDrive(const std::vector<wchar_t>& candidates,
                            wchar_t systemLetter, wchar_t avoidTarget = 0);

// 程序副本落点候选（2026-11-14 用户第 1 条）：**必须穷举所有有盘符的固定分区**
// （光驱/可移动/网络盘不算），并且落点要放得下整包。
struct RelocateSlot {
    wchar_t letter = 0;
    unsigned long long availBytes = 0;
};
// 纯逻辑（单测）：按"非系统盘、非目标盘"优先 → 系统盘兜底 的顺序，返回**剩余空间
// 足够 needBytes** 的盘符；0 = 没有任何候选放得下（调用方应停止还原并提示，
// 不能继续进入重启/Linux）。avoidTarget 即使等于系统盘也不作为普通候选，
// 只有单分区兜底才允许系统盘。
wchar_t SelectRelocateDriveWithSpace(const std::vector<RelocateSlot>& candidates,
                                     unsigned long long needBytes,
                                     wchar_t systemLetter,
                                     wchar_t avoidTarget = 0);

// 纯逻辑（单测）：某盘符能否作为程序副本的候选。
// 只排除**程序当前所在分区**和**本次还原的目标分区**；同一物理盘的其它分区
// 允许（2026-11-15 现场：单盘 C:/D: 机器被误判“没有其它固定分区”）。
bool IsSettleCandidateDrive(wchar_t letter, wchar_t exeLetter,
                            wchar_t targetLetter);

// 纯逻辑（单测）：程序副本探针文件的完整路径。
// 不用 swprintf 的 `%s`（MinGW 的 C99 swprintf 把 `%s` 当窄串，宽路径会被截成
// 单字符，CreateFile 报 ERROR_PATH_NOT_FOUND=3，导致所有候选盘被判“不可写”）。
std::wstring BuildSettleProbeFile(const std::wstring& probeDir);

// SettleHome 后的日志根覆盖（LogBaseDir 优先返回它）；空 = 无覆盖。
void SetLogHomeOverride(const std::wstring& dir);

// 副契约目录（restore-task.conf|json 的写者/读者统一走这里）：
//   settle 后 = 新家；否则 = 程序目录（AppDir）。
std::wstring ContractDir();

// 纯逻辑（单测）：程序目录是否与目标分区同盘符（应触发 SettleHome）。
// 依据：还原只格式化目标分区，同盘不同分区的程序不受影响，无需搬迁。
bool ShouldSettleHome(const std::wstring& exeDir, wchar_t targetLetter);

// `<盘>:\SeedRecover` 残留目录的处置分类（PIT-156，2026-10-18）。
// 输入 = 目录的**顶层**条目名（文件/目录）；纯逻辑，Windows 侧收集器/清理器用它
// 决定"整个删掉还是留着"。规则（保守：看不出来就留）：
//   · 含 SeedRecover.exe / SeedRecoverUI.exe → Keep（SettleHome 搬来的程序的家）
//   · 含顶层 boot / scripts 目录（精确名）→ Keep（已安装启动菜单的救援载荷）
//   · 含我方一次性信号 {ea, logs, bootfix, source.txt, rescue-build.txt} → Delete
//   · 空目录 → Empty（删目录本身）
//   · 其余（认不出）→ Keep
enum class ZjrFolderKind { Keep, Delete, Empty };
ZjrFolderKind ClassifyZjrResidue(const std::vector<std::wstring>& topNames);

// ── 介质分类（用户 2026-11-09 规格）──────────────────────────────────────
// 判据 = 「重启进救援层后还能不能读到这个文件」：
//   · Fixed      本地固定盘 → 能读；
//   · Removable  U盘/移动硬盘 → 可能换机/被拔掉；
//   · Optical    光盘 → 重启后光驱可能不再挂载（实测：ISO 以 UDF 挂载的 E:，
//                救援层 /dev/sr0 mount=FAIL，镜像必然 image not found）；
//   · Network    UNC 或映射网络驱动器 → 救援层没有网络栈。
enum class MediaKind { Fixed, Removable, Optical, Network, Unknown };
MediaKind ClassifyMedia(const std::wstring& path);
// 写日志用的英文短标签（"fixed"/"removable"/"optical"/"network"/"unknown"）。
const char* MediaKindTag(MediaKind k);
// 是否需要先复制到本地固定盘（光盘 / U盘 / 网络 → true）。
bool MediaNeedsLocalCopy(MediaKind k);
// 路径是否落在指定盘符上（大小写不敏感；letter=0 或路径无盘符 → false）。
bool PathOnDrive(const std::wstring& path, wchar_t letter);
// 路径是否落在**正在运行的系统盘**（GetWindowsDirectoryW 所在盘）。
bool PathOnSystemDrive(const std::wstring& path);

// Local image staging keeps a fixed safety margin beyond the source file.
constexpr unsigned long long kImageCopySafetyMarginBytes = 512ull << 20;

// Pure check for local image staging: source size plus the safety margin must
// fit on the destination drive. Overflow is always refused.
bool ImageCopySpaceSufficient(unsigned long long imageBytes,
                              unsigned long long availableBytes);
// Read-only preflight shared by the GUI confirmation and copy worker. Checks
// both the source size and destination free space (including the safety
// margin) without creating directories or copying data. The optional output
// values let the GUI show the same facts before asking for confirmation.
bool CheckImageCopyLocalSpace(const std::wstring& src, const std::wstring& destDir,
                              unsigned long long* fileBytes,
                              unsigned long long* availableBytes,
                              std::string& error);

// 检测（只读探测，不写盘）：是否需要搬迁、有没有可搬的目的地。
RelocatePlan CheckRelocate();

// 复制整包（跳过 logs\）并启动新副本。
//   wait=true（CLI）：等子进程结束，退出码写入 *exitCode；
//   wait=false（GUI）：立刻返回，调用方应随后退出（单实例互斥由子进程接手）。
// 成功返回 true（调用方应立即退出）。err = 可展示给用户的失败原因（UTF-8）。
bool DoRelocate(const RelocatePlan& plan, bool wait, int* exitCode,
                std::string* err);

// 整包大小（递归，跳过 logs\）—— 用于目标盘剩余空间检查。
unsigned long long AppTreeSize();

// 日志根固定为 ProductRootDir()，返回的目录下只使用 logs 子目录；不再按
// Program Files、ProgramData、用户目录或盘根目录创建第二份日志家。
std::wstring LogBaseDir();

// 单一产品日志目录不可写时为 true。
bool LogHomeDegraded();

// 本函数创建 `<产品根>\Runtime\Temp` 并把 TEMP/TMP 固定到那里；不把
// 可写测试或运行临时文件散落到用户目录/系统临时目录。GUI/CLI 各调一次。
void EnsureTempDir();

// 克隆后**首启**搬迁（用户 2026-10-17 规格）：把数据盘上的旧日志位置搬回日志根
// （「先搬日志，再询问是否删除旧系统」）。
//   源 = 各固定盘（不含系统盘）的 `<盘>:\SeedRecover\logs`（PIT-059 软件目录回退）
//        与 `<盘>:\SeedRecover-logs`（PIT-137 黑匣子兜底窝，文件直接摊在根下）；
//   目的 = LogBaseDir() + `\logs`；
//   不覆盖同名文件（改名追加 ` (N)`）；跨卷/被占用走复制 + 登记「下次启动删除」；
//   搬空的源目录删掉，没搬空的（还有 bootfix 等）与兜底窝设**隐藏**。
// 返回一行摘要（调用方写日志，便于现场取证）；没有旧日志时返回空串。
std::string MigrateLogsToLogHome();

}  // namespace seedrecover
