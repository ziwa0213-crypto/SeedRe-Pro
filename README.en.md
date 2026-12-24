# SeedRe (芥子归元)

> Give your Windows PC a “system snapshot”: one-click backup, one-click restore when something goes wrong.  
> [中文](README.md) | **English**

**Portable · built-in rescue environment · no separate WinPE drive needed · BIOS/MBR and UEFI/GPT · Secure Boot supported · roll back to the pre-restore system · Chinese/English UI**

![Home](docs/img/gui-home.png)

![Reinstall mode](docs/img/gui-reinstall.png)

![Backup mode](docs/img/gui-backup.png)

![Restore mode](docs/img/gui-restore.png)

## Overview

SeedRe (芥子归元) is a **portable Windows system backup / restore tool**: it packs the running
system drive into a WIM / ESD image. When Windows is broken, infected, or an upgrade fails,
pick the image and the target partition and restore it to the backed-up state with one click.

The program ships with a small Linux rescue environment; when a restore needs a reboot, it
enters automatically and completes the replacement — no separate USB drive or PE needed. You
can also install the rescue entry into the boot menu (`SeedRecover`) as a fallback for when
Windows cannot start.

This repository is a fork of [zzjj-33/-SeedRe-](https://github.com/zzjj-33/-SeedRe-) (SeedRe Pro).

## Why this fork

SeedRe is already feature-complete, but its UI and menus lean toward “everything at once”. This fork (SeedRe Pro) aims for a **simpler, more modern experience**:

- **Same engine**: backup, restore and the rescue chain still come from SeedRe — risk boundaries and safety logic are unchanged.
- **Only the visible part is redone**: the home page keeps just three entries — Reinstall Windows / Restore a system backup / Back up the system — and each task proceeds step by step.
- **One thing at a time**: flows are split into “pick image → pick partition → review”, and you must confirm before anything is written.
- **Advanced options are collapsed by default**: the default path handles most tasks; details are there for those who need them.
- **Restraint**: no “wipe the whole disk and install” shortcut; every prompt explains the consequence and leaves the decision to you.

## Support

| Item | Support |
|---|---|
| Windows | Windows 7 SP1 and later (UCRT included); Vista / 2003 / XP not supported |
| Architecture | Both a 64-bit build (`-x64.exe`, `SeedRecoverUI.exe`) and a 32-bit build (`SeedRecoverUI_x86.exe`) are released; the rescue environment is x86_64 only |
| Boot | BIOS/MBR and UEFI/GPT both supported; Secure Boot (on or off) does not affect the program |
| Image formats | WIM / ESD / this product's encrypted image `.zje`; ReFS, GHOST / SNA / TBI not supported |

> Keep images on a local partition the machine can access (e.g. an NTFS data drive); do not store
> images larger than 4 GB on FAT32. Do not place the program folder on the C: drive to be restored,
> and make a working system image before operating.

## Reporting issues in this fork

Please include: what you did, whether the target machine is BIOS or UEFI, the exact message
(a photo is fine), and the `logs\` logs (in the UI: “More features >>” → “Pack logs” generates
a support bundle).

- Please report in [Issues](https://github.com/ziwa0213-crypto/SeedRe-Pro/issues) first
- Email: `ziwa0213@gmail.com`

## License

- Our own code is open source under the **Apache-2.0** license — see [LICENSE](LICENSE).
- The copyright and license notice of the upstream project (SeedRe, MIT) is kept in [NOTICE](NOTICE).
- The third-party component list and full license texts are in [THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt).
