"""Keep the whole-disk operation separate from ordinary partition restore."""
from pathlib import Path
from xml.etree import ElementTree as ET
import unittest

ROOT=Path(__file__).resolve().parents[1]
def source(f): return (ROOT/f).read_text('utf8')
class QuickInstallTest(unittest.TestCase):
    def test_explicit_home_action(self):
        nodes={e.get('name'):e for e in ET.parse(ROOT/'skin/main.xml').iter()}
        self.assertIn('QuickTask',nodes.keys(),'Home has no dedicated whole-disk installation action')
        self.assertIsNone(nodes['QuickTask'].get('shortcut'))
        self.assertNotIn('QuickTask',source('src/gui/main_win.cpp'))
        self.assertIn('QuickTask',source('src/gui/main_form_notice.cpp'))
        self.assertIn('QuickTask',source('tests/wizard_preview.cpp'))
    def test_preserve_other_flows(self):
        self.assertIn('if (!VerifyPlanDisk(p, /*requireEmpty=*/true, why))',source('src/disk/partinit.cpp'))
        self.assertNotIn('RunQuickInstall(',source('src/gui/main_form_restore.cpp'))
        self.assertNotIn('RunQuickInstall(',source('tests/wizard_preview.cpp'))
        self.assertNotIn('RunQuickInstall(',source('src/cli/main.cpp'))
    def test_explicit_consent_is_bound_to_the_same_request(self):
        form=source('src/gui/main_form_quick.cpp').split('void CMainForm::QuickStart()')[1]
        ordered=['m_flow.canRun()', 'm_quickReview', 'CConfirmDlg::Ask2','false,warning',
                 'm_quick.unchanged(req)','if(answer!=1 || !same) return;',
                 'req.confirmed=true;', 'q::RunQuickInstall(']
        pos=[form.index(token) for token in ordered]
        self.assertEqual(pos,sorted(pos))
        self.assertNotIn('RebootNow',form)
        self.assertNotIn('IsSilent',form)
        self.assertNotIn('m_selPart',form)
        self.assertIn('m_quick.disk=i-1;',source('src/gui/main_form_quick.cpp'))
        self.assertIn('m_quick.unchanged(m_quickReview)',source('src/gui/main_form_ui.cpp'))
    def test_full_verification_and_readback(self):
        core=source('src/app/quick_install.cpp')
        for key in ['!r.confirmed','!IsWinPE()', 'iso.pin(', 'wim.pin(', 'engine.Verify(',
                    'protectRuntime(', 'writer.check(', 'FindUniqueStagedTarget(',
                    'restore.verifiedInstallTarget=verifiedTarget', 'RestorePath::InPlace',
                    'QuickSourceDisk(', 'PortableSourcePath()', 'ActiveLogPath()']:
            self.assertIn(key,core)
        body=core.split('void RunQuickInstall(')[1]
        order=['!r.confirmed','OpLockGuard lease','verifyInstallImage(','writer.bind(',
               'writer.erase(', 'writer.create(', 'createdSystem(', 'StageRestore(',
               'VerifyEspBcd(', 'notify(100,']
        offsets=[body.index(s) for s in order]
        self.assertEqual(offsets,sorted(offsets))
        device=source('src/disk/quick_disk.cpp')
        self.assertIn('s.bound.h,IOCTL_DISK_DELETE_DRIVE_LAYOUT',device)
        self.assertIn('FSCTL_LOCK_VOLUME',device)
        self.assertIn('s.steps.erase(s.steps.begin())',device)
        self.assertIn('step.script.find("clean")',device)
        self.assertNotIn('noerr',device.lower())
        self.assertNotIn('Shutdown',core)
        self.assertNotIn('RebootNow',core)
    def test_media_cleanup_is_scoped(self):
        media=source('src/app/quick_media.cpp')
        self.assertIn('SameImageIdentity(id,now)',media)
        self.assertIn('SetFileInformationByHandle',media)
        self.assertNotIn('DeleteFileW(',media)
        self.assertNotIn('MOVEFILE_REPLACE_EXISTING',media)
        self.assertIn('FILE_ATTRIBUTE_REPARSE_POINT',media)
        self.assertIn('temp->iso=iso.release()',media)
        self.assertNotIn('plan.overwrite=true',media)

if __name__=='__main__':unittest.main()
