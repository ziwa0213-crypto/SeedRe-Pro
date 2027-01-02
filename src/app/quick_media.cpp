#include "quick_install.h"
#include "common/i18n.h"
#include "common/logger.h"
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <deque>
#include <objbase.h>

namespace seedrecover::quick {
namespace {
bool extension(const std::wstring& path,const wchar_t* ext) {
    const size_t n=wcslen(ext);
    return path.size()>n && _wcsicmp(path.c_str()+path.size()-n,ext)==0;
}
bool localFile(const std::wstring& path) {
    if(path.size()<4 || path[1]!=L':' || path[2]!=L'\\' || path.find(L':',2)!=std::wstring::npos ||
       !iswalpha(path[0]) || path.size()>=MAX_PATH) return false;
    const auto type=GetDriveTypeW(path.substr(0,3).c_str());
    if(type!=DRIVE_FIXED && type!=DRIVE_REMOVABLE) return false;
    const DWORD a=GetFileAttributesW(path.c_str());
    return a!=INVALID_FILE_ATTRIBUTES && !(a&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_OFFLINE));
}
struct File {
    HANDLE h=INVALID_HANDLE_VALUE;
    explicit File(HANDLE v):h(v){}
    File(const File&)=delete;
    File& operator=(const File&)=delete;
    ~File(){if(h!=INVALID_HANDLE_VALUE) CloseHandle(h);}
    bool valid() const {return h!=INVALID_HANDLE_VALUE;}
    HANDLE release(){auto saved=h;h=INVALID_HANDLE_VALUE;return saved;}
};
bool supported(const IsoImageCandidate& e) {
    return (extension(e.displayName,L".wim") || extension(e.displayName,L".esd")) &&
        e.partCount==1 && e.parts.size()==1 && e.totalBytes && e.totalBytes==e.parts[0].size;
}
bool directInstallFile(const std::wstring& path) {
    const auto slash=path.find_last_of(L"\\/");
    const auto name=slash==std::wstring::npos?path:path.substr(slash+1);
    if(_wcsicmp(name.c_str(),L"install.wim")!=0 &&
       _wcsicmp(name.c_str(),L"install.esd")!=0) return false;
    if(slash==std::wstring::npos) return false;
    const auto parentEnd=slash;
    const auto parentStart=path.find_last_of(L"\\/",parentEnd?parentEnd-1:0);
    const auto parent=path.substr(parentStart==std::wstring::npos?0:parentStart+1,
                                  parentEnd-(parentStart==std::wstring::npos?0:parentStart+1));
    return _wcsicmp(parent.c_str(),L"sources")==0;
}
bool sameEntry(const IsoImageCandidate& a,const IsoImageCandidate& b) {
    return supported(a) && supported(b) && a.format==b.format && a.firstEntryPath==b.firstEntryPath &&
        a.totalBytes==b.totalBytes && a.parts[0].entryPath==b.parts[0].entryPath;
}
bool skipTree(const wchar_t* name) {
    for(auto* ignore:{L".",L"..",L"$Recycle.Bin",L"Windows",L"Program Files",L"Program Files (x86)",
        L"System Volume Information",L"ProgramData",L"AppData",L"node_modules",L".git",L"$WinREAgent",
        L"Windows.old",L"~old",L"~new",L".zj-trash",L".zj-rollback"})
        if(_wcsicmp(name,ignore)==0) return true;
    return false;
}
struct Find {
    HANDLE h;
    ~Find(){if(h!=INVALID_HANDLE_VALUE) FindClose(h);}
};
bool fileMatches(HANDLE h,const ExistingPathIdentity& original) {
    BY_HANDLE_FILE_INFORMATION i{};
    if(!GetFileInformationByHandle(h,&i) || i.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) return false;
    const auto pair=[](DWORD hi,DWORD lo) {return (uint64_t(hi)<<32)|lo;};
    return i.dwVolumeSerialNumber==original.volumeSerial &&
        pair(i.nFileIndexHigh,i.nFileIndexLow)==original.fileId &&
        pair(i.nFileSizeHigh,i.nFileSizeLow)==original.fileBytes &&
        pair(i.ftLastWriteTime.dwHighDateTime,i.ftLastWriteTime.dwLowDateTime)==original.lastWriteTime;
}
struct Temp final: Staging {
    std::wstring path;
    ExistingPathIdentity id;
    HANDLE iso=INVALID_HANDLE_VALUE,image=INVALID_HANDLE_VALUE;
    bool remove=true;
    ~Temp() override {
        if(image!=INVALID_HANDLE_VALUE) CloseHandle(image);
        if(iso!=INVALID_HANDLE_VALUE) CloseHandle(iso);
        if(!remove || path.empty() || !HasUsableImageIdentity(id)) return;
        // Do not delete a replacement, a different removable drive or a reparse point.
        File h(CreateFileW(path.c_str(),DELETE|FILE_READ_ATTRIBUTES,FILE_SHARE_READ,nullptr,
                          OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        ExistingPathIdentity now;
        std::string detail;
        if(h.valid() && fileMatches(h.h,id) && ReadExistingPathIdentity(path,now,detail) &&
           SameImageIdentity(id,now)) {
            FILE_DISPOSITION_INFO remove{TRUE};
            if(SetFileInformationByHandle(h.h,FileDispositionInfo,&remove,sizeof(remove))) return;
        }
        LogWarn("quick setup: temporary image unavailable or identity changed. Left untouched.");
    }
};
bool bootMode(bool& uefi) {
    // The boot session determines the scheme. Never guess BIOS on an unknown result.
    using GetFn=BOOL (WINAPI*)(int*);
    const auto raw=GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"GetFirmwareType");
    GetFn get=nullptr;
    static_assert(sizeof(get)==sizeof(raw));
    std::memcpy(&get,&raw,sizeof(get));
    int mode=0;
    if(!get || !get(&mode) || (mode!=1 && mode!=2)) {
        DWORD value=0,n=sizeof(value);
        if(RegGetValueW(HKEY_LOCAL_MACHINE,L"SYSTEM\\CurrentControlSet\\Control",
                L"PEFirmwareType",RRF_RT_REG_DWORD,nullptr,&value,&n)!=ERROR_SUCCESS ||
                (value!=1 && value!=2)) return false;
        mode=int(value);
    }
    uefi=mode==2;
    return true;
}
bool hostSupports(const ImageDesc& e,bool uefi) {
    SYSTEM_INFO info{};
    GetNativeSystemInfo(&info);
    const bool x64=info.wProcessorArchitecture==PROCESSOR_ARCHITECTURE_AMD64;
    const bool x86=info.wProcessorArchitecture==PROCESSOR_ARCHITECTURE_INTEL;
    if(!e.sizeBytes || e.index<=0 || e.name.empty() || e.osMajor<6 || e.name.find(L"ESP")!=std::wstring::npos ||
       e.name.find(L"ZJEA")!=std::wstring::npos || (!x64 && !x86)) return false;
    // x86 install images on x64 UEFI cannot be booted by the firmware.
    // The UEFI boot checks require the x64 fallback loader.
    if(uefi && (!x64 || e.arch!=9)) return false;
    return e.arch==0 || (x64 && e.arch==9);
}
} // namespace

bool inspect(const std::wstring& path,std::vector<Iso>& images,std::wstring& why) {
    why.clear();
    ExistingPathIdentity id;
    std::string detail;
    if(!extension(path,L".iso") || !localFile(path) ||
       !ReadExistingPathIdentity(path,id,detail) || !HasUsableImageIdentity(id) ||
       id.volumeGuidPath.empty() || !localFile(id.canonicalPath)) {
        why=Tr(L"请选择本地硬盘或 U 盘上可以读取的 ISO 文件。");
        return false;
    }
    const auto scan=ScanIsoForInstallImages(id.canonicalPath);
    size_t before=images.size();
    if(scan.status==IsoFindStatus::Ok) {
        for(const auto& entry:scan.candidates) {
            if(supported(entry))
                images.push_back({id.canonicalPath,entry,id,id.lastWriteTime});
        }
    }
    if(images.size()==before) {
        why=Tr(L"没有找到可用的 install.wim 或 install.esd。请换用完整的 Windows ISO。");
        return false;
    }
    return true;
}
std::vector<std::wstring> localRoots() {
    auto mask=GetLogicalDrives();
    std::vector<std::wstring> removable, fixed;
    for(wchar_t c=L'A';c<=L'Z';++c) if(mask&(1u<<(c-L'A'))) {
        const auto dir=std::wstring(1,c)+L":\\";
        const auto t=GetDriveTypeW(dir.c_str());
        if(t==DRIVE_REMOVABLE) removable.push_back(dir);
        else if(t==DRIVE_FIXED) fixed.push_back(dir);
    }
    // A PE USB is the intended source. Search removable roots first so an old
    // install.wim left on the internal Windows volume is never chosen ahead of it.
    std::vector<std::wstring> roots;
    roots.reserve(removable.size()+fixed.size());
    roots.insert(roots.end(),removable.begin(),removable.end());
    roots.insert(roots.end(),fixed.begin(),fixed.end());
    return roots;
}
std::vector<Iso> discover(const std::vector<std::wstring>& roots,const Notice& notice,bool& limited) {
    // Breadth first so the roots of all disks are checked before large user folders.
    limited=false;
    std::deque<std::pair<std::wstring,int>> dirs;
    for(auto root:roots) {
        if(root.empty()) continue;
        if(root.back()!=L'\\') root+=L"\\";
        dirs.emplace_back(root,0);
    }
    std::vector<Iso> hits;
    size_t count=0,files=0,checked=0;
    const auto started=GetTickCount64();
    const auto overBudget=[&] {return count>18000 || checked>=150 || hits.size()>=64 ||
                                     GetTickCount64()-started>25000;};
    while(!dirs.empty()) {
        auto [dir,depth]=dirs.front();
        dirs.pop_front();
        if(overBudget()) {limited=true;break;}
        if((count++%96)==0 && notice && !notice(-1,Tr(L"正在查找 PE 盘内的安装镜像…"))) return {};
        WIN32_FIND_DATAW d{};
        Find search{FindFirstFileW((dir+L"*").c_str(),&d)};
        if(search.h==INVALID_HANDLE_VALUE) continue;
        do {
            if((++files%512)==0) {
                if(notice && !notice(-1,L"")) return {};
                if(overBudget()) {limited=true;break;}
            }
            if(d.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_OFFLINE)) continue;
            if(d.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY) {
                if(depth>=5 || skipTree(d.cFileName) ||
                   (d.dwFileAttributes&(FILE_ATTRIBUTE_HIDDEN|FILE_ATTRIBUTE_SYSTEM))) continue;
                if(dirs.size()>=18000) {limited=true;continue;}
                if(dir.size()+wcslen(d.cFileName)+2<MAX_PATH) dirs.emplace_back(dir+d.cFileName+L"\\",depth+1);
            } else if(directInstallFile(dir+d.cFileName)) {
                if(overBudget()) {limited=true;break;}
                ++checked;
                const auto path=dir+d.cFileName;
                ExistingPathIdentity id;
                std::string detail;
                if(ReadExistingPathIdentity(path,id,detail) && HasUsableImageIdentity(id)) {
                    IsoImageCandidate entry;
                    entry.displayName=d.cFileName;
                    entry.firstEntryPath=L"sources\\"+std::wstring(d.cFileName);
                    entry.totalBytes=id.fileBytes;
                    entry.partCount=1;
                    entry.parts.push_back({entry.firstEntryPath,id.fileBytes,1});
                    hits.push_back({path,entry,id,id.lastWriteTime});
                }
            }
        } while(FindNextFileW(search.h,&d));
    }
    std::stable_sort(hits.begin(),hits.end(),[](const Iso& a,const Iso& b){
        const auto type=[](const std::wstring& path) {
            return path.size()>=3 ? GetDriveTypeW(path.substr(0,3).c_str()) : 0u;
        };
        const bool ar=type(a.path)==DRIVE_REMOVABLE;
        const bool br=type(b.path)==DRIVE_REMOVABLE;
        if(ar!=br) return ar;
        return a.modified>b.modified;
    });
    return hits;
}
bool readInstallFile(const Iso& source,Prepared& media,const Notice& progress,std::wstring& why) {
    media={};
    why.clear();
    File iso(CreateFileW(source.path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                         FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    std::vector<Iso> current;
    bool currentOk=false;
    if(directInstallFile(source.path)) {
        currentOk=iso.valid() && fileMatches(iso.h,source.identity);
    } else {
        currentOk=iso.valid() && fileMatches(iso.h,source.identity) && inspect(source.path,current,why) &&
            std::any_of(current.begin(),current.end(),[&](const auto& x){
                return SameImageIdentity(x.identity,source.identity) && sameEntry(x.entry,source.entry);
            });
    }
    if(!currentOk) {
        why=Tr(L"PE 盘内的安装镜像已变化或无法读取，请重新查找。");
        return false;
    }
    if(progress && !progress(0,Tr(L"正在读取 PE 中的安装镜像…"))) return false;
    if(directInstallFile(source.path)) {
        auto temp=std::make_shared<Temp>();
        temp->path=source.path;
        temp->id=source.identity;
        temp->remove=false;
        temp->image=iso.release();
        WimEngine engine;
        std::vector<ImageDesc> editions;
        if(!engine.ok() || engine.QuickPrecheck(temp->path,why)!=0 ||
           engine.ListImages(temp->path,editions)!=0 || editions.empty()) {
            if(why.empty()) why=Tr(L"读取 PE 中的 install.wim/install.esd 失败。");
            return false;
        }
        media.file=temp->id;
        media.owner=std::move(temp);
        media.iso=source;
        media.editions=std::move(editions);
        return true;
    }
    const auto parent=source.path.substr(0,source.path.find_last_of(L'\\')+1);
    ULARGE_INTEGER space{};
    if(!GetDiskFreeSpaceExW(parent.c_str(),&space,nullptr,nullptr) ||
       space.QuadPart<128*MiB || source.entry.totalBytes>space.QuadPart-128*MiB) {
        why=Tr(L"镜像所在盘的空间不够。请把 ISO 放到空间充足的其他硬盘或 U 盘上。");
        return false;
    }
    wchar_t fs[32]{};
    if(GetVolumeInformationW(parent.substr(0,3).c_str(),nullptr,0,nullptr,nullptr,nullptr,fs,32) &&
        _wcsicmp(fs,L"FAT32")==0 && source.entry.totalBytes>=4*GiB) {
        why=Tr(L"FAT32 无法保存这么大的安装文件。请把 ISO 放到 NTFS 或 exFAT 分区。");
        return false;
    }
    GUID guid{};
    wchar_t name[44]{};
    if(FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid,name,44)) {
        why=Tr(L"无法创建临时文件名。");return false;
    }
    auto temp=std::make_shared<Temp>();
    const auto ext=extension(source.entry.displayName,L".esd")?L".esd":L".wim";
    temp->path=parent+L"SeedRe-"+name+ext;
    if(temp->path.size()+6>=MAX_PATH) {
        why=Tr(L"目录太深，请把 ISO 移到盘符根目录下再试。");
        return false;
    }
    IsoExtractPlan plan;
    plan.isoPath=source.path;
    plan.outputFirst=temp->path;
    plan.totalBytes=source.entry.totalBytes;
    plan.format=source.entry.format;
    plan.parts=source.entry.parts;
    int last=-1;
    IsoExtractResult result;
    std::string err;
    const int rc=ExtractIsoImage(plan,[&](uint64_t done,uint64_t total){
        const int pct=total?static_cast<int>((long double)done*96/total):0;
        if(!progress) return false;
        const bool changed=pct!=last;
        last=pct;
        return !progress(pct,changed?Tr(L"正在提取安装文件…"):L"");
    },&result,err);
    if(rc || result.outputs.size()!=1 || result.firstPath!=temp->path) {
        if(rc!=2) why=std::wstring(Tr(L"无法提取安装文件。请确认 ISO 所在文件夹可写。"))+L"\n"+U2W(err);
        return false;
    }
    if(!ReadExistingPathIdentity(temp->path,temp->id,err) || !HasUsableImageIdentity(temp->id) ||
       temp->id.fileBytes!=source.entry.totalBytes ||
       ComparePathVolumes(source.identity,temp->id)!=PathVolumeRelation::Same) {
        why=std::wstring(Tr(L"无法核对临时镜像，请检查文件。"))+L"\n"+temp->path;
        return false;
    }
    // Retain both read leases from preparation until the user leaves the task.
    // The worker still rechecks both names and identities after final consent.
    temp->iso=iso.release();
    temp->image=CreateFileW(temp->path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                            FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(temp->image==INVALID_HANDLE_VALUE || !fileMatches(temp->image,temp->id)) {
        why=Tr(L"镜像已更改或正被占用，请重新读取。");return false;
    }
    if(progress && !progress(98,Tr(L"正在读取 Windows 版本…"))) return false;
    WimEngine engine;
    std::vector<ImageDesc> editions;
    if(!engine.ok() || engine.QuickPrecheck(temp->path,why)!=0 ||
       engine.ListImages(temp->path,editions)!=0 || editions.empty()) {
        if(why.empty()) why=Tr(L"读取安装文件失败，请检查 PE 盘内的完整安装镜像。");
        return false;
    }
    media.file=temp->id;
    media.owner=std::move(temp);
    media.iso=source;
    media.editions=std::move(editions);
    return true;
}

bool prepare(const Iso& source,Prepared& media,const Notice& progress,std::wstring& why) {
    bool uefi=false;
    if(!IsWinPE() || !bootMode(uefi) || uefi!=IsUefiFirmware()) {
        why=Tr(L"无法确认 PE 启动方式，请从 Windows PE 启动再试。");
        return false;
    }
    if(!readInstallFile(source,media,progress,why)) return false;
    media.uefi=uefi;
    auto& list=media.editions;
    list.erase(std::remove_if(list.begin(),list.end(),[&](const auto& e){return !hostSupports(e,uefi);}),list.end());
    if(list.empty()) {
        why=Tr(L"没有与当前 PE 启动方式和处理器匹配的 Windows 版本，请更换镜像。");
        return false;
    }
    return true;
}
bool mediaBootCompatible(const Prepared& media,const ImageDesc& edition) {
    bool uefi=false;
    return IsWinPE() && bootMode(uefi) && uefi==IsUefiFirmware() && media.uefi==uefi && hostSupports(edition,uefi);
}
} // namespace seedrecover::quick
