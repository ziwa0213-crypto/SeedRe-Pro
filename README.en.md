# SeedRe Easy (芥子归元 · 懒人版)

<p align="center">Choose SeedRe Easy for a cleaner, more modern experience</p>

<p align="center"><a href="README.md">中文</a> | <b>English</b></p>

A modified fork of [zzjj-33/-SeedRe-](https://github.com/zzjj-33/-SeedRe-), a portable Windows system backup and restore tool.

It packs the running system drive into a WIM / ESD image (or its own encrypted `.zje` format). When Windows crashes, gets infected, or an update fails, pick the image and the target partition and restore it — and you can roll back to the pre-restore system. A small Linux rescue environment is built in: when a restore needs a reboot, it enters automatically and finishes the job, so you don't need a separate USB drive or WinPE. You can also add `SeedRecover` to the boot menu as a fallback for when Windows won't start at all.

## Screenshots

![Home](docs/img/gui-home.png)

![Reinstall mode](docs/img/gui-reinstall.png)

![Backup mode](docs/img/gui-backup.png)

![Restore mode](docs/img/gui-restore.png)

## What changed (why this fork)

The original SeedRe is already feature-complete, but its UI exposes too many entries at once. This Easy edition keeps the same UI and interaction flow as SeedRe Pro, with one more entry on the home page:

- Besides **Reinstall Windows**, **Restore a system backup** and **Back up the system**, the home page adds **Quick install**: in Windows PE it automatically reads `sources\\install.wim` or `sources\\install.esd`, then formats the drive letter you choose while preserving other partitions.
- Operations are split into wizard steps (find the PE image automatically → pick a drive letter → review), and formatting always goes through a confirmation page so you do not pick the wrong volume by mistake.
- Backups default to the fast WIM/XPRESS format for virtual machines and slower PCs. ESD remains available when a smaller image matters more than capture time.
- For virtual-machine backups, put the destination on a second virtual disk when possible. Two partitions on one virtual disk still compete for I/O.
- Less-used advanced options are collapsed by default; the default path finishes most tasks, and you expand them when you need to fine-tune.
- This edition is built locally from source only: the UI, file names and the `version` command show no version number, and there is no online update check — rebuild from newer source to update.
- Restoring a data partition requires explicit confirmation, skips boot repair and does not restart the computer.
- Feature packages are under **Tools → App and diagnostics**. The separate whole-disk repartitioning tool under **Tools → Cleanup** erases every partition on the selected disk and requires two confirmations.

## System and format support

| Item | Notes |
|---|---|
| Windows | Windows 7 SP1 and later (UCRT bundled); Vista / 2003 / XP not supported |
| Architecture | `SeedRe-Easy.exe` is an x86 launcher (32-bit Windows, or 64-bit Windows with WOW64); `SeedRe-Easy-x64.exe` is a native 64-bit launcher (for 64-bit PE without WOW64); the built-in rescue environment is x86_64 only |
| Boot | BIOS/MBR and UEFI/GPT both supported; works with Secure Boot on or off |
| Image formats | WIM, ESD and the `.zje` encrypted image; no ReFS, no GHOST / SNA / TBI |
| Other | Chinese/English UI, roll back to the pre-restore system |

**Before you start:**
- Keep the image on a local partition the machine can access directly (e.g. an NTFS data drive); do not put images larger than 4 GB on FAT32.
- Do not put the program folder on the C: drive you are about to overwrite or restore.
- Make a working system image before you touch anything.

## Build from Linux

Use the `lazy` branch. The Easy edition omits the version from the interface and the output filenames.

Install Bash, GNU Make, flock, Python 3.11+ with lzma and pefile, and MinGW-w64 GCC 14.2.0 (POSIX, x86 and x64). Set `LINUX_TOOLCHAIN` to the prefix containing `bin/`. Run these commands from the source root:

```bash
bash tools/build-linux.sh doctor
bash tools/build-linux.sh build --dry-run
bash tools/build-linux.sh build --jobs 2
```

Only the last command compiles. It writes `SeedRe-Easy.exe`, `SeedRe-Easy-x64.exe`, and their SHA-256 checksums to a new directory under `temp/evidence/`. No Wine, CMD or PowerShell is needed.

For an interactive walkthrough, run `bash tools/build-linux.sh preview`. This produces `SeedRe-Easy-Preview-x64.exe`, a standalone preview. Use `--arch x86` or `--arch all` for other targets, or `--dry-run` to inspect the plan. The Preview window uses sample images, partitions and simulated progress. Try backup, restore, reinstall and Tools, including confirmation, cancellation and going back. Quick Install simulates finding an image and lets you pick one NTFS volume. Use the sample password `1234`. The preview requests no elevation, does not change disks, boot entries or settings, and never connects to the network or restarts Windows. Closing the window clears the samples. Pass `--en` to the preview EXE for English.

## Reporting issues

For problems in this fork, open an [Issue](https://github.com/ziwa0213-crypto/SeedRe-Pro/issues) first, or email `ziwa0213@gmail.com`.

Please include:
1. What you did and at which step it failed
2. Whether the target machine boots via BIOS or UEFI
3. The exact message or error text (a photo of the screen is fine)
4. The logs under `logs\` (in the UI, “Tools → App and diagnostics → Export diagnostic logs” packages them for you)

## License

- The fork's own code is open source under **Apache-2.0**, see [LICENSE](LICENSE).
- The copyright and license notice of the upstream project SeedRe (MIT) is kept in [NOTICE](NOTICE).
- The third-party component list and full license texts are in [THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt).
