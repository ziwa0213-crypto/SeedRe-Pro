#include "common/i18n.h"
#include "main_form.h"
#include "gui/confirm_dlg.h"
#include "gui/wizard_view.h"
#include "common/logger.h"

using namespace seedrecover;
using wizard::Page;
using wizard::Task;
namespace q=seedrecover::quick;

namespace {
std::wstring oneLine(std::wstring text) {
    for(auto& c:text)
        if(c<L' ' || (c>=0x202a && c<=0x202e) || (c>=0x2066 && c<=0x2069)) c=L' ';
    return text;
}
std::wstring driveLetters(const DiskInfo& d) {
    std::wstring s;
    for(const auto& p:d.parts) if(!p.letter.empty()) {
        if(!s.empty()) s+=L"  ";
        s+=p.letter+L":";
    }
    return s;
}
std::wstring diskTitle(const DiskInfo& d) {
    wchar_t amount[48]{};
    swprintf(amount,48,L"%.1f GB",double(d.sizeBytes)/q::GiB);
    const auto letters=driveLetters(d);
    return Tr(L"磁盘 ")+std::to_wstring(d.index)+Tr(L"  ·  ")+amount+Tr(L"  ·  ")+
        oneLine(d.model)+(letters.empty()?L"":std::wstring(Tr(L"  ·  "))+letters);
}
std::wstring editionTitle(const ImageDesc& img) {
    return std::to_wstring(img.index)+Tr(L"  ·  ")+oneLine(img.name)+(img.arch==9?L"  (x64)":L"  (x86)");
}
std::wstring layoutTitle(const q::Choice& choice) {
    const auto& plan=choice.plan;
    const bool gpt=plan.scheme==DiskScheme::Gpt;
    std::wstring title=gpt?L"GPT":L"MBR";
    title+=std::wstring(Tr(L"  ·  "))+Tr(L"系统 ")+std::to_wstring(plan.systemGb)+L" GB";
    if(plan.data) {
        const auto remaining=(choice.disk.sizeBytes-(gpt?316:0)*q::MiB)/q::GiB;
        title+=std::wstring(Tr(L"  ·  "))+Tr(L"数据约 ")+std::to_wstring(remaining-plan.systemGb)+L" GB";
    } else title+=std::wstring(Tr(L"  ·  "))+Tr(L"不单独建数据分区");
    return title;
}
struct ScanResult {
    std::vector<q::Iso> images;
    bool limited=false;
    std::wstring why;
};
struct InstallResult {
    q::Outcome out;
    std::vector<DiskInfo> refreshed;
};
} // namespace

void CMainForm::RebuildQuick() {
    if(m_flow.task!=Task::Quick || !m_flow.inTask()) return;
    const bool rendering=m_rendering;
    m_rendering=true;
    std::vector<std::wstring> images,editions,targets;
    for(const auto& iso:m_quick.found) {
        auto name=oneLine(iso.path);
        if(m_quick.found.size()>1) name+=Tr(L"  ·  ")+oneLine(iso.entry.firstEntryPath);
        images.push_back(name);
    }
    if(images.empty()) images.push_back(Tr(L"手动选择 ISO 或重新查找"));
    if(m_quick.prepared)
        for(const auto& img:m_quick.prepared->editions) editions.push_back(editionTitle(img));
    targets.push_back(m_quick.targets.empty()?Tr(L"没有可用的内置硬盘"):Tr(L"请选择要清空的硬盘"));
    for(const auto& t:m_quick.targets) targets.push_back(diskTitle(t.disk));
    auto& pm=m_PaintManager;
    wizard::choices(pm,L"QuickIsoBox",images,m_quick.hasIso()?m_quick.iso:0);
    wizard::choices(pm,L"QuickEditionBox",editions,m_quick.edition);
    wizard::choices(pm,L"QuickDiskBox",targets,m_quick.disk+1);
    m_rendering=rendering;
}

void CMainForm::FillQuickView(wizard::View& v) {
    v.status=m_lastStatus;
    v.completed=m_flow.page==Page::Result;
    v.quickFound=m_quick.hasIso();
    v.quickPrepared=m_quick.ready();
    v.quickHasDisks=!m_quick.targets.empty();
    if(!v.quickFound) return;
    const auto& iso=m_quick.found[m_quick.iso];
    v.path=oneLine(iso.path);
    wchar_t bytes[48]{};
    swprintf(bytes,48,L"%.2f GB",double(iso.entry.totalBytes)/q::GiB);
    v.quickSummary=oneLine(iso.entry.firstEntryPath)+Tr(L"  ·  ")+Tr(L"临时文件约 ")+bytes;
    if(!v.quickPrepared) return;
    v.image=editionTitle(m_quick.prepared->editions[m_quick.edition]);
    if(!m_quick.selected()) return;
    const auto& t=m_quick.targets[m_quick.disk];
    const auto& d=t.disk;
    const auto letters=driveLetters(d);
    const auto serial=oneLine(q::serialKey(d.serial));
    v.part=diskTitle(d);
    v.partDetail=std::wstring(Tr(L"序列号 "))+serial+Tr(L"  ·  ")+
        (t.plan.scheme==DiskScheme::Gpt ? L"UEFI  /  EFI 300 MB + MSR 16 MB":L"BIOS  /  MBR");
    v.quickVolumes=d.parts.empty()?Tr(L"将重新初始化整块硬盘，所有原有数据都会丢失。"):
        Tr(L"将删除整块硬盘上的 ")+std::to_wstring(d.parts.size())+
        Tr(L" 个分区和全部文件。");
    if(!letters.empty()) v.quickVolumes+=L"  "+letters;
    v.quickLayout=layoutTitle(t);
    v.quickSummary=t.healthWarning?Tr(L"硬盘健康状况有警告，建议先更换硬盘。"):v.partDetail;
    if(t.healthWarning) v.partDetail+=L"\n"+v.quickSummary;
}

