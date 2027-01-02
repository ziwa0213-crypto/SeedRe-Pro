"""Static regression checks for the VM-friendly backup defaults."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def read(path):
    return (ROOT / path).read_text("utf-8")


ui = read("src/gui/main_form_ui.cpp")
image_ui = read("src/gui/main_form_image.cpp")
backup = read("src/gui/main_form_backup.cpp")
grub = read("src/boot/grub.cpp")
skin = read("skin/main.xml")

assert 'wizard::select(m_PaintManager,L"FormatBox",2)' in ui
assert 'int fmt = pFmt ? pFmt->GetCurSel() : 2;' in image_ui
assert "速度优先 · WIM（默认，文件较大）" in skin
assert "THREAD_PRIORITY_NORMAL" in backup
assert "THREAD_PRIORITY_BELOW_NORMAL" not in backup
assert backup.count("FindDataDrive(source[0])") >= 2
assert "VolumeDiskIndex(avoid)" in grub
assert "avoidDisk < 0 && !fallback.empty()" in grub
print("test_backup_performance: PASS (fast WIM default, normal backup priority)")
