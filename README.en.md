# SeedRe (芥子归元)

> Give your Windows PC a “system snapshot”: one-click backup, one-click restore when something goes wrong.  
> **中文** | [English](README.en.md)

**Portable · built-in rescue environment · no separate WinPE drive needed · BIOS/MBR and UEFI/GPT · Secure Boot supported · roll back to the pre-restore system · Chinese/English UI**

![Home](docs/img/gui-home.png)

![Reinstall mode](docs/img/gui-reinstall.png)

![Backup mode](docs/img/gui-backup.png)

![Restore mode](docs/img/gui-restore.png)

### About the name

- **Jiezi (芥子)**: one portable executable that packs an entire Windows system into a single image file;
- **Guiyuan (归元)**: restore it to a working state — the old system can still be rolled back to;
- **SeedRe**: `Seed` + `Re` (restore / recover), the same name as the Chinese one.

---

## What is this

SeedRe (芥子归元) is a **portable Windows system backup / restore tool**: it packages the running system drive into a WIM / ESD image. When Windows is broken, infected, or an upgrade fails, choose the image and the target partition and restore to the state at backup time with one click.

The program includes a small Linux rescue environment; when a restore needs a reboot, it enters it automatically and completes the replacement — no separate USB drive or PE needed. You can also install the rescue entry into the boot menu as a fallback for when Windows cannot start (menu name `SeedRecover`).

Who it is for: everyday users who want a “backup they can go back to”; repair / maintenance staff who image customer machines and restore them quickly; IT admins who need batch backups, command-line restores and cross-machine deployment.

## Support

| Item | Support |
|---|---|
| Windows | Windows 7 SP1 and later (UCRT included); Vista / 2003 / XP not supported |
| Architecture | Both a standalone 64-bit edition and a 32-bit compatible edition are available in the release |
| Boot | BIOS/MBR and UEFI/GPT both supported; Secure Boot (enabled or disabled) does not affect the program |
| Scenarios | In-place restore in normal Windows and in PE; ESP backup; “Return to old system” |
| Image formats | WIM / ESD / this product's encrypted image `.zje`; ReFS, GHOST / SNA / TBI not supported |

> Put images on a local partition the machine can access (e.g. an NTFS data drive); the rescue environment cannot read network shares or ReFS partitions, and images larger than 4 GB should not be stored on FAT32.
> Do not place the program folder on the C: drive to be restored; make a working system image before operating.

## Upgrade and automatic updates

Portable, overwrite-style upgrade: exit the program → overwrite the old folder with the new package (keep your own `Drivers\` folder).
The single-file edition can update automatically via “More features → Check for updates…”: check, download (resumable + SHA256 verification), and after confirmation replace files on the next reboot; old files are kept as `.old-<version>` for rollback.
Automatic updates are supported only for the **single-file edition on a local fixed disk**.

## How to report issues in this fork version

Please include: what you did, whether the target machine is BIOS or UEFI, the exact message (a photo is fine), and the `logs\` logs (in the UI: “More features >>” → “Pack logs” generates a support bundle).

- **Please report in Issues first**
- **Email: `ziwa0213@gmail.com`**


## Known limitations (selected)

- Release packages are **unsigned**: the first launch may trigger SmartScreen (“More info” → “Run anyway”); some antivirus software may block writing boot entries / formatting partitions — add it to your trusted list and retry; do not disable your security software.
- Only WIM / ESD / `.zje` are supported, and the target system volume must be NTFS; in BIOS text mode the rescue UI is English only.
- See the full list in [docs/33-已知问题与限制（1.0）.md](docs/33-已知问题与限制（1.0）.md).

## License and development

- Our own code is open source under the **MIT** license, see [LICENSE](LICENSE); the third-party component list and full license texts are in [THIRD_PARTY_LICENSES.txt](THIRD_PARTY_LICENSES.txt).

---

Thanks to all users who tested, provided logs and reported issues.
