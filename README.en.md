# SeedRe Pro (芥子归元)

<p align="center">Choose SeedRe Pro for a cleaner, more modern experience</p>

<p align="center"><a href="README.md">中文</a> | <b>English</b></p>

A modified fork of [zzjj-33/-SeedRe-](https://github.com/zzjj-33/-SeedRe-), a portable Windows system backup and restore tool.

It packs the running system drive into a WIM / ESD image (or its own encrypted `.zje` format). When Windows crashes, gets infected, or an update fails, pick the image and the target partition and restore it — and you can roll back to the pre-restore system. A small Linux rescue environment is built in: when a restore needs a reboot, it enters automatically and finishes the job, so you don't need a separate USB drive or WinPE. You can also add `SeedRecover` to the boot menu as a fallback for when Windows won't start at all.

## Screenshots

![Home](docs/img/gui-home.png)

![Reinstall mode](docs/img/gui-reinstall.png)

![Backup mode](docs/img/gui-backup.png)

![Restore mode](docs/img/gui-restore.png)

## What changed (why this fork)

This fork integrates upstream backup, restore and rescue improvements into the SeedRe Pro wizard:

- The home page keeps just three common entries: **Reinstall Windows**, **Restore a system backup**, and **Back up the system**.
- Operations are split into wizard steps (pick image → pick partition → review), and writing to disk always goes through a confirmation page so you don't pick the wrong drive by mistake.
- Less-used advanced options are collapsed by default; the default path finishes most tasks, and you expand them when you need to fine-tune.
- It deliberately skips "wipe the whole disk and install" one-click shortcuts that are easy but risky; every prompt about overwriting and writing spells out the consequences instead of deciding for you.
- Restoring a data partition requires explicit confirmation, skips boot repair and does not restart the computer.
- Feature packages are under **Tools → App and diagnostics**. The separate whole-disk repartitioning tool under **Tools → Cleanup** erases every partition on the selected disk and requires two confirmations.

## System and format support

| Item | Notes |
|---|---|
| Windows | Windows 7 SP1 and later (UCRT bundled); Vista / 2003 / XP not supported |
| Architecture | `SeedRe-Pro.exe` is the x86 launcher (32-bit Windows or 64-bit Windows with WOW64); `SeedRe-Pro-x64.exe` is native x64 and works without WOW64. The rescue environment requires x86_64. |
| Boot | BIOS/MBR and UEFI/GPT both supported; works with Secure Boot on or off |
| Image formats | WIM, ESD and the `.zje` encrypted image; no ReFS, no GHOST / SNA / TBI |
| Other | Chinese/English UI, roll back to the pre-restore system |

**Before you start:**
- Keep the image on a local partition the machine can access directly (e.g. an NTFS data drive); do not put images larger than 4 GB on FAT32.
- Do not put the program folder on the C: drive you are about to overwrite or restore.
- Make a working system image before you touch anything.

## Build from Linux

Use the `main` branch. The public version follows `v<upstream>-<revision>`, starting at `v1.0.2.1-1`. Rebuilding does not increment it.

Install Bash, GNU Make, flock, Python 3.11+ with lzma and pefile, and MinGW-w64 GCC 14.2.0 (POSIX, x86 and x64). Set `LINUX_TOOLCHAIN` to the prefix containing `bin/`. Run these commands from the source root:

```bash
bash tools/build-linux.sh doctor
bash tools/build-linux.sh build --dry-run
bash tools/build-linux.sh build --jobs 2
```

Only the last command compiles. It writes `SeedRe-Pro.exe`, `SeedRe-Pro-x64.exe`, and their SHA-256 checksums to a new directory under `temp/evidence/`. No Wine, CMD or PowerShell is needed.

For an interactive walkthrough, run `bash tools/build-linux.sh preview`. This produces `SeedRe-Pro-Preview-x64.exe`, a standalone preview. Use `--arch x86` or `--arch all` for other targets, or `--dry-run` to inspect the plan. The Preview window uses sample images, partitions and simulated progress. Try backup, restore, reinstall and Tools, including confirmation, cancellation and going back. Use the sample password `1234`. The preview requests no elevation, does not change disks, boot entries or settings, and never connects to the network or restarts Windows. Closing the window clears the samples. Pass `--en` to the preview EXE for English.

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
