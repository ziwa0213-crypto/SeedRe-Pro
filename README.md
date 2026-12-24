# 芥子归元 SeedRe

> 给 Windows 电脑做「系统快照」：一键备份，出问题一键还原。  
> **中文** | [English](README.en.md)

**免安装 · 内置救援环境 · 不用另做 WinPE 启动盘 · 支持 BIOS/MBR 与 UEFI/GPT · 支持 Secure Boot · 可回退到还原前的系统 · 中英双语**

![首页](docs/img/gui-home.png)

![重装模式](docs/img/gui-reinstall.png)

![备份模式](docs/img/gui-backup.png)

![恢复模式](docs/img/gui-restore.png)

## 简要介绍

芥子归元（SeedRe）是**免安装的 Windows 系统备份 / 还原工具**：把正在使用的系统盘打包成
WIM / ESD 镜像，系统坏了、中了病毒或升级失败时，选好镜像和目标分区，点一下就能恢复到
备份时的状态。

程序自带精简的 Linux 救援环境，需要重启才能还原时自动进入并完成替换，不用另外准备
U 盘或 PE；也可以把救援入口装进开机菜单（`SeedRecover`），作为 Windows 进不去时的兜底。

本仓库是 [zzjj-33/-SeedRe-](https://github.com/zzjj-33/-SeedRe-) 的 Fork（SeedRe Pro）。

## 为什么有这个 Fork

SeedRe 原版功能已经完整，但界面和菜单偏「什么都能做」。这个 Fork（SeedRe Pro）想做的是**更简洁、更现代的操作体验**：

- **沿用原版引擎**：备份、还原与救援链路仍然来自 SeedRe，风险边界与安全逻辑不变。
- **只重做看得见的部分**：首页只保留「重装 Windows / 恢复系统备份 / 备份系统」三个入口，选定任务后按步骤走。
- **一步只做一件事**：流程拆成「选镜像 → 选分区 → 核对信息」，写入前必须核对确认。
- **高级选项默认收起**：默认路径就能完成大部分任务，细节留给需要的人。
- **克制**：不做「整盘一键装机」这类省事但不可控的入口；每个提示都讲清后果，不替用户做决定。

## 支持

| 项目 | 支持情况 |
|---|---|
| Windows | Windows 7 SP1 及以后（UCRT 已随包）；Vista / 2003 / XP 不支持 |
| 架构 | 64 位版（`-x64.exe`，`SeedRecoverUI.exe`）与 32 位版（`SeedRecoverUI_x86.exe`）均有发行；救援环境固定为 x86_64 |
| 引导 | BIOS/MBR、UEFI/GPT 都支持；Secure Boot 开或关都不影响程序运行 |
| 镜像格式 | WIM / ESD / 本产品加密镜像 `.zje`；不支持 ReFS、GHOST / SNA / TBI |

> 镜像请放在本机可访问的本地分区（如 NTFS 数据盘），大于 4 GB 的镜像不要放 FAT32；
> 程序目录不要放在要还原的 C 盘，操作前请先做一份能用的系统镜像。

## 在该 Fork 中遇到问题

反馈请带上：做了什么操作、目标机器是 BIOS 还是 UEFI、提示原文（可拍照）、`logs\` 日志
（界面「更多功能 >>」→「打包日志」可生成支持包）。

- 优先在 [Issues](https://github.com/ziwa0213-crypto/SeedRe-Pro/issues) 中反馈
- 邮箱：`ziwa0213@gmail.com`

## 许可证

- 本项目自有代码以 **Apache-2.0** 许可证开源，详见 [LICENSE](LICENSE)。
- 原项目（SeedRe，MIT）的版权与许可声明保留在 [NOTICE](NOTICE)。
- 第三方组件清单及各许可全文见 [THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt)。
