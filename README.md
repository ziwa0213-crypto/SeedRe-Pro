# 芥子归元 SeedRe Pro

<p align="center">选择 芥子(SeedRe) PRO 让你获得一个更简洁 更现代化的操作体验</p>

<p align="center"><b>中文</b> | <a href="README.en.md">English</a></p>

基于 [zzjj-33/-SeedRe-](https://github.com/zzjj-33/-SeedRe-) 的修改版（Fork），一个免安装的 Windows 系统备份与还原工具。

它可以把正在使用的系统盘打包成 WIM / ESD（或自带加密格式 `.zje`）镜像；系统崩了、中病毒或更新失败时，选好镜像和目标分区就能恢复，也支持回退到还原前的系统。程序内置了一套精简的 Linux 救援环境，需要重启才能还原时会自动切进去完成操作，不用另外拿 U 盘做 WinPE；也可以把 `SeedRecover` 写进开机启动菜单，留着给 Windows 彻底进不去的时候兜底。

## 界面预览

![首页](docs/img/gui-home.png)

![重装模式](docs/img/gui-reinstall.png)

![备份模式](docs/img/gui-backup.png)

![恢复模式](docs/img/gui-restore.png)

## 改了什么（为什么 Fork）

这个 Fork 保留了 SeedRe Pro 的向导界面，并合入上游的备份、还原和救援功能更新：

- 首页只保留三个常用入口：**重装 Windows**、**恢复系统备份**、**备份系统**。
- 操作拆成向导步骤（选镜像 → 选分区 → 核对信息），真正写入磁盘前必须过一遍确认页，避免手滑选错盘。
- 不常用的高级选项默认收起，常规任务按默认路径就能跑完，需要细调再展开。
- 刻意不做「整盘一键装机」这类省事但容易出事故的快捷入口；涉及覆盖和写入的提示都会写清后果，不替用户做决定。
- 恢复数据分区需要明确确认，写入完成后不修复引导、不重启。
- 「工具箱 → 程序与诊断」可管理功能包。「工具箱 → 清理与卸载」中的整盘重新分区工具需两次确认，会删除所选硬盘上的全部分区。

## 环境与格式支持

| 项目 | 说明 |
|---|---|
| 系统版本 | Windows 7 SP1 及以上（已随包附带 UCRT）；不支持 Vista / 2003 / XP |
| 程序架构 | `SeedRe-Pro.exe` 使用 x86 启动器，适用于 32 位 Windows 和支持 WOW64 的 64 位 Windows；`SeedRe-Pro-x64.exe` 为原生 64 位启动器，无需 WOW64。内置救援环境固定为 x86_64 |
| 引导方式 | 支持 BIOS/MBR 与 UEFI/GPT；无论 Secure Boot 开或关都能正常使用 |
| 镜像格式 | 支持 WIM、ESD 和 `.zje` 加密镜像；不支持 ReFS，也不支持 GHOST / SNA / TBI |
| 其他 | 中英双语，支持回退到还原前的系统 |

**操作前注意几件事：**
- 镜像请放在本机能直接访问的本地分区（比如 NTFS 数据盘）；大于 4 GB 的镜像不要放 FAT32 分区。
- 不要把程序目录放在准备被覆盖还原的 C 盘里。
- 动手前先备一份确认可用的系统镜像。

## 在 Linux 上构建

本版对应 `main` 分支。正式版使用 `v上游版本号-修订号`，本次从 `v1.0.2.1-1` 开始。重复构建不自动改号。

需要 Bash、GNU Make、flock、Python 3.11+（含 lzma、pefile），以及 MinGW-w64 GCC 14.2.0 的 x86 和 x64 POSIX 工具链。将 `LINUX_TOOLCHAIN` 指向包含 `bin/` 的工具链前缀，在源码根目录执行：

```bash
bash tools/build-linux.sh doctor
bash tools/build-linux.sh build --dry-run
bash tools/build-linux.sh build --jobs 2
```

只有最后一条会编译。`SeedRe-Pro.exe`、`SeedRe-Pro-x64.exe` 和 SHA-256 校验清单保存在 `temp/evidence/` 下的新目录中。构建过程无需 Wine、CMD 或 PowerShell。

要体验完整向导，执行 `bash tools/build-linux.sh preview`，默认生成独立的 `SeedRe-Pro-Preview-x64.exe`。可附加 `--arch x86` 或 `--arch all`，只检查计划则附加 `--dry-run`。预览窗口标有“预览版”，使用示例文件、分区和模拟进度。可选择备份、恢复、重装、工具箱，测试确认、取消和返回。密码步骤请用示例值 `1234`。预览不申请管理员权限，不改磁盘、引导或系统设置，不联网、不重启，关闭后清空示例记录。

## 问题反馈

这个 Fork 里遇到问题，优先提 [Issue](https://github.com/ziwa0213-crypto/SeedRe-Pro/issues)，或者发邮件到 `ziwa0213@gmail.com`。

反馈时麻烦带上这几样信息，方便定位：
1. 你具体做了什么操作、在哪一步出的错
2. 目标机器是 BIOS 还是 UEFI 引导
3. 提示或报错原文（直接拍屏也行）
4. `logs\` 目录下的日志（在界面点「工具箱 → 程序与诊断 → 打包诊断日志」可以直接打包）

## 许可证

- 本 Fork 自有代码以 **Apache-2.0** 协议开源，详见 [LICENSE](LICENSE)。
- 原项目 SeedRe（MIT 协议）的版权与许可声明保留在 [NOTICE](NOTICE)。
- 第三方组件清单及各协议全文见 [THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt)。
