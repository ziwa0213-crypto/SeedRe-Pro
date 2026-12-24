# SeedRe Easy (芥子归元 · 懒人版)

> Give your Windows PC a “system snapshot”: one-click backup, one-click restore when something goes wrong — plus one-click install from Windows PE.  
> [中文](README.md) | **English**

**Portable · built-in rescue environment · no separate WinPE drive needed · BIOS/MBR and UEFI/GPT · Secure Boot supported · roll back to the pre-restore system · Chinese/English UI**

![Home](docs/img/gui-home.png)

![Reinstall mode](docs/img/gui-reinstall.png)

![Backup mode](docs/img/gui-backup.png)

![Restore mode](docs/img/gui-restore.png)

## Overview

SeedRe Easy (懒人版) is built on [SeedRe](https://github.com/zzjj-33/-SeedRe-). On top of backup / restore /
reinstall, the home page adds **Quick install**: in Windows PE it wipes an entire internal drive and
installs Windows.

Everything else is the same as the original: pack the running system drive into a WIM / ESD image,
then pick the image and the target partition to restore to the backed-up state when Windows breaks,
gets infected, or an upgrade fails. A small Linux rescue environment is built in; restores that need
a reboot enter it automatically and complete the replacement, and you can also install the rescue
entry into the boot menu (`SeedRecover`) as a fallback.

This edition is **built locally from source only**: the UI, file names, file properties and the
`version` command show no version number, and there is no online update check — rebuild from newer
source to update. Build instructions: [WIZARD.md](WIZARD.md).

## Why this edition

SeedRe Easy (懒人版) is a simplified edition of SeedRe Pro: same engine and the same clean UI, plus a **Quick install** entry on the home page — in Windows PE it wipes an entire internal drive and installs Windows.

This edition is built locally from source only; it shows no version number and does not check for online updates.

## Support

| Item | Support |
|---|---|
| Windows | Windows 7 SP1 and later (UCRT included); Vista / 2003 / XP not supported |
| Architecture | `芥子还原-懒人版.exe` is an x86 launcher (32-bit Windows, or 64-bit Windows with WOW64); `芥子还原-懒人版-x64.exe` is a native 64-bit launcher (for 64-bit PE without WOW64); the rescue environment is x86_64 only |
| Boot | BIOS/MBR and UEFI/GPT both supported; Secure Boot (on or off) does not affect the program |
| Image formats | WIM / ESD / this product's encrypted image `.zje`; ReFS, GHOST / SNA / TBI not supported |

> Keep images on a local partition the machine can access (e.g. an NTFS data drive); do not store
> images larger than 4 GB on FAT32. Do not place the program folder on the C: drive to be restored,
> and make a working system image before operating.

## Reporting issues in this fork

Please include: what you did, whether the target machine is BIOS or UEFI, the exact message
(a photo is fine), and the `logs\` logs (in the UI: “Tools → App and diagnostics → Export diagnostic
logs” generates a support bundle).

- Please report in [Issues](https://github.com/ziwa0213-crypto/SeedRe-Pro/issues) first
- Email: `ziwa0213@gmail.com`

## License

- Our own code is open source under the **Apache-2.0** license — see [LICENSE](LICENSE).
- The copyright and license notice of the upstream project (SeedRe, MIT) is kept in [NOTICE](NOTICE).
- The third-party component list and full license texts are in [THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt).
