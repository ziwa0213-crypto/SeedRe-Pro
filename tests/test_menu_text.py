"""Check wizard and upstream actions in the new toolbox and task pages."""
import re
import unittest
from pathlib import Path
from xml.etree import ElementTree as ET

ROOT=Path(__file__).resolve().parents[1]
GUI=ROOT/'src/gui'
NODES={c.get('name'):c for c in ET.parse(ROOT/'skin/main.xml').iter() if c.get('name')}

class ToolboxTextTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.menu_text=(GUI/'main_form_bootmenu.cpp').read_text(encoding='utf-8')
        cls.tools_text=(GUI/'main_form_tools.cpp').read_text(encoding='utf-8')
        cls.view=(GUI/'wizard_view.cpp').read_text(encoding='utf-8')
        cls.notice=(GUI/'main_form_notice.cpp').read_text(encoding='utf-8')

    def test_toolbox_commands_have_labels_and_explanations(self):
        labels={
            1:'打包诊断日志',2:'修复 Windows 启动',7:'导出硬盘驱动',
            8:'把本程序打包成单文件',9:'把本程序解压到文件夹',12:'查看待执行任务',
            13:'返回上一个系统',14:'查看旧系统文件',15:'整理启动菜单',
            16:'删除本程序',17:'删除旧日志',18:'从 ISO 提取安装文件',
            21:'删除保留的旧系统',24:'设置开机快捷键',25:'关于懒人版',
            27:'管理功能包',28:'清空整个硬盘并重新分区',
            101:'镜像与驱动',102:'开机与修复',103:'旧系统与待办任务',104:'程序与诊断',
            105:'清理与卸载',1040:'检查镜像是否完整'
        }
        for cmd,label in labels.items():
            with self.subTest(cmd=cmd):
                items=re.findall(r'\{'+str(cmd)+r',L"\w+",Tr\(L"([^"]+)"\),([^}]+)\}',self.view)
                self.assertEqual(len(items),1)
                self.assertEqual(items[0][0],label)
                self.assertIn('Tr(L"',items[0][1])
                self.assertNotIn('...',items[0][0])
                if cmd<100:
                    self.assertRegex(self.menu_text, r'cmd\s*==\s*'+str(cmd)+r'\b')
        # Commands 3/23 are mutually exclusive. Inspection uses a dedicated read-only page.
        self.assertIn('v.installed?3:1030',self.view)
        self.assertIn('Tr(L"移除开机恢复入口"):Tr(L"添加开机恢复入口")',self.view)
        self.assertIn('wizard::Task::Boot : wizard::Task::Verify',self.menu_text)
        self.assertIn('!m_bootUi.valid || !m_bootUi.installed',self.menu_text)
        self.assertIn('!m_bootUi.valid || m_bootUi.installed',self.menu_text)
        self.assertIn('RunToolCommand(23)',self.notice)
        self.assertIn('!v.portable}',self.view)
        self.assertIn(',v.portable}',self.view)
        self.assertIn(',v.retained,true}',self.view)
        self.assertIn(',v.canReturn}',self.view)
        self.assertIn('v.bootKnown}',self.view)
        self.assertEqual({i for i in labels if i<100}|{3,4,5,6,10,11,19,20,22,23,26},set(range(1,29)))

    def test_local_edition_has_no_update_entry(self):
        main=(GUI/'main_form.cpp').read_text(encoding='utf-8')
        self.assertNotIn('CheckUpdatesInBackground(',main)
        self.assertNotIn('CheckForUpdatesManual(',self.menu_text)
        self.assertNotIn('检查更新',self.view)
        self.assertNotIn('SEEDRECOVER_VERSION_W',(GUI/'main_win.cpp').read_text(encoding='utf-8'))

    def test_task_specific_choices_and_execution_guards(self):
        for cmd,control in ((4,'VerifyBtn'),(5,'MethodBox'),(6,'EncryptBtn'),
                            (10,'VerifyCheck'),(11,'UsbCheck'),(19,'MethodBox'),
                            (20,'MethodBox'),(22,'Universal'),(23,'BootCheck')):
            with self.subTest(cmd=cmd):
                self.assertEqual(NODES[control].get('visible'),'false')
                self.assertIn('L"'+control+'"',self.notice)
                if cmd in (4,5,6,11,20,23):
                    self.assertIn('RunToolCommand('+str(cmd)+')',self.notice)
        self.assertIn('m_backupCold=method==1 || method==4',self.notice)
        self.assertIn('m_restoreVerifyImage=wizard::checked',self.notice)
        self.assertIn('v.append()',self.notice)
        self.assertIn('v.reboot()',self.notice)
        methods=[c.get('text') for c in NODES['MethodBox'].findall('TextItem')]
        self.assertEqual(methods,['正常备份（系统快照）','离线备份（PE 或未使用的分区）',
            '重启后备份当前系统','向已有备份追加时间点','向已有备份追加时间点（离线）'])
        self.assertIn('开始前完整检查镜像',NODES['VerifyCheck'].get('text'))
        self.assertIn('Windows 10/11',NODES['Universal'].get('text'))
        self.assertIn('USB',NODES['UsbCheck'].get('text'))
        self.assertIn('只添加开机恢复入口',NODES['BootCheck'].get('text'))

    def test_refresh_isolated_from_whole_disk_tool(self):
        self.assertIn('id==L"RefreshBtn" && page==Page::Partition) { RunToolCommand(26)',self.notice)
        self.assertEqual(self.menu_text.count('StartWipeWholeDiskFlow();'), 1)
        wipe = self.menu_text.split('cmd == 28)',1)[1].split('} else if',1)[0]
        self.assertIn('m_flow.group != 5',wipe)
        self.assertIn('m_flow.page != wizard::Page::Group',wipe)
        self.assertIn('StartWipeWholeDiskFlow();',wipe)
        refresh = self.menu_text.split('cmd == 11 || cmd == 26)',1)[1].split('} else if',1)[0]
        self.assertIn('EnumerateDisks(showUsb)',refresh)
        self.assertNotIn('Wipe',refresh)

    def test_restore_data_keeps_confirmation_and_skips_reboot(self):
        restore=(GUI/'main_form_restore.cpp').read_text(encoding='utf-8')
        self.assertIn('if (dataImage) m_restoreSilent = false;', restore)
        self.assertIn('AskInPlaceDataRestoreConfirm(part, logNote)', restore)
        self.assertIn('req.repairBoot = !m_restoreDataImage', restore)
        done=(GUI/'main_form.cpp').read_text(encoding='utf-8')
        data=done.split('else if (m_restoreDataImage) {',1)[1].split('} else if',1)[0]
        self.assertIn('ShowResult();', data)
        self.assertNotIn('RebootNow(',data)
        self.assertIn('v.dataImage?Tr(L"请检查目标分区中的文件，无需重启。")',self.view)

    def test_hotkey_item_shows_cached_key(self):
        self.assertIn('item.action==24 && !v.hotkey.empty()', self.view)
        self.assertIn('v.hotkey=m_hotkeyName;', (GUI/'main_form_ui.cpp').read_text(encoding='utf-8'))

    def test_driver_export_uses_the_single_product_root(self):
        # 单文件版也可直接在产品根目录的 Drivers 中导出；无需另建一个目录或
        # 强迫先解压到第二份程序树。
        start = self.tools_text.find("void CMainForm::ExportDriversFlow()")
        self.assertGreaterEqual(start, 0)
        end = self.tools_text.find("const std::wstring root", start)
        self.assertGreater(end, start)
        branch = self.tools_text[start:end]
        self.assertNotIn("IsPortableRuntime()", branch)
        self.assertIn("DriversRoot()", self.tools_text[start:end + 80])
        # 旧的"导出后重打包成 <用户名>加驱动.exe"路径已经移除。
        self.assertNotIn("ExportDriversPortableFlow", self.tools_text)
        self.assertNotIn("加驱动", self.menu_text)

    def test_plugin_read_only_status_entry_is_wired(self):
        self.assertIn('Tr(L"查看功能包状态…")', self.tools_text)
        self.assertIn("PluginGuiOp::ChooseQuery", self.tools_text)
        self.assertIn("InvokePluginReadOnlyCommand", self.tools_text)

    def test_uwf_instant_restore_menu_is_withdrawn(self):
        # UWF/瞬间还原集成暂时撤出到 archive/uwf-20261224，不进入当前菜单与源码。
        for label in ("瞬间还原功能安装", "瞬间还原功能管理", "瞬间还原功能卸载"):
            self.assertNotIn(label, self.menu_text)
        self.assertNotIn("InstantRestore", self.menu_text)
        self.assertFalse((ROOT / "src/app/instant_restore.cpp").exists())
        self.assertFalse((ROOT / "src/gui/main_form_instant_restore.cpp").exists())
        self.assertFalse((ROOT / "resources/instant-restore").exists())


if __name__ == "__main__":
    unittest.main(verbosity=2)
