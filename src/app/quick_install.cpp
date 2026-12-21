// Explicit PE-only installation. Never infer consent, a disk or an edition from
// the normal restore controls. All UI data is snapshotted before the worker starts.
#include "quick_install.h"
#include "ops.h"
#include "ops_internal.h"
#include "boot/uefi.h"
#include "common/i18n.h"
#include "common/logger.h"
#include "common/pathutil.h"
#include "common/process.h"
#include "common/selfarch.h"
#include "common/singleton.h"
#include "disk/quick_disk.h"
#include <windows.h>
#include <algorithm>

namespace seedrecover::quick {
namespace {
bool unchanged(const ExistingPathIdentity& id) {
    std::string detail;
    ExistingPathIdentity now;
    return !id.volumeGuidPath.empty() && HasUsableImageIdentity(id) &&
           ReadExistingPathIdentity(id.canonicalPath,now,detail) &&
           !now.volumeGuidPath.empty() && SameImageIdentity(id,now);
}
struct FilePin {
    HANDLE h=INVALID_HANDLE_VALUE;
    FilePin()=default;
    FilePin(const FilePin&)=delete;
    FilePin& operator=(const FilePin&)=delete;
    ~FilePin(){if(h!=INVALID_HANDLE_VALUE) CloseHandle(h);}
    bool pin(const ExistingPathIdentity& id) {
        h=CreateFileW(id.canonicalPath.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,
            OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        BY_HANDLE_FILE_INFORMATION b{};
        const auto pair=[](DWORD high,DWORD low){return (uint64_t(high)<<32)|low;};
        return h!=INVALID_HANDLE_VALUE && GetFileInformationByHandle(h,&b) &&
            !(b.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) &&
            b.dwVolumeSerialNumber==id.volumeSerial && pair(b.nFileIndexHigh,b.nFileIndexLow)==id.fileId &&
            pair(b.nFileSizeHigh,b.nFileSizeLow)==id.fileBytes &&
            pair(b.ftLastWriteTime.dwHighDateTime,b.ftLastWriteTime.dwLowDateTime)==id.lastWriteTime &&
            unchanged(id);
    }
};
bool protect(Environment& env,const std::wstring& path,bool allowRam=true) {
    uint32_t index=0;
    bool ram=false;
    if(!QuickSourceDisk(path,index,ram)) {
        LogWarn("quick: cannot assert backing drive for "+W2U(path));return false;
    }
    if(ram) return allowRam;
    env.protectedDisks.push_back(index);
    return true;
}
bool protectRuntime(Environment& env) {
    wchar_t exe[MAX_PATH]{},win[MAX_PATH]{},temp[MAX_PATH]{};
    const auto a=GetModuleFileNameW(nullptr,exe,MAX_PATH);
    const auto b=GetWindowsDirectoryW(win,MAX_PATH);
    const auto c=GetTempPathW(MAX_PATH,temp);
    if(!a || a>=MAX_PATH || !b || b>=MAX_PATH || !c || c>=MAX_PATH ||
       !protect(env,exe) || !protect(env,AppDir()) || !protect(env,win) || !protect(env,temp) ||
       !protect(env,SysToolPath(L"diskpart.exe"))) return false;
    if(IsPortableRuntime() && (!protect(env,PortableOriginDir()) || !protect(env,PortableSourcePath())))
        return false;
    const auto assets=BootAssetDirFor(AppDir());
    if(!protect(env,assets) || !protect(env,assets+L"\\bootfiles")) return false;
    auto log=ActiveLogPath();
    if(!log.empty()) {
        const auto at=log.find_last_of(L"\\/");
        if(at==std::wstring::npos || !protect(env,log.substr(0,at))) return false;
        if(GetFileAttributesW(log.c_str())!=INVALID_FILE_ATTRIBUTES && !protect(env,log)) return false;
    }
    return true;
}
bool environment(const Prepared& media,int edition,Environment& env,std::wstring& why) {
    env={};
    if(!IsWinPE() || !media.owner || edition<0 || size_t(edition)>=media.editions.size() ||
       !mediaBootCompatible(media,media.editions[edition])) {
        why=Tr(L"请从 PE 启动，并选择与电脑匹配的 Windows 版本。");return false;
    }
    env.pe=true;
    if(!unchanged(media.iso.identity) || !unchanged(media.file) ||
       ComparePathVolumes(media.iso.identity,media.file)!=PathVolumeRelation::Same ||
       !protect(env,media.iso.identity.canonicalPath,false) ||
       !protect(env,media.file.canonicalPath,false)) {
        why=Tr(L"无法核对镜像所在的硬盘。请重新选择本地或 U 盘上的 ISO。");return false;
    }
    if(!protectRuntime(env)) {
        why=Tr(L"无法核对程序和临时文件的位置。请把 EXE 放在另一块可写的 U 盘上运行。");return false;
    }
    env.disks=EnumerateDisks(true);
    env.known=true;
    return true;
}
PartInitPlan partPlan(const Choice& t) {
    PartInitPlan result;
    result.diskIndex=t.disk.index;
    result.diskSerial=t.disk.serial;
    result.diskModel=t.disk.model;
    result.diskLocator=t.disk.locator;
    result.diskSizeBytes=t.disk.sizeBytes;
    result.scheme=t.plan.scheme;
    result.systemGb=t.plan.systemGb;
    result.createData=t.plan.data;
    return result;
}
bool verifyInstallImage(const Prepared& media,const ImageDesc& wanted,const Notice& notice,std::wstring& reason) {
    WimEngine engine;
    const auto& path=media.file.canonicalPath;
    std::vector<ImageDesc> editions;
    if(!engine.ok() || engine.Probe(path,reason)!=0 || engine.QuickPrecheck(path,reason)!=0 ||
       engine.ListImages(path,editions)!=0) {
        if(reason.empty()) reason=Tr(L"读取安装文件失败，请换用完整的 Windows ISO。");
        return false;
    }
    int count=0;
    for(const auto& e:editions) {
        if(e.name.find(L"ESP")!=std::wstring::npos || e.name.find(L"ZJEA")!=std::wstring::npos) {
            reason=Tr(L"这个镜像包含备份数据，请使用原版 Windows 安装镜像。");return false;
        }
        if(e.index==wanted.index) {
            ++count;
            if(e.arch!=wanted.arch || e.name!=wanted.name || e.sizeBytes!=wanted.sizeBytes ||
                e.osMajor!=wanted.osMajor || e.osMinor!=wanted.osMinor || !mediaBootCompatible(media,e)) {
                reason=Tr(L"Windows 版本已经变化，请重新选择。");return false;
            }
        }
    }
    if(count!=1) {
        reason=Tr(L"Windows 版本已经变化，请重新选择。");return false;
    }
    const auto has=[&](const wchar_t* name){
        bool exists=false;
        return engine.ImagePathExists(path,wanted.index,name,&exists)==0 && exists;
    };
    if(!has(L"\\Windows\\System32\\winload.exe") ||
       !has(L"\\Windows\\System32\\config\\SYSTEM") ||
       !has(L"\\Windows\\System32\\config\\BCD-Template") ||
       !has(L"\\Windows\\System32\\ntoskrnl.exe") ||
       (media.uefi && (!has(L"\\Windows\\System32\\winload.efi") ||
                        !has(L"\\Windows\\Boot\\EFI\\bootmgfw.efi"))) ||
       (!media.uefi && !has(L"\\Windows\\Boot\\PCAT\\bootmgr"))) {
        reason=Tr(L"安装镜像缺少 Windows 系统或启动文件，请换用完整的 ISO。");return false;
    }
    int last=-1;
    const int rc=engine.Verify(path,[&](int pct,const std::string&){
        const int value=2+std::clamp(pct,0,100)*37/100;
        const bool update=value!=last;
        last=value;
        return !notice(value,update?Tr(L"正在完整校验安装镜像，尚未清空硬盘…"):L"");
    });
    if(rc) {
        reason=Tr(L"安装镜像未通过完整性校验，已停止。");
        LogWarn("quick: full WIM verification rc="+std::to_string(rc));
        return false;
    }
    LogInfo("quick: full install image verification passed before disk changes");
    return true;
}
} // namespace

bool candidates(const Prepared& media,int edition,std::vector<Choice>& out,std::wstring& why) {
    out.clear();why.clear();
    Environment env;
    if(!environment(media,edition,env,why)) return false;
    for(const auto& d:env.disks) {
        if(!eligible(d,env)) continue;
        const auto plan=layout(d,media.uefi,media.editions[edition].sizeBytes);
        if(!plan.valid || !QuickDiskSupported(d)) continue;
        out.push_back({d,plan,QueryDiskHealth(d.index).caution});
    }
    if(out.empty()) why=Tr(L"没有可用的内置硬盘。请把软件和 ISO 放在另一块可写的 U 盘上，再刷新硬盘。");
    return true;
}

void RunQuickInstall(const Request& r,const Notice& notify,Outcome& out) {
    out={};
    if(!r.confirmed || !r.media || !notify || !r.media->owner ||
       r.edition<0 || size_t(r.edition)>=r.media->editions.size() || !r.target.plan.valid || !IsWinPE()) {
        out.reason=Tr(L"请在 PE 中重新选择镜像和硬盘，并确认清空整盘。");return;
    }
    try {
        OpLockGuard lease;
        if(!lease.ok()) {out.reason=Tr(L"另一个任务正在运行，请稍后再试。");return;}
        FilePin iso,wim;
        QuickDiskWriter writer;
        const auto& media=*r.media;
        const auto& edition=media.editions[r.edition];
        const auto& disk=r.target.disk;
        const auto& plan=r.target.plan;
        std::wstring why;
        RestoreRequest restore;
        PartitionInfo selected;
        DiskInfo created;
        const auto verifiedTarget=[&] {
            if(!IsWinPE() || !unchanged(media.file) || !unchanged(media.iso.identity) ||
               selected.letter.empty() || created.parts.empty() || !writer.check(created)) return false;
            const auto all=EnumerateDisks(true);
            PartitionInfo actual;
            std::string detail;
            if(!FindUniqueStagedTarget(restore.confirmedTargetIdentity,all,actual,detail) ||
               selected.volumeName!=actual.volumeName || selected.letter!=actual.letter ||
               selected.diskIndex!=actual.diskIndex || selected.partNumber!=actual.partNumber ||
               selected.guid!=actual.guid || selected.mbrSignature!=actual.mbrSignature) return false;
            unsigned serials=0,exact=0;
            for(const auto& d:all) {
                if(serialKey(d.serial)==serialKey(created.serial)) ++serials;
                if(d.index==disk.index && sameDevice(created,d) && sameLayout(created,d)) ++exact;
            }
            return serials==1 && exact==1 && writer.check(created);
        };
        auto current=[&](Environment& env,bool before) {
            if(!environment(media,r.edition,env,why)) return false;
            if(!matches(disk,env,before) || !samePlan(plan,layout(disk,media.uefi,edition.sizeBytes))) {
                why=Tr(L"硬盘身份或分区方案已变化，请重新选择硬盘。");return false;
            }
            return true;
        };
        Steps steps;
        steps.cancelled=[&]{return !notify(-1,L"");};
        steps.preflight=[&]{
            if(!notify(0,Tr(L"正在核对镜像和目标硬盘…"))) return false;
            if(!iso.pin(media.iso.identity) || !wim.pin(media.file)) {
                why=Tr(L"镜像已更改或正被占用，请重新读取。");return false;
            }
            Environment env;
            return current(env,true) && verifyInstallImage(media,edition,notify,why);
        };
        steps.revalidate=[&]{
            if(!notify(40,Tr(L"正在复核硬盘和分区方案…"))) return false;
            Environment env;
            if(!current(env,true)) return false;
            if(QueryDiskHealth(disk.index).caution && !r.target.healthWarning) {
                why=Tr(L"检测到新的硬盘健康警告，已停止。请先检查硬盘。");return false;
            }
            if(!writer.bind(disk,partPlan(r.target),why)) return false;
            return notify(41,Tr(L"即将清空所选硬盘…"));
        };
        steps.erase=[&]{return writer.erase(why);};
        steps.create=[&]{
            return writer.create([&](int pct,const std::string&){
                return notify(42+std::clamp(pct,0,100)/10,Tr(L"正在分区并快速格式化…"));
            },why);
        };
        steps.readBack=[&]{
            if(!notify(53,Tr(L"正在核对新建的 Windows 分区…"))) return false;
            const auto letters=writer.letters();
            for(int i=0;i<12;++i) {
                if(i) Sleep(300);
                if(steps.cancelled()) return false;
                Environment env;
                if(!current(env,false)) return false;
                for(const auto& d:env.disks) if(d.index==disk.index) {
                    PartitionInfo p;
                    if(!writer.check(d) ||
                       !createdSystem(d,plan,letters.system,letters.esp,letters.data,p)) continue;
                    const auto id=BuildStagedTargetIdentity(p,d.serial);
                    std::string detail;
                    PartitionInfo unique;
                    if(id.empty() || !FindUniqueStagedTarget(id,env.disks,unique,detail) ||
                        unique.diskIndex!=p.diskIndex || unique.partNumber!=p.partNumber ||
                        unique.volumeName!=p.volumeName || unique.letter!=p.letter ||
                        media.uefi!=UseUefiBootFor(p) || p.freeBytes<edition.sizeBytes+2*GiB) continue;
                    created=d;
                    selected=p;
                    restore.verifiedInstallTarget=verifiedTarget;
                    restore.image=media.file.canonicalPath;
                    restore.disk=int(p.diskIndex);
                    restore.part=int(p.partNumber);
                    restore.index=edition.index;
                    restore.confirmedTargetIdentity=id;
                    restore.confirmedTargetVolume=p.volumeName;
                    restore.path=RestorePath::InPlace;
                    restore.preparation=PreparationChoice::Reextract;
                    restore.engine="swap";
                    restore.repairBoot=true;
                    restore.formatTarget=false; // DiskPart already formatted the new NTFS volume.
                    restore.targetMode="keep";
                    return true;
                }
            }
            why=Tr(L"无法确认新建的系统分区或启动方式。已停止写入 Windows，请检查硬盘。");
            return false;
        };
        steps.apply=[&]() -> int {
            if(!notify(55,Tr(L"正在安装 Windows…"))) return 6;
            std::string err;
            bool reboot=false;
            int last=-1;
            const int rc=StageRestore(restore,err,&reboot,[&](int pct,const std::string&){
                const int value=55+std::clamp(pct,0,100)*43/100;
                const bool update=value!=last;
                last=value;
                return !notify(value,!update?L"":(value<98?Tr(L"正在安装 Windows…"):Tr(L"正在配置启动文件…")));
            });
            if(reboot || rc!=0) {
                why=U2W(err);
                return rc?rc:RESTORE_BOOT_UNFIXED;
            }
            // An applied WIM alone is insufficient. Verify the boot files on the new disk.
            out.filesApplied=true;
            notify(99,Tr(L"正在确认 Windows 启动文件…"));
            const auto windows=selected.letter+L":\\Windows";
            const auto present=[&](const wchar_t* file) {
                WIN32_FILE_ATTRIBUTE_DATA data{};
                return GetFileAttributesExW((windows+file).c_str(),GetFileExInfoStandard,&data) &&
                    !(data.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) &&
                    (data.nFileSizeLow || data.nFileSizeHigh);
            };
            const auto esp=std::wstring(1,writer.letters().esp)+L":\\";
            std::string detail;
            if(!verifiedTarget() || !present(L"\\System32\\config\\SYSTEM") ||
               !present(media.uefi?L"\\System32\\winload.efi":L"\\System32\\winload.exe") ||
               !(media.uefi?VerifyEspBcd(esp,windows,detail):BiosBcdLooksValid(selected.letter[0],detail))) {
                why=Tr(L"Windows 已写入，但启动文件核对失败。请在 PE 中检查并修复引导。");
                LogWarn("quick: boot verification incomplete "+detail);
                return RESTORE_BOOT_UNFIXED;
            }
            notify(100,Tr(L"Windows 安装完成"));
            return 0;
        };
        execute(r.confirmed,steps,out);
        if(!out.success) {
            out.cancelled=out.cancelled || steps.cancelled();
            out.reason=out.cancelled && !out.filesApplied ? Tr(L"已停止一键装机。") : why;
            if(out.reason.empty()) out.reason=Tr(L"未能完成一键装机，请查看日志。");
        }
    } catch(...) {
        out.success=false;
        out.reason=Tr(L"一键装机意外中断，请查看日志。");
    }
    if(!out.success) LogWarn("quick: stopped, disk changes possible="+std::to_string(out.touched)+
            " files applied="+std::to_string(out.filesApplied)+" "+W2U(out.reason));
}
} // namespace seedrecover::quick
