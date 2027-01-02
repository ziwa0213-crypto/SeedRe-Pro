// Standalone preview. Only UI objects and embedded resources are linked.
// Do not call product entry points here, even for "read-only" operations.
#ifndef SEEDRE_PREVIEW
#error The preview requires its own embedded-only language and skin loader.
#endif
#include <windows.h>
#include <shellapi.h>
#include <functional>
#include <string>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <cmath>
#include "common/i18n.h"
#include "common/logger.h"
#include "gui/wizard_view.h"
#include "gui/confirm_dlg.h"
#include "gui/initdisk_dlg.h"
#include "gui/passwd_dlg.h"
#include "gui/ui_foreground.h"
#include "app/ui_text.h"
#include "preview_session.h"

using seedrecover::Tr;
using namespace wizard;
using namespace preview;

namespace seedrecover {
// Provide the UI-only bindings locally. In particular there is no file logger.
// The partition dialog is UI-only. Its two size callbacks work exclusively
// with the fixed virtual SSD, with no disk enumeration or disk backend.
constexpr uint64_t virtualSize=512ull<<30;
PartSizeHint SuggestPartitionSizes(bool, DiskScheme scheme, uint64_t bytes) {
    if (bytes!=virtualSize) return {};
    return {scheme==DiskScheme::Gpt?510ull:511ull,100,true};
}
bool ValidatePartInitPlan(const PartInitPlan& plan,uint64_t bytes,std::wstring& error) {
    if (plan.diskIndex!=2 || bytes!=virtualSize || plan.diskSerial!=L"DEMO-002" ||
        plan.systemGb>SuggestPartitionSizes(false,plan.scheme,bytes).usableGb) {
        error=Tr(L"磁盘容量不足以容纳系统盘与数据盘，请调小系统盘容量");
        return false;
    }
    if (plan.systemGb<20) { error=Tr(L"系统盘容量太小（至少 20GB）"); return false; }
    return true;
}
void LogInfo(const std::string&) {}
void LogWarn(const std::string&) {}
bool RestoreForeground(HWND owner) { return ::SetForegroundWindow(owner)!=FALSE; }
std::wstring PickDangerHighlight(const std::wstring&) { return {}; }
}
namespace {
std::string resource(int id) {
    HRSRC r=FindResourceW(nullptr,MAKEINTRESOURCEW(id),RT_RCDATA);
    const auto block=r?LoadResource(nullptr,r):nullptr;
    const auto data=block?static_cast<const char*>(LockResource(block)):nullptr;
    return data?std::string(data,SizeofResource(nullptr,r)):std::string();
}
#ifdef WIZARD_CAPTURE
bool automated=false;
#else
constexpr bool automated=false;
#endif

class Demo : public WindowImplBase {
    State f;
    View v;
    Session session;
    bool rendering=false;
    std::wstring raw, savedPath, savedNote, operation, resultText;
    bool dataSample=false, keepOld=false;
    Tool pendingTool=Tool::Logs;
    int option=0;
    ConfirmOptions removal;
    static constexpr UINT_PTR timerId=0x5EED;
    CControlUI* get(const wchar_t* id) { return m_PaintManager.FindControl(id); }
    void message(const std::wstring& txt) {
        if (!automated) MessageBoxW(m_hWnd,txt.c_str(),Tr(L"安全演示"),MB_OK|MB_ICONINFORMATION);
    }
    bool confirm(const std::wstring& text, const wchar_t* button, ConfirmOptions* opt=nullptr) {
        return automated || CConfirmDlg::Ask2(m_hWnd,Tr(L"安全演示"),text,
            Tr(L"取消"),button,false,L"",opt)==1;
    }
    bool password() {
        if (automated) return true;
        std::wstring dummy=L"1234";
        if (!CPasswordDlg::Ask(m_hWnd,Tr(L"安全演示"),
            Tr(L"请用示例密码 1234 体验此步骤。无需输入真实密码。"),dummy)) return false;
        if (dummy!=L"1234") { message(Tr(L"示例密码是 1234。")); return false; }
        return true;
    }
    int choose(const std::vector<std::wstring>& labels) {
        if (automated) return 1;
        HMENU menu=::CreatePopupMenu();
        if (!menu) return 0;
        UINT index=0;
        for (const auto& text:labels) ::AppendMenuW(menu,MF_STRING,++index,text.c_str());
        POINT at{};
        ::GetCursorPos(&at);
        const int id=::TrackPopupMenu(menu,TPM_RETURNCMD|TPM_NONOTIFY|TPM_RIGHTBUTTON,
                                     at.x,at.y,0,m_hWnd,nullptr);
        ::DestroyMenu(menu);
        return id;
    }
    void sample(int id) {
        if (!id) return;
        const bool backup=f.task==Task::Backup;
        const bool saved=!backup && id==4 && session.backup;
        if (!backup && (id==3 || (saved && session.protectedBackup)) && !password()) return;
        rendering=true;
        dataSample=!backup && f.task!=Task::Install && (id==2 || (saved && session.dataBackup));
        if (backup) {
            const int fmt=selection(m_PaintManager,L"FormatBox");
            raw=id==1?L"D:\\Backups\\":id==2?L"E:\\Backups\\":L"C:\\Backups\\";
            raw+=selection(m_PaintManager,L"PartitionBox")==0?L"Windows11":L"Data";
            raw+=fmt==0?L".esd":L".wim";
            raw=outputPath(raw,v.encrypted,fmt);
        } else {
            const bool setup=f.task==Task::Install || id==5;
            raw=saved?savedPath:dataSample?L"E:\\Backups\\Data.wim":
                id==3?L"D:\\Backups\\Windows11.zje":setup?
                (id==2?L"D:\\Windows 10\\sources\\install.esd":L"D:\\Windows 11\\sources\\install.wim"):
                L"D:\\Backups\\Windows11.wim";
            auto* combo=static_cast<CComboUI*>(get(L"ImageIndexBox"));
            combo->RemoveAll();
            std::vector<std::wstring> titles;
            if (saved) titles={L"1"+std::wstring(Tr(L"  ·  "))+savedNote};
            else if (dataSample) titles={Tr(L"1 · Data · 数据分区备份")};
            else if (setup && id==2) titles={Tr(L"1 · Windows 10 专业版"),Tr(L"2 · Windows 10 家庭版")};
            else if (setup) titles={Tr(L"1 · Windows 11 专业版"),Tr(L"2 · Windows 11 家庭版")};
            else titles={Tr(L"1 · Windows 11 专业版 · 初始备份"),Tr(L"2 · Windows 11 专业版 · 更新后")};
            for (const auto& title:titles) {
                auto* e=new CTextItemUI;
                e->SetFixedHeight(main_skin::Y(38));
                e->SetText(title.c_str());
                combo->Add(e);
            }
            select(m_PaintManager,L"ImageIndexBox",0);
            if (dataSample) {
                select(m_PaintManager,L"PartitionBox",1);
                for (auto other:{L"Silent",L"Universal",L"BootCheck"}) check(m_PaintManager,other,false);
            }
        }
        f.checked=false;
        get(L"ImagePath")->SetText(raw.c_str());
        rendering=false;
    }
    void browse() {
        if (f.task==Task::Backup) {
            int id=choose({L"D:\\Backups",L"E:\\Backups",L"C:\\Backups"});
            if (automated && selection(m_PaintManager,L"PartitionBox")==1) id=2;
            sample(id);
        } else if (f.task==Task::Boot) {
            std::vector<std::wstring> names={L"Windows11.wim",L"Windows11.zje"};
            if (session.backup && !session.dataBackup) names.push_back(savedPath+Tr(L"  ·  ")+savedNote);
            const int id=choose(names);
            sample(id==2?3:id==3?4:id);
        } else if (f.task==Task::Install) {
            sample(choose({L"Windows 11 - install.wim",L"Windows 10 - install.esd"}));
        } else {
            std::vector<std::wstring> names={L"Windows11.wim",L"Data.wim",L"Windows11.zje"};
            if (session.backup) names.push_back(savedPath+Tr(L"  ·  ")+savedNote);
            sample(choose(names));
        }
    }
    void open(Task t) {
        f.open(t);
        rendering=true;
        raw.clear();
        operation.clear();
        resultText.clear();
        dataSample=keepOld=false;
        v.encrypted=v.usb=false;
        parts();
        get(L"NoteInput")->SetText(Tr(L"Windows 11 专业版 · 初始备份"));
        get(L"ImagePath")->SetText(L"");
        for (auto id : {L"BootCheck",L"Silent",L"Universal",L"EspChk",L"VerifyCheck",L"UsbCheck"})
            check(m_PaintManager,id,false);
        for (auto id : {L"MethodBox",L"CpuCapBox"}) select(m_PaintManager,id,0);
        select(m_PaintManager,L"FormatBox",2);
        if (t==Task::Quick) {
            v.quickPrepared=false;
            choices(m_PaintManager,L"QuickDiskBox",{Tr(L"请选择要格式化的盘符"),
                Tr(L"C:  Windows  ·  256 GB  ·  NVMe SSD"),L"D:  Data  -  675 GB  -  NVMe SSD"},0);
            rendering=false;
            start(Job::Scan,L"E:\\sources\\install.wim");
            return;
        }
        rendering=false;
        redraw();
    }
    void parts() {
        auto* c=static_cast<CPartitionComboUI*>(get(L"PartitionBox"));
        c->RemoveAll();
        for(int i=0;i<(v.usb?3:2);++i) {
            auto* e=new CPartItemUI;
            e->SetFixedHeight(main_skin::Y(75));
            e->SetPart(i==0?L"C":i==1?L"D":L"E",L"GPT",L"NTFS",i==0,i==2?Tr(L"USB  ·  Flash drive"):L"NVMe SSD 1 TB",
                       i==0?L"Windows":i==1?L"Data":L"USB",i==0?Tr(L"磁盘 0 · 分区 1"):i==1?Tr(L"磁盘 0 · 分区 2"):Tr(L"磁盘 1 · 分区 1"),
                       i==0?Tr(L"总容量 256 GB"):i==1?Tr(L"总容量 675 GB"):Tr(L"总容量 64 GB"),
                       i==0?Tr(L"可用 148 GB"):i==1?Tr(L"可用 220 GB"):Tr(L"可用 29 GB"),i==0?42:i==1?67:55);
            c->Add(e);
        }
        select(m_PaintManager,L"PartitionBox",0);
    }
    void redraw() {
        if(rendering) return;
        rendering=true;
        v.installed=session.boot;
        v.canReturn=v.retained=session.old;
        v.portable=session.portable;
        bool bak=f.task==Task::Backup;
        int i=selection(m_PaintManager,L"PartitionBox");
        f.partition=i>=0;
        v.part=i==0?Tr(L"C:  Windows   ·   磁盘 0 / 分区 1   ·   256 GB"):
               i==1?Tr(L"D:  Data   ·   磁盘 0 / 分区 2   ·   675 GB"):Tr(L"E:  USB   ·   磁盘 1 / 分区 1   ·   64 GB");
        v.partDetail=i==2?Tr(L"USB  ·  Flash drive  ·  GPT  ·  NTFS"):Tr(L"NVMe SSD 1 TB   ·   GPT   ·   NTFS");
        v.usbSelected=(i==2);
        v.silent=checked(m_PaintManager,L"Silent");
        v.esp=checked(m_PaintManager,L"EspChk");
        v.universal=checked(m_PaintManager,L"Universal");
        v.verify=checked(m_PaintManager,L"VerifyCheck");
        v.bootOnly=f.inTask() && (f.task==Task::Boot || (checked(m_PaintManager,L"BootCheck") && !bak));
        v.completed=f.page==Page::Result;
        v.format=selection(m_PaintManager,L"FormatBox");
        v.method=selection(m_PaintManager,L"MethodBox");
        const int cap=selection(m_PaintManager,L"CpuCapBox");
        v.cap=cap>0?100-cap*25:0;
        v.path=bak?outputPath(raw,v.encrypted,v.format):raw;
        v.note=get(L"NoteInput")->GetText().GetData();
        v.saveProblem=bak?checkSavePath(raw,i==0?L"C:/":i==1?L"D:/":L"E:/",v.encrypted):SaveProblem::None;
        f.file=!raw.empty() && v.saveProblem==SaveProblem::None;
        if (!bak && f.file) {
            auto* c=static_cast<CComboUI*>(get(L"ImageIndexBox"));
            if (c->GetCurSel()>=0) v.image=c->GetItemAt(c->GetCurSel())->GetText().GetData();
        }
        v.dataImage=dataSample;
        if (dataSample) v.silent=v.universal=v.bootOnly=false;
        if (v.note.empty()) v.note=L"Backup";
        if (quick()) {
            const int disk=selection(m_PaintManager,L"QuickDiskBox");
            v.quickFound=v.quickHasDisks=v.quickPrepared;
            v.path=L"E:\\sources\\install.wim";
            v.image=Tr(L"1 · Windows 11 专业版");
            f.partition=disk==1 || disk==2;
            f.file=v.quickPrepared;
            v.bootOnly=v.silent=false;
            v.part=disk==1?Tr(L"C:  Windows  ·  256 GB  ·  NVMe SSD"):
                   disk==2?L"D:  Data  -  675 GB  -  NVMe SSD":L"";
            v.partDetail=std::wstring(Tr(L"所在硬盘序列号 "))+L"QK0123  -  "+std::to_wstring(disk)+Tr(L" 号分区");
            v.quickVolumes=std::wstring(Tr(L"只格式化 "))+(disk==1?L"C":L"D")+Tr(L":，同一硬盘的其他分区保留。");
            v.quickLayout=std::wstring(Tr(L"NTFS  ·  "))+(disk==1?L"256 GB":L"675 GB");
            v.quickSummary=v.partDetail;
        }
        wizard::render(m_PaintManager,f,v);
        // Re-enable the boot option after a data image has been replaced.
        if (!dataSample && f.page==Page::Advanced) get(L"BootCheck")->SetEnabled(true);
        get(L"Environment")->SetText(Tr(L"预览版"));
        std::wstring status=hint(f,v);
        if (!f.busy && f.page==Page::File && !quick()) {
            static_cast<CSkinEditUI*>(get(L"ImagePath"))->SetPlaceholder(Tr(L"点击右侧按钮选择示例文件"));
            if (v.saveProblem==SaveProblem::SameVolume)
                status=Tr(L"不能把备份放在来源分区，请换一个分区。");
            else if (raw.empty()) status=Tr(L"演示模式下，点击右侧蓝色按钮填入示例文件。");
            else if (dataSample) status=Tr(L"数据镜像只能就地恢复，不修复引导，不重启。");
        }
        if (dataSample && f.page==Page::Advanced && !f.busy) {
            for (auto id:{L"BootCheck",L"Universal",L"Silent"}) get(id)->SetEnabled(false);
            get(L"AdvancedHint")->SetText(Tr(L"数据镜像只能就地恢复，不修复引导，不重启。"));
        }
        if (f.page==Page::Review && !f.busy) {
            status=v.bootOnly && v.installed?Tr(L"开机恢复入口已存在或仍在检查，请返回工具箱查看。"):
                Tr(L"勾选确认后可体验模拟进度。不会修改电脑。");
            if (dataSample) get(L"PageHint")->SetText(Tr(L"数据镜像只能就地恢复，不修复引导，不重启。"));
        }
        if (f.page==Page::Result && !f.busy) {
            status=v.status;
            if (!resultText.empty()) get(L"ResultHint")->SetText(resultText.c_str());
        }
        if (f.busy) {
            get(L"RunningHint")->SetText(Tr(L"仅模拟进度。点击“取消演示”可返回上一步。"));
            get(L"RunningPath")->SetText(operation.c_str());
            get(L"Progress")->SetVisible(true);
            get(L"PercentText")->SetVisible(true);
            get(L"BackBtn")->SetVisible(true);
            get(L"BackBtn")->SetText(Tr(L"取消演示"));
        }
        get(L"StatusText")->SetText(status.c_str());
        m_PaintManager.Invalidate();
        rendering=false;
    }
    bool quick() const { return f.task==Task::Quick && f.inTask(); }
    bool confirmTask() {
        keepOld=false;
        operation=v.details(f.task);
        if (v.bootOnly) return !v.installed && confirm(operation,Tr(L"设置开机恢复"));
        if (quick()) return confirm(operation,Tr(L"确认装机方案"));
        const bool system=selection(m_PaintManager,L"PartitionBox")==0;
        if (f.task==Task::Backup) {
            if (v.reboot() && !system) {
                message(Tr(L"只支持当前系统分区，不支持密码保护和 ESP。"));
                return false;
            }
            if (!system && !confirm(Tr(
                L"所选源分区未检测到完整的 Windows 系统文件"
                L"（可能是空分区或纯数据分区）。\n\n"
                L"仍要把它作为分区镜像备份吗？\n"
                L"空分区/数据分区镜像不含 Windows 系统，不能作为系统盘启动；"
                L"还原时只能就地还原到未被占用的目标分区（例如在 PE 中）。"),
                Tr(L"仍然备份"))) return false;
            if (session.backup && v.path==savedPath && !v.append() &&
                !confirm(Tr(L"这个位置已有备份，是否替换原文件？\n\n")+v.path,Tr(L"替换文件"))) return false;
            return confirm(operation,v.append()?Tr(L"确认追加"):v.reboot()?Tr(L"确认重启备份"):Tr(L"开始备份"));
        }
        if (dataSample && system) {
            message(Tr(L"数据分区镜像需要就地还原，目标分区当前不可用"));
            return false;
        }
        if (automated || (!dataSample && v.silent)) return true;
        ConfirmOptions opt;
        const bool hasOld=system && session.old;
        opt.showRename=opt.rename=!dataSample;
        opt.renameLabel=Tr(L"恢复后修改电脑名称为 ")+std::wstring(L"PREVIEW-PC");
        opt.showPreserveOld=!dataSample && system;
        opt.showFormatBlock=opt.formatBlockEnabled=opt.showPreserveOld && !hasOld && !v.universal;
        opt.formatBlock=!hasOld;
        opt.preserveOld=hasOld;
        opt.preserveOldEnabled=!hasOld;
        opt.formatBlockLabel=Tr(L"先格式化目标分区（仅对“清洁恢复系统”有效）");
        opt.preserveOldLabel=hasOld?Tr(L"保留本次操作前的系统（只保留一个旧系统）"):
            Tr(L"保留旧系统供返回（仅对“系统留旧装新”有效）");
        const auto* left=dataSample?Tr(L"保留现有文件"):system?Tr(L"系统留旧装新"):Tr(L"直接恢复系统");
        const auto* right=dataSample?Tr(L"格式化并还原"):Tr(L"清洁恢复系统");
        if (dataSample) {
            operation+=L"\n"+std::wstring(Tr(L"数据镜像只能就地恢复，不修复引导，不重启。"));
            operation+=L"\n"+std::wstring(Tr(L"保留现有文件：镜像中的文件覆盖同名文件，其他文件保留。"));
            operation+=L"\n"+std::wstring(Tr(L"格式化并还原：先格式化目标分区（NTFS），再写入镜像文件；不保留现有文件。"));
        } else if (system) {
            operation+=L"\n"+std::wstring(Tr(L"推荐“系统留旧装新”：先解压，再重启交换。"));
            operation+=L"\n"+std::wstring(Tr(L"“清洁恢复系统”：重启后清空目标再解压；不可回退。"));
            if (hasOld) operation+=L"\n"+std::wstring(Tr(
                L"目标分区已有以前保留的旧系统（~OLD）：\n"
                L"继续还原将删除它，只保留本次操作前的系统作为唯一旧系统；\n"
                L"“清洁恢复系统”会清空目标分区（含 ~OLD），且不保留本次操作前的系统。"));
        } else {
            operation+=L"\n"+std::wstring(Tr(L"直接恢复系统：不格式化、不删除现有文件，"));
            operation+=Tr(L"镜像中的文件会覆盖同名文件。");
        }
        int reply=CConfirmDlg::Ask3(m_hWnd,Tr(L"安全演示"),operation,Tr(L"取消"),left,right,0,
                                   false,0,false,v.universal && system,&opt);
        if (!reply) return false;
        if (hasOld) {
            const auto* warning=reply==2?
                Tr(L"目标分区已有以前保留的旧系统（~OLD）。\n\n"
                   L"“清洁恢复系统”会删除它，并且不会保留本次操作前的系统。\n"
                   L"如需保留本次操作前的系统，请取消后改选“系统留旧装新”。\n\n"
                   L"是否继续？"):
                Tr(L"目标分区已有以前保留的旧系统（~OLD）。\n\n"
                   L"继续还原会删除它；本次操作前的系统将成为唯一的旧系统，"
                   L"还原失败时可返回。\n\n是否继续？");
            if (!confirm(warning,Tr(L"同意删除并继续"))) return false;
        } else if (!system && !dataSample && reply==1 &&
                   !confirm(Tr(L"目标分区没有旧系统。\n"
                               L"“直接恢复系统”不会格式化或删除现有文件；\n"
                               L"镜像中的文件会覆盖同名文件，其他文件保留。\n"
                               L"仍要继续吗？"),Tr(L"继续"))) return false;
        operation=reply==1?left:right;
        if (opt.rename) operation+=L"  -  PREVIEW-PC";
        keepOld=system && reply==1 && opt.preserveOld;
        return true;
    }
    void tool(const Item& item) {
        pendingTool=static_cast<Tool>(item.action);
        std::wstring body=std::wstring(item.title)+L"\n"+item.note;
        const wchar_t* button=Tr(L"继续演示");
        option=0;
        removal=ConfirmOptions{};
        switch (pendingTool) {
        case Tool::About:
            message(body+L"\n\n"+Tr(L"预览版不联网，也不会打开外部程序。")); return;
        case Tool::Plugins: {
            option=choose({Tr(L"安装或升级功能包…"),Tr(L"启用或停用功能包…"),
                Tr(L"卸载功能包…"),Tr(L"验证已安装功能包…"),
                Tr(L"恢复未完成的功能包升级"),Tr(L"查看功能包状态…")});
            if (!option) return;
            Plugin op=static_cast<Plugin>(option);
            if (session.package==Package::Missing && op!=Plugin::Install && op!=Plugin::Repair) {
                message(Tr(L"当前没有已安装的功能包。")); return;
            }
            body=L"Example Tools  -  ";
            body+=session.package==Package::Missing?Tr(L"未安装"):
                  session.package==Package::Enabled?Tr(L"已启用"):Tr(L"已停用");
            if (op==Plugin::Status) { message(body); return; }
            if (op==Plugin::Install) body+=L"\nD:\\Packages\\Example Tools";
            if (op==Plugin::Toggle) button=session.package==Package::Enabled?Tr(L"停用"):Tr(L"启用");
            else if (op==Plugin::Remove) button=Tr(L"卸载功能包");
            else if (op==Plugin::Verify) button=Tr(L"验证");
            else if (op==Plugin::Repair) button=Tr(L"恢复未完成的功能包升级");
            else button=Tr(L"安装");
            break;
        }
        case Tool::Layout: {
            const auto* disk=Tr(L"示例磁盘 2 · SSD · 512 GB · F: G:");
            if (!confirm(std::wstring(disk)+L"\nDEMO-002\n\n"+item.note,Tr(L"继续"))) return;
            if (!confirm(std::wstring(disk)+L"\nDEMO-002\n\n"+
                         Tr(L"最后确认：仅模拟删除示例硬盘上的所有分区。"),Tr(L"确认清空磁盘"))) return;
            start(Job::Clear,disk);
            return;
        }
        case Tool::Key:
            if (!session.boot) { message(Tr(L"请先添加开机恢复入口。")); return; }
            option=choose({L"F8",L"F9",L"F11",L"F12"});
            if (!option) return;
            body+=L"\nUEFI  -  "+keyName(option);
            break;
        case Tool::Repair:
            option=choose({L"C:\\Windows  -  Windows 11",L"D:\\Windows  -  Windows 10"});
            if (!option) return;
            body+=option==1?L"\nC:\\Windows  -  UEFI":L"\nD:\\Windows  -  UEFI";
            break;
        case Tool::Pending:
            if (!session.pending) { message(Tr(L"没有待执行任务。")); return; }
            body+=L"\nC:  →  D:\\Backups\\Windows11.wim";
            button=Tr(L"取消待执行任务"); break;
        case Tool::Export: body+=L"\nC:\\Windows  →  D:\\Drivers"; break;
        case Tool::Logs: body+=L"\nDesktop\\SeedRe-Diagnostics.zip"; break;
        case Tool::Pack: body+=L"\nD:\\SeedRe.exe"; break;
        case Tool::Unpack: body+=L"\nD:\\SeedRe\\"; break;
        case Tool::RemoveBoot: body+=L"\nUEFI  -  SeedRe"; break;
        case Tool::Tidy: body+=L"\nUEFI  -  SeedRe (old)"; break;
        case Tool::ClearLogs: body+=L"\nlogs\\previous.log"; break;
        case Tool::RemoveApp:
            removal.showDeleteBootMenu=removal.showDeleteOldSystem=true;
            removal.deleteBootMenuEnabled=session.boot;
            removal.deleteOldSystemEnabled=session.old;
            body+=L"\nD:\\SeedRe\\";
            break;
        case Tool::OldFiles:
            if (!session.old) { message(Tr(L"没有可直接返回的旧系统")); return; }
            message(L"C:\\~OLD\\Users\\Demo\\Desktop\nC:\\~OLD\\Users\\Demo\\Documents");
            return;
        case Tool::ClearOld: case Tool::Return: body+=L"\nC:\\~OLD\\Windows"; break;
        default: return;
        }
        if (!confirm(body,button,pendingTool==Tool::RemoveApp?&removal:nullptr)) return;
        start(Job::Tool,item.title);
    }
    static std::wstring keyName(int key) {
        return key==1?L"F8":key==2?L"F9":key==3?L"F11":L"F12";
    }
    void progress() {
        static_cast<CRoundProgressUI*>(get(L"Progress"))->SetValue(session.percent);
        get(L"PercentText")->SetText((std::to_wstring(session.percent)+L"%").c_str());
        const wchar_t* phase=Tr(L"正在演示进度，不会更改任何文件");
        if (session.job==Job::Scan) phase=Tr(L"正在自动查找 PE 中的 install.wim/install.esd");
        else if (session.job==Job::Verify) phase=Tr(L"模拟检查镜像完整性");
        else if (session.job==Job::Extract) phase=Tr(L"模拟提取安装文件");
        else if (session.job==Job::Clear) phase=Tr(L"模拟清空示例硬盘");
        else if (session.job!=Job::Tool && session.job!=Job::Idle) {
            if (session.percent<20) phase=Tr(L"模拟检查镜像和分区");
            else if (session.percent<85) phase=session.job==Job::Backup?Tr(L"模拟保存备份"):
                session.job==Job::Boot?Tr(L"模拟添加开机恢复入口"):Tr(L"模拟写入所选分区");
            else phase=Tr(L"模拟核对结果");
        }
        get(L"RunningTitle")->SetText(phase);
    }
    void start(Job job,const std::wstring& label) {
        if (!session.start(job)) return;
        f.checked=false;
        f.busy=true;
        operation=label;
        v.status=Tr(L"正在演示进度，不会更改任何文件");
        redraw();
        progress();
        if (!automated && !::SetTimer(m_hWnd,timerId,65,nullptr)) {
            cancel();
            message(Tr(L"无法启动模拟进度，请重试。"));
        }
    }
    void cancel() {
        ::KillTimer(m_hWnd,timerId);
        session.cancel();
        f.busy=f.checked=false;
        redraw();
        get(L"StatusText")->SetText(Tr(L"已取消演示，未修改任何文件。"));
    }
    void finish(Job job) {
        ::KillTimer(m_hWnd,timerId);
        f.busy=false;
        v.status=Tr(L"演示结束。没有执行备份、重装或重启。");
        if (job==Job::Clear) {
            redraw();
            seedrecover::InitDiskRequest req;
            req.disk.index=2;
            req.disk.sizeBytes=seedrecover::virtualSize;
            req.disk.model=Tr(L"预览版 · 虚拟 SSD");
            req.disk.serial=L"DEMO-002";
            req.uefiSession=true;
            req.minSystemGb=60;
            auto layout=seedrecover::ShowInitDiskDialog(m_hWnd,req);
            if (!layout.ok) return;
            const auto& plan=layout.plan;
            std::wstring summary=req.disk.model+L"  /  DEMO-002\n";
            summary+=plan.scheme==seedrecover::DiskScheme::Gpt?L"GPT":L"MBR";
            summary+=std::wstring(Tr(L"  ·  "))+Tr(L"系统盘 ")+std::to_wstring(plan.systemGb)+L" GB\n";
            summary+=plan.createData?Tr(L"剩余空间将创建数据分区。"):Tr(L"不再单独创建数据分区。");
            if (confirm(summary,Tr(L"模拟重新分区"))) start(Job::Tool,summary);
            return;
        }
        if (job==Job::Tool) {
            session.tool(pendingTool);
            if (pendingTool==Tool::Plugins) session.plugin(static_cast<Plugin>(option));
            if (pendingTool==Tool::Key) v.hotkey=keyName(option);
            if (pendingTool==Tool::RemoveApp) {
                if (removal.deleteBootMenu) session.boot=false;
                if (removal.deleteOldSystem) session.old=false;
            }
            if (!session.boot) v.hotkey.clear();
            redraw();
            message(operation+L"\n\n"+Tr(L"演示完成。没有更改文件或系统设置。"));
            return;
        }
        if (job==Job::Verify) {
            redraw();
            message(v.path+L"\n\n"+Tr(L"示例镜像检查通过。未读取真实文件。"));
            return;
        }
        if (job==Job::Extract) { sample(5); redraw(); return; }
        if (job==Job::Scan) {
            v.quickPrepared=true;
            f.file=true;
            f.next();
            redraw();
            return;
        }
        if (job==Job::Backup) {
            if (v.reboot()) session.pending=true;
            savedPath=v.path;
            savedNote=v.note;
            session.backup=true;
            session.dataBackup=selection(m_PaintManager,L"PartitionBox")!=0;
            session.protectedBackup=v.encrypted;
            resultText=Tr(L"已保存示例记录，可回到首页选择“恢复系统备份”查看。");
        } else if (job==Job::Boot) {
            session.boot=true;
            resultText=Tr(L"可到工具箱查看模拟入口，关闭预览后自动清除。");
        } else if (job==Job::Data) {
            resultText=Tr(L"数据镜像只能就地恢复，不修复引导，不重启。");
        } else {
            if (selection(m_PaintManager,L"PartitionBox")==0 && !quick()) session.old=keepOld;
            resultText=Tr(L"演示完成。没有更改文件或系统设置。");
        }
        f.visit(Page::Result);
        redraw();
    }
    void extract() {
        if (confirm(L"E:\\ISO\\Windows 11.iso\n→ D:\\Windows 11\\sources\\install.wim",
                    Tr(L"从 ISO 提取镜像"))) {
            if (f.page==Page::Group) open(Task::Install);
            start(Job::Extract,L"E:\\ISO\\Windows 11.iso");
        }
    }
    void click(const CDuiString& id) {
        if (id==L"MinBtn") { SendMessage(WM_SYSCOMMAND,SC_MINIMIZE,0); return; }
        if (id==L"CloseBtn") { Close(); return; }
        if (f.busy) {
            if (id==L"BackBtn") cancel();
            return;
        }
        if (id==L"QuickTask" || (quick() && id==L"QuickRescan")) { open(Task::Quick); return; }
        if (quick() && (id==L"QuickRefresh" || (id==L"NextBtn" && f.page==Page::File))) {
            select(m_PaintManager,L"QuickDiskBox",0);
            f.checked=false;
            if (id==L"QuickRefresh") { redraw(); return; }
        }
        if (id==L"InstallTask") { open(Task::Install); return; }
        if (id==L"RestoreTask") { open(Task::Restore); return; }
        if (id==L"BackupTask") { open(Task::Backup); return; }
        if (id==L"HomeBtn" || id==L"FinishBtn") f.visit(Page::Home);
        else if (id==L"MoreBtn") f.visit(Page::Tools);
        else if (id==L"HelpBtn") f.visit(Page::Help);
        else if (id==L"NextBtn") f.next();
        else if (id==L"AdvancedBtn") f.advanced();
        else if (id==L"DoneBtn" || id==L"BackBtn") {
            if (id==L"DoneBtn" && (v.append() || v.reboot()) && (v.encrypted || v.esp)) {
                message(Tr(L"这种备份方式不支持密码保护和 ESP，请先关闭这两项。"));
                return;
            }
            f.back();
        } else if (id==L"DetailsBtn") message(v.details(f.task));
        else if (id==L"BrowseBtn" || id==L"SearchBtn") browse();
        else if (id==L"IsoBtn") { extract(); return; }
        else if (id==L"EncryptBtn") {
            if (!v.encrypted && !password()) return;
            v.encrypted=!v.encrypted;
            raw=outputPath(raw,v.encrypted,v.format);
            get(L"ImagePath")->SetText(raw.c_str());
        } else if (id==L"RefreshBtn") {
            rendering=true;
            parts();
            rendering=false;
            f.checked=false;
        } else if (id==L"MainAction" && f.canRun()) {
            if (!confirmTask()) { f.checked=false; redraw(); return; }
            Job job=quick()?Job::Quick:v.bootOnly?Job::Boot:f.task==Task::Backup?Job::Backup:
                    dataSample?Job::Data:f.task==Task::Install?Job::Install:Job::Restore;
            start(job,v.path);
            return;
        } else if (wcsncmp(id.GetData(),L"Row",3)==0) {
            const Item item=row(f,v,_wtoi(id.GetData()+3)-1);
            if (!item.enabled) return;
            if (f.page==Page::Tools && item.action>=101 && item.action<=105) {
                f.group=item.action-100;
                f.visit(Page::Group);
            } else if (item.action==1040 || item.action==1030)
                open(item.action==1040?Task::Verify:Task::Boot);
            else if (item.action==18) { extract(); return; }
            else if (f.page==Page::Group) { tool(item); return; }
        } else if ((id==L"VerifyBtn" || id==L"CheckOnlyBtn") && f.file) {
            if (confirm(Tr(L"将对整个镜像做完整性校验（逐字节扫描）。\n"
                           L"几十 GB 的镜像可能需要十几分钟。\n"
                           L"确定现在校验吗？"),Tr(L"开始校验")))
                start(Job::Verify,v.path);
            return;
        } else if (id==L"SiteLink") message(Tr(L"预览版不联网，也不会打开外部程序。"));
        redraw();
    }
public:
    CDuiString GetSkinFolder() override { return _T("skin\\"); }
    CDuiString GetSkinFile() override {
        const auto s=main_skin::Scale();
        return CDuiString(main_skin::ScaleSkinXml(seedrecover::LoadSkinXml(L"main.xml"),s.x,s.y,s.font).c_str());
    }
    LPCTSTR GetWindowClassName() const override { return L"SeedReWizardPreview"; }
    CControlUI* CreateControl(LPCTSTR cls) override { return CreateSkinControl(cls); }
    void InitWindow() override {
        v.demo=true;
        v.bootKnown=true;
        rendering=true;
        wizard::init(m_PaintManager);
        parts();
        static_cast<CEditUI*>(get(L"ImagePath"))->SetReadOnly(true);
        rendering=false;
        redraw();
    }
    LRESULT ResponseDefaultKeyEvent(WPARAM key) override {
        if (key==VK_ESCAPE && f.busy) { cancel(); return TRUE; }
        return WindowImplBase::ResponseDefaultKeyEvent(key);
    }
    LRESULT HandleMessage(UINT msg,WPARAM w,LPARAM l) override {
        if (msg==WM_DESTROY) {
            ::KillTimer(m_hWnd,timerId);
            ::PostQuitMessage(0);
        }
        if (msg==WM_KEYDOWN && w==VK_RETURN && m_PaintManager.GetFocus()==get(L"MainAction")) return 0;
        if (msg==WM_NCHITTEST) {
            POINT pt={short(LOWORD(l)),short(HIWORD(l))};
            ::ScreenToClient(m_hWnd,&pt);
            return pt.y<main_skin::CaptionHeight() && pt.x<main_skin::W()-main_skin::X(110)?HTCAPTION:HTCLIENT;
        }
        if (msg==WM_TIMER && w==timerId) {
            if (!f.busy || session.job==Job::Idle) return 0;
            const Job job=session.job;
            if (session.tick()) finish(job);
            else progress();
            return 0;
        }
        if (msg==WM_DROPFILES) { ::DragFinish(reinterpret_cast<HDROP>(w)); return 0; }
        return WindowImplBase::HandleMessage(msg,w,l);
    }
    void Notify(TNotifyUI& msg) override {
        if (!msg.pSender || rendering || !msg.pSender->IsVisible() || !msg.pSender->IsEnabled()) return;
        auto id=msg.pSender->GetName();
        if (msg.sType==DUI_MSGTYPE_CLICK) click(id);
        else if (msg.sType==DUI_MSGTYPE_SELECTCHANGED && !f.busy) {
            f.checked=id==L"Acknowledge" && checked(m_PaintManager,L"Acknowledge");
            if (id==L"UsbCheck") {
                rendering=true;
                v.usb=checked(m_PaintManager,L"UsbCheck");
                parts();
                rendering=false;
            }
            if (id==L"BootCheck" && checked(m_PaintManager,L"BootCheck"))
                for(auto other:{L"Silent",L"Universal",L"VerifyCheck"}) check(m_PaintManager,other,false);
            redraw();
        } else if (msg.sType==DUI_MSGTYPE_ITEMSELECT) {
            if (f.busy && id!=L"CpuCapBox") return;
            f.checked=false;
            if (id==L"MethodBox" && selection(m_PaintManager,L"MethodBox")==2)
                check(m_PaintManager,L"Silent",false);
            if (id==L"FormatBox" && raw.size()>=4) {
                raw=raw.substr(0,raw.size()-4)+(v.encrypted?L".zje":selection(m_PaintManager,L"FormatBox")==0?L".esd":L".wim");
                get(L"ImagePath")->SetText(raw.c_str());
            }
            if (id==L"PartitionBox" && f.task==Task::Backup)
                get(L"NoteInput")->SetText(selection(m_PaintManager,L"PartitionBox")==0?
                    Tr(L"Windows 11 专业版 · 初始备份"):Tr(L"数据分区备份"));
            redraw();
        }
    }
#ifdef WIZARD_CAPTURE
    void dump(const wchar_t* file) {
        int w=main_skin::W(),h=main_skin::H();
        RECT r{0,0,w,h};
        HDC dc=CreateCompatibleDC(nullptr);
        BITMAPINFO info={};
        auto& b=info.bmiHeader;
        b.biSize=sizeof(b); b.biWidth=w; b.biHeight=-h; b.biPlanes=1; b.biBitCount=32;
        b.biSizeImage=4*w*h;
        void* bits=nullptr;
        HBITMAP bmp=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,nullptr,0);
        auto old=::SelectObject(dc,bmp);
        auto* root=m_PaintManager.GetRoot();
        root->SetPos(r,false);
        root->Paint(dc,r,nullptr);
        GdiFlush();
        BITMAPFILEHEADER hdr={};
        hdr.bfType=0x4D42;
        hdr.bfOffBits=sizeof(hdr)+sizeof(b);
        hdr.bfSize=hdr.bfOffBits+b.biSizeImage;
        FILE* out=_wfopen((std::wstring(file)+L".bmp").c_str(),L"wb");
        if (!out) ExitProcess(85);
        fwrite(&hdr,1,sizeof(hdr),out); fwrite(&b,1,sizeof(b),out);
        fwrite(bits,1,b.biSizeImage,out);
        fclose(out);
        ::SelectObject(dc,old); DeleteObject(bmp); DeleteDC(dc);
    }
    int tests() {
        auto press=[&](const wchar_t* name){
            auto* c=get(name);
            if (!c || !c->IsVisible() || !c->IsEnabled() || !c->Activate()) ExitProcess(86);
        };
        redraw();
        dump(L"demo");
        v.demo=false;
        redraw();
        dump(L"home");
        press(L"InstallTask"); dump(L"install");
        if (get(L"NextBtn")->IsEnabled()) return 10;
        press(L"BrowseBtn"); dump(L"file");
        press(L"NextBtn"); dump(L"partition");
        press(L"NextBtn"); dump(L"review");
        if (get(L"MainAction")->IsEnabled()) return 11;
        press(L"Acknowledge");
        if (!get(L"MainAction")->IsEnabled()) return 12;
        press(L"AdvancedBtn");dump(L"advanced");
        press(L"Silent");press(L"DoneBtn");dump(L"silent");
        if (get(L"MainAction")->IsEnabled()) return 13;
        press(L"BackBtn");press(L"HomeBtn");press(L"BackupTask");dump(L"source");
        press(L"NextBtn");press(L"BrowseBtn");dump(L"save");press(L"NextBtn");
        if (v.silent) return 14;
        press(L"AdvancedBtn");press(L"EncryptBtn");dump(L"settings");
        press(L"DoneBtn");press(L"Acknowledge");dump(L"backup");
        if (!f.canRun()) return 15;
        press(L"MainAction");
        ::SendMessage(m_hWnd,WM_TIMER,timerId,0);
        dump(L"running");
        for (int i=1;i<50;++i) ::SendMessage(m_hWnd,WM_TIMER,timerId,0);
        if (f.page!=Page::Result || get(L"MainAction")->IsVisible()) return 16;
        press(L"FinishBtn");
        if (f.page!=Page::Home) return 17;
        press(L"RestoreTask");press(L"BrowseBtn");dump(L"restore");
        sample(2);redraw();
        press(L"NextBtn");press(L"NextBtn");press(L"Acknowledge");press(L"MainAction");
        if(session.job!=Job::Data) return 30;
        press(L"BackBtn");
        if(f.busy || f.canRun() || f.page!=Page::Review) return 31;
        press(L"Acknowledge");press(L"MainAction");
        for(int i=0;i<50;++i) ::SendMessage(m_hWnd,WM_TIMER,timerId,0);
        if(f.page!=Page::Result || !v.dataImage) return 32;
        press(L"HomeBtn");press(L"MoreBtn");dump(L"tools");
        for (int i=1;i<=5;++i) {
            press((L"Row"+std::to_wstring(i)).c_str());
            dump((L"group"+std::to_wstring(i)).c_str());
            press(L"BackBtn");
        }
        press(L"HelpBtn");dump(L"help");
        press(L"HomeBtn");v.demo=true;press(L"QuickTask");dump(L"quick-scan");
        if(!f.busy || get(L"QuickRead")->IsVisible() || get(L"NextBtn")->IsVisible()) return 25;
        for(int i=0;i<10;++i) ::SendMessage(m_hWnd,WM_TIMER,timerId,0);
        if(f.page!=Page::Partition || get(L"NextBtn")->IsEnabled()) return 21;
        press(L"BackBtn");dump(L"quick-ready");
        press(L"NextBtn");dump(L"quick-empty");
        select(m_PaintManager,L"QuickDiskBox",1);redraw();dump(L"quick-disk");
        press(L"QuickRefresh");
        if (get(L"NextBtn")->IsEnabled()) return 26;
        select(m_PaintManager,L"QuickDiskBox",1);redraw();
        press(L"NextBtn");dump(L"quick-review");
        if (get(L"MainAction")->IsEnabled() || get(L"AdvancedBtn")->IsVisible()) return 22;
        press(L"Acknowledge");
        press(L"BackBtn");press(L"NextBtn");
        if (get(L"MainAction")->IsEnabled()) return 23;
        press(L"Acknowledge");press(L"MainAction");
        for(int i=0;i<50;++i) ::SendMessage(m_hWnd,WM_TIMER,timerId,0);
        if (f.page!=Page::Result || get(L"MainAction")->IsVisible()) return 24;
        dump(L"quick-done");
        return 0;
    }
#endif
};
}
int WINAPI wWinMain(HINSTANCE inst,HINSTANCE,LPWSTR args,int) {
#ifdef WIZARD_CAPTURE
    automated=wcsstr(args,L"--capture")!=nullptr;
#endif
    for (int id:{101,102,103,104}) if (resource(id).empty()) return 3;
    seedrecover::InitI18n(wcsstr(args,L"--en")?"en":"zh-CN");
    if (!seedrecover::IsSourceLang()) seedrecover::LoadLangText(resource(102));
    CPaintManagerUI::SetInstance(inst);
    ::CoInitialize(nullptr);
    int dpi=automated? (wcsstr(args,L"--200")?192:wcsstr(args,L"--150")?144:wcsstr(args,L"--125")?120:96) : DpiForWindow(nullptr);
    auto s=main_skin::ScaleForDpi(dpi);
    if (!automated || wcsstr(args,L"--small")) {
        RECT work{};
        if (!SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0)) work=RECT{0,0,1024,720};
        if (automated) work=RECT{0,0,800,560};
        double limit=(std::min)({1.0,(work.right-work.left-26)/(1500*s.x),(work.bottom-work.top-36)/(903*s.y)});
        s.x*=limit; s.y*=limit; s.font*=limit;
    }
    main_skin::SetScale(s);
    Demo wnd;
    HWND h=wnd.Create(nullptr,Tr(L"芥子还原 · 懒人版 · 安全演示"),WS_POPUP|WS_CLIPSIBLINGS|WS_CLIPCHILDREN,
                      WS_EX_APPWINDOW,0,0,main_skin::W(),main_skin::H());
    if (!h) return 2;
    if (auto icon=LoadIconW(inst,MAKEINTRESOURCEW(1))) {
        ::SendMessageW(h,WM_SETICON,ICON_BIG,(LPARAM)icon);
        ::SendMessageW(h,WM_SETICON,ICON_SMALL,(LPARAM)icon);
    }
#ifdef WIZARD_CAPTURE
    if (automated) { int rc=wnd.tests(); ::DestroyWindow(h); return rc; }
#endif
    wnd.CenterWindow();
    wnd.ShowWindow(true);
    CPaintManagerUI::MessageLoop();
    ::CoUninitialize();
    return 0;
}
