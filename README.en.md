# SeedRe Pro (芥子归元)

[中文](README.md) | **English**

A modified fork of [zzjj-33/-SeedRe-](https://github.com/zzjj-33/-SeedRe-), a portable Windows system backup and restore tool.

It packs the running system drive into a WIM / ESD image (or its own encrypted `.zje` format). When Windows crashes, gets infected, or an update fails, pick the image and the target partition and restore it — and you can roll back to the pre-restore system. A small Linux rescue environment is built in: when a restore needs a reboot, it enters automatically and finishes the job, so you don't need a separate USB drive or WinPE. You can also add `SeedRecover` to the boot menu as a fallback for when Windows won't start at all.

## Screenshots

![Home](docs/img/gui-home.png)

![Reinstall mode](docs/img/gui-reinstall.png)

![Backup mode](docs/img/gui-backup.png)

![Restore mode](docs/img/gui-restore.png)

## What changed (why this fork)

The original SeedRe is already feature-complete, but its UI exposes too many entries at once. This fork leaves the backup, restore and rescue logic untouched, and only redoes the UI and interaction flow:

- The home page keeps just three common entries: **Reinstall Windows**, **Restore a system backup**, and **Back up the system**.
- Operations are split into wizard steps (pick image → pick partition → review), and writing to disk always goes through a confirmation page so you don't pick the wrong drive by mistake.
- Less-used advanced options are collapsed by default; the default path finishes most tasks, and you expand them when you need to fine-tune.
- It deliberately skips "wipe the whole disk and install" one-click shortcuts that are easy but risky; every prompt about overwriting and writing spells out the consequences instead of deciding for you.

## System and format support

| Item | Notes |
|---|---|
| Windows | Windows 7 SP1 and later (UCRT bundled); Vista / 2003 / XP not supported |
| Architecture | 64-bit (`-x64.exe`, `SeedRecoverUI.exe`) and 32-bit (`SeedRecoverUI_x86.exe`) builds; the built-in rescue environment is x86_64 only |
| Boot | BIOS/MBR and UEFI/GPT both supported; works with Secure Boot on or off |
| Image formats | WIM, ESD and the `.zje` encrypted image; no ReFS, no GHOST / SNA / TBI |
| Other | Chinese/English UI, roll back to the pre-restore system |

**Before you start:**
- Keep the image on a local partition the machine can access directly (e.g. an NTFS data drive); do not put images larger than 4 GB on FAT32.
- Do not put the program folder on the C: drive you are about to overwrite or restore.
- Make a working system image before you touch anything.

## Reporting issues

For problems in this fork, open an [Issue](https://github.com/ziwa0213-crypto/SeedRe-Pro/issues) first, or email `ziwa0213@gmail.com`.

Please include:
1. What you did and at which step it failed
2. Whether the target machine boots via BIOS or UEFI
3. The exact message or error text (a photo of the screen is fine)
4. The logs under `logs\` (in the UI, “More features >>” → “Pack logs” packages them for you)

## License

- The fork's own code is open source under **Apache-2.0**, see [LICENSE](LICENSE).
- The copyright and license notice of the upstream project SeedRe (MIT) is kept in [NOTICE](NOTICE).
- The third-party component list and full license texts are in [THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt).
