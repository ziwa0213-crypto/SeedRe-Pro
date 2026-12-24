# 芥子归元 SeedRe · 懒人版

> 给 Windows 电脑做「系统快照」：一键备份，出问题一键还原；PE 里还能「一键装机」。  
> **中文** | [English](README.en.md)

**免安装 · 内置救援环境 · 不用另做 WinPE 启动盘 · 支持 BIOS/MBR 与 UEFI/GPT · 支持 Secure Boot · 可回退到还原前的系统 · 中英双语**

![首页](docs/img/gui-home.png)

![重装模式](docs/img/gui-reinstall.png)

![备份模式](docs/img/gui-backup.png)

![恢复模式](docs/img/gui-restore.png)

## 简要介绍

懒人版（SeedRe Easy）基于 [芥子归元 SeedRe](https://github.com/zzjj-33/-SeedRe-) 制作，在保留「备份 / 还原 / 重装」的基础上，
首页增加了「一键装机」：在 Windows PE 中清空一整块内置硬盘并安装 Windows。

其余与原版一致：把正在使用的系统盘打包成 WIM / ESD 镜像，系统坏了、中了病毒或升级失败时，
选好镜像和目标分区，点一下就能恢复到备份时的状态；程序自带精简的 Linux 救援环境，需要重启才能
还原时自动进入并完成替换，也可以把救援入口装进开机菜单（`SeedRecover`）。

本版**只从源码在本地构建**：界面、文件名、属性显示名称和 `version` 命令都不显示版本号，也不检查
在线更新；需要更新时用新源码重新编译。构建方法见 [WIZARD.md](WIZARD.md)。

## 为什么有这个版本

懒人版（SeedRe Easy）是 SeedRe Pro 的简化版本：沿用原版引擎和同一套简洁界面，首页多了一个「一键装机」——在 Windows PE 中清空一整块内置硬盘并安装 Windows。

本版只从源码在本地构建，不显示版本号，也不检查在线更新。

## 支持

| 项目 | 支持情况 |
|---|---|
| Windows | Windows 7 SP1 及以后（UCRT 已随包）；Vista / 2003 / XP 不支持 |
| 架构 | `芥子还原-懒人版.exe` 为 x86 启动器（32 位系统或带 WOW64 的 64 位系统）；`芥子还原-懒人版-x64.exe` 为原生 64 位启动器（支持无 WOW64 的 64 位 PE）；救援环境固定为 x86_64 |
| 引导 | BIOS/MBR、UEFI/GPT 都支持；Secure Boot 开或关都不影响程序运行 |
| 镜像格式 | WIM / ESD / 本产品加密镜像 `.zje`；不支持 ReFS、GHOST / SNA / TBI |

> 镜像请放在本机可访问的本地分区（如 NTFS 数据盘），大于 4 GB 的镜像不要放 FAT32；
> 程序目录不要放在要还原的 C 盘，操作前请先做一份能用的系统镜像。

## 在该 Fork 中遇到问题

反馈请带上：做了什么操作、目标机器是 BIOS 还是 UEFI、提示原文（可拍照）、`logs\` 日志
（界面「工具箱 → 程序与诊断 → 打包诊断日志」可生成支持包）。

- 优先在 [Issues](https://github.com/ziwa0213-crypto/SeedRe-Pro/issues) 中反馈
- 邮箱：`ziwa0213@gmail.com`

## 许可证

- 本项目自有代码以 **Apache-2.0** 许可证开源，详见 [LICENSE](LICENSE)。
- 原项目（SeedRe，MIT）的版权与许可声明保留在 [NOTICE](NOTICE)。
- 第三方组件清单及各许可全文见 [THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt)。