bool CMainForm::HandleQuick(const wchar_t* id,bool click,bool select) {
    const auto page=m_flow.page;
    auto is=[&](const wchar_t* name){return wcscmp(id,name)==0;};
    if(click && page==Page::File) {
        if(is(L"QuickPick")) {QuickPick();return true;}
        if(is(L"QuickRescan")) {QuickScan();return true;}
        if(is(L"QuickRead")) {QuickPrepare();return true;}
        if(is(L"NextBtn")) {QuickTargets();return true;}
    }
    if(click && is(L"QuickRefresh") && page==Page::Partition) {QuickTargets();return true;}
    if(select) {
        const auto i=wizard::selection(m_PaintManager,id);
        if(is(L"QuickIsoBox") && page==Page::File) {
            if(m_quick.iso==i) return true;
            m_quick.resetImage();
            m_quick.iso=i;
            // Never rebuild a combo from inside its own selection notification.
        } else if(is(L"QuickEditionBox") && page==Page::File) {
            if(m_quick.edition==i) return true;
            m_quick.resetTarget();
            m_quick.edition=i;
        } else if(is(L"QuickDiskBox") && page==Page::Partition) {
            m_quick.disk=i-1;  // The placeholder is never a target, even with just one disk.
        } else return true;
        ClearReview();
        UpdateMainAction();
        SetIdleStatus();
        return true;
    }
    return false;
}

void CMainForm::QuickScan(const std::wstring& manual) {
    if(m_busy || m_flow.task!=Task::Quick || m_flow.page!=Page::File) return;
    ClearReview();
    m_quick={};
    RebuildQuick();
    m_atomicBackupCancel=false;
    m_workerDest.clear();
    auto result=std::make_shared<ScanResult>();
    RunTask(manual.empty()?Tr(L"正在查找 Windows ISO…"):Tr(L"正在读取 ISO 目录…"),true,
        [this,result,manual](const TaskProgressFn& send) {
            if(!manual.empty()) return q::inspect(manual,result->images,result->why)?0:1;
            result->images=q::discover(q::localRoots(),[&](int pct,const std::wstring& s){
                return s.empty()?!m_cancel.load():send(pct,s);
            },result->limited);
            return 0;
        },[this,result](int rc){
            if(m_cancelling || m_cancel) return;
            m_quick.found=std::move(result->images);
            m_quick.iso=m_quick.found.empty()?-1:0;
            RebuildQuick();
            UpdateMainAction();
            SetIdleStatus();
            if(rc && !result->why.empty()) {
                SetStatus(result->why);
                MessageBoxW(m_hWnd,result->why.c_str(),Tr(L"选择 Windows 镜像"),MB_OK|MB_ICONWARNING);
            } else if(result->limited)
                SetStatus(Tr(L"已查找常用目录。没有找到需要的镜像时，请手动选择 ISO。"));
        });
}

void CMainForm::QuickPrepare() {
    if(m_busy || !m_pe || m_flow.task!=Task::Quick || m_flow.page!=Page::File ||
       !m_quick.hasIso() || m_quick.iso!=wizard::selection(m_PaintManager,L"QuickIsoBox")) return;
    ClearReview();
    m_quick.resetImage();
    const auto iso=m_quick.found[m_quick.iso];
    auto prepared=std::make_shared<q::Prepared>();
    auto why=std::make_shared<std::wstring>();
    m_atomicBackupCancel=false;
    m_workerDest.clear();
    RunTask(Tr(L"正在提取安装文件…"),false,
        [this,iso,prepared,why](const TaskProgressFn& send) {
            return q::prepare(iso,*prepared,[&](int pct,const std::wstring& s) {
                return s.empty()?!m_cancel.load():send(pct,s);
            },*why)?0:1;
        },[this,prepared,why](int rc) {
            if(m_cancelling || m_cancel) return;
            if(rc==0 && !prepared->editions.empty()) {
                m_quick.prepared=prepared;
                m_quick.edition=0;
            } else {
                if(why->empty()) *why=Tr(L"读取安装文件失败，请换用完整的 Windows ISO。");
                MessageBoxW(m_hWnd,why->c_str(),Tr(L"读取 Windows 版本"),MB_OK|MB_ICONWARNING);
            }
            RebuildQuick();
            UpdateMainAction();
            SetIdleStatus();
        });
}

