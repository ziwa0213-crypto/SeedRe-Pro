"""Keep easy install scoped to one PE-selected volume and one detected image."""
from pathlib import Path
from xml.etree import ElementTree as ET
import unittest

ROOT = Path(__file__).resolve().parents[1]


def source(path):
    return (ROOT / path).read_text("utf-8")


class QuickInstallTest(unittest.TestCase):
    def test_home_action_only_selects_a_target_letter(self):
        skin = source("skin/main.xml")
        nodes = {element.get("name"): element for element in ET.fromstring(skin).iter()}
        self.assertIn("QuickTask", nodes)
        for obsolete in ("QuickIsoBox", "QuickEditionBox", "QuickPick", "QuickRead"):
            self.assertIn(obsolete, nodes)
            self.assertEqual(nodes[obsolete].get("visible"), "false")
        self.assertIn("QuickDiskBox", nodes)
        self.assertIn("选择盘符后格式化", nodes["QuickTask"].get("tooltip", ""))

    def test_pe_source_is_discovered_without_manual_selection(self):
        media = source("src/app/quick_media.cpp")
        form = source("src/gui/main_form_quick.cpp")
        for name in ("install.wim", "install.esd"):
            self.assertIn(name, media)
        self.assertIn('parent.c_str(),L"sources"', media)
        self.assertIn("QuickSourceDisk", source("src/app/quick_install.cpp"))
        self.assertIn("DRIVE_REMOVABLE", media)
        self.assertIn("directInstallFile", media)
        self.assertNotIn("q::inspect(", form)
        self.assertIn("正在查找 PE 盘内的 install.wim/install.esd", form)
        self.assertIn("q::discover(q::localRoots()", form)
        self.assertIn("m_quick.edition=0", form)
        self.assertIn("QuickTargets()", form)
        self.assertIn("install.wim/install.esd", form)

    def test_install_uses_existing_partition_restore_path(self):
        core = source("src/app/quick_install.cpp")
        self.assertNotIn("QuickDiskWriter", core)
        self.assertNotIn("IOCTL_DISK_DELETE_DRIVE_LAYOUT", core)
        self.assertIn("RestorePath::InPlace", core)
        self.assertIn("restore.formatTarget=true", core)
        self.assertIn("PrepareTargetVolumeChecked", source("src/app/ops_inplace.cpp"))
        self.assertIn("BuildStagedTargetIdentity", core)
        self.assertIn("sameTargetLocation", core)
        self.assertIn("verifiedInstallTarget", core)

    def test_full_image_and_target_checks_precede_formatting(self):
        core = source("src/app/quick_install.cpp")
        self.assertIn("engine.Verify(", core)
        run = core.split("void RunQuickInstall(", 1)[1]
        ordered = [
            "verifyInstallImage(",
            "BuildStagedTargetIdentity(",
            "restore.path=RestorePath::InPlace",
            "restore.formatTarget=true",
            "StageRestore(",
        ]
        offsets = [run.index(token) for token in ordered]
        self.assertEqual(offsets, sorted(offsets))
        self.assertIn("FILE_SHARE_READ", core)

    def test_only_selected_volume_is_described_as_formatted(self):
        form = source("src/gui/main_form_quick.cpp")
        view = source("src/gui/wizard_view.cpp")
        self.assertIn("格式化所选盘符", form)
        self.assertIn("其他分区保留", form)
        self.assertIn("m_quick.targets", form)
        self.assertIn("格式化哪个盘符", view)
        self.assertNotIn("清空整块硬盘", form + view)

    def test_other_restore_and_cli_paths_are_unchanged(self):
        self.assertNotIn("RunQuickInstall(", source("src/gui/main_form_restore.cpp"))
        self.assertNotIn("RunQuickInstall(", source("src/cli/main.cpp"))
        self.assertIn("Task::Quick", source("src/gui/main_form_notice.cpp"))


if __name__ == "__main__":
    unittest.main()