void CMainForm::QuickTargets() {
    SyncWizardState();
    if(m_busy || m_flow.task!=Task::Quick || !m_flow.file ||
        (m_flow.page!=Page::File && m_flow.page!=Page::Partition)) return;
    ClearReview();
    m_quick.resetTarget();
    const auto media=m_quick.prepared;
    const auto edition=m_quick.edition;
    auto targets=std::make_shared<std::vector<q::Choice>>();
    auto why=std::make_shared<std::wstring>();
    m_atomicBackupCancel=false;
    m_workerDest.clear();
    RunTask(Tr(L"正在检查可用的内置硬盘…"),true,
        [media,edition,targets,why](const TaskProgressFn&){
            return q::candidates(*media,edition,*targets,*why)?0:1;
        },[this,targets,why](int rc) {
            if(m_cancelling || m_cancel) return;
            if(rc==0) {
                m_quick.targets=std::move(*targets);
                ChangePage(Page::Partition);
            } else {
                m_quick.resetImage();
                ChangePage(Page::File);
                if(why->empty()) *why=Tr(L"无法获取硬盘信息，请检查 PE 环境。");
                MessageBoxW(m_hWnd,why->c_str(),Tr(L"选择硬盘"),MB_OK|MB_ICONWARNING);
            }
            if(!why->empty()) SetStatus(*why);
        });
}

void CMainForm::QuickStart() {
    SyncWizardState();
    if(m_quickConfirming || m_flow.task!=Task::Quick || !m_flow.canRun() ||
       !m_pe || !m_quick.selected()) {ClearReview();UpdateMainAction();return;}
    const auto details=m_reviewed;
    const auto v=WizardView();
    q::Request req=m_quickReview;
    const std::wstring warning=Tr(L"将清空所选硬盘，所有分区和文件都会丢失，无法撤销。");
    const auto msg=warning+L"\n\n"+details+L"\n\n"+
        Tr(L"请确认重要文件和 BitLocker 恢复密钥已备份到其他硬盘。");
    m_quickConfirming=true;
    const int answer=CConfirmDlg::Ask2(m_hWnd,Tr(L"最后确认整盘安装"),msg,
        Tr(L"取消"),Tr(L"清空整盘并安装"),false,warning);
    m_quickConfirming=false;
    SyncWizardState();
    const bool same=m_flow.task==Task::Quick && m_flow.canRun() && m_quick.selected() &&
        m_reviewed==details && v.details(Task::Quick)==details && m_quick.unchanged(req);
    ClearReview();
    UpdateMainAction();
    if(answer!=1 || !same) return;
    req.confirmed=true;
    auto result=std::make_shared<InstallResult>();
    m_quickWriting=true;
    m_atomicBackupCancel=false;
    m_workerDest.clear();
    RunTask(Tr(L"正在核对镜像和目标硬盘…"),false,
        [this,req,result](const TaskProgressFn& send){
            q::RunQuickInstall(req,[&](int pct,const std::wstring& s){
                return s.empty()?!m_cancel.load():send(pct,s);
            },result->out);
            if(result->out.touched && !m_cancel.load()) result->refreshed=EnumerateDisks(true);
            return result->out.success?0:1;
        },[this,result](int){
            m_quickWriting=false;
            const auto& out=result->out;
            auto message=out.reason;
            if(!out.success) {
                if(message.empty()) message=Tr(L"未能完成一键装机，请查看日志。");
                message+=L"\n\n";
                message+=out.filesApplied?Tr(L"Windows 文件已写入，但启动配置可能未完成。请先检查引导，不要重复清盘。"):
                    out.touched?Tr(L"硬盘可能已经清空或只写入了部分文件。请留在 PE 中检查，暂时不要重启。"):
                    Tr(L"尚未清空所选硬盘。");
            }
            if(m_cancelling || m_cancel) {
                if(out.touched) m_quickStopNote=out.success?Tr(L"安装已完成，退出后请从目标硬盘启动。"):message;
                return;
            }
            if(out.touched) {
                ++m_partsGen;
                PopulatePartitions(result->refreshed);
                InvalidateBootMenuStatus();
            }
            if(out.success) {
                m_quick.prepared->owner.reset();
                SetStatus(Tr(L"安装完成，请拔出 PE 启动盘并手动重启。"));
                ShowResult(false,false,m_quick.found[m_quick.iso].path);
            } else {
                m_quick.resetImage();
                ChangePage(Page::File);
                SetStatus(out.touched?Tr(L"安装已中断，请检查硬盘。"):Tr(L"尚未清空所选硬盘。"));
                MessageBoxW(m_hWnd,message.c_str(),Tr(L"一键装机未完成"),MB_OK|MB_ICONWARNING);
            }
        });
}
