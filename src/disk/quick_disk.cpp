#include "quick_disk.h"
#include "partscript.h"
#include "mbrcode.h"
#include "common/i18n.h"
#include "common/process.h"
#include "common/logger.h"
#include "common/pathutil.h"
#include "common/selfarch.h"
#include <windows.h>
#include <winioctl.h>
#include <objbase.h>
#include <algorithm>
#include <cwctype>

namespace seedrecover {
namespace {
struct Device {
    HANDLE h=INVALID_HANDLE_VALUE;
    Device()=default;
    explicit Device(HANDLE a):h(a){}
    Device(const Device&)=delete;
    Device& operator=(const Device&)=delete;
    Device(Device&& other) noexcept:h(other.h) {other.h=INVALID_HANDLE_VALUE;}
    void close(){if(valid()) CloseHandle(h);h=INVALID_HANDLE_VALUE;}
    ~Device(){close();}
    bool valid() const {return h!=INVALID_HANDLE_VALUE && h;}
};
bool diskMatches(const DiskInfo& d,const DiskInfo& b) {
    return d.index==b.index && d.sizeBytes==b.sizeBytes && !d.serial.empty() &&
        d.serial==b.serial && d.locator==b.locator && d.model==b.model &&
        d.busType==b.busType && !b.isUsb && !b.isRemovable;
}
bool layoutMatches(const DiskInfo& a,const DiskInfo& b) {
    if(a.style!=b.style || a.tableId!=b.tableId || a.parts.size()!=b.parts.size()) return false;
    for(size_t i=0;i<a.parts.size();++i) {
        const auto& x=a.parts[i];const auto& y=b.parts[i];
        if(x.partNumber!=y.partNumber || x.guid!=y.guid || x.offsetBytes!=y.offsetBytes ||
           x.sizeBytes!=y.sizeBytes || x.mbrSignature!=y.mbrSignature || x.isEsp!=y.isEsp ||
           x.isMsr!=y.isMsr || x.isRecovery!=y.isRecovery) return false;
    }
    return true;
}
std::wstring devicePath(uint32_t index) {
    return L"\\\\.\\PhysicalDrive"+std::to_wstring(index);
}
bool queryExtents(HANDLE volume,uint32_t& index,uint64_t* offset=nullptr) {
    VOLUME_DISK_EXTENTS extents{};
    DWORD returned=0;
    if(!DeviceIoControl(volume,IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS,nullptr,0,&extents,
        sizeof(extents),&returned,nullptr) || returned<sizeof(extents) || extents.NumberOfDiskExtents!=1) return false;
    index=extents.Extents[0].DiskNumber;
    if(offset) *offset=extents.Extents[0].StartingOffset.QuadPart;
    return index!=DWORD(-1);
}
bool plainTool(const std::wstring& path) {
    const DWORD attrs=GetFileAttributesW(path.c_str());
    return attrs!=INVALID_FILE_ATTRIBUTES && !(attrs&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT));
}
bool supportedBus(uint32_t t) {
    switch(t) {
        case BusTypeScsi: case BusTypeAta: case BusTypeRAID: case BusTypeSas:
        case BusTypeSata: case BusTypeNvme: return true;
        default: return false;
    }
}
bool currentDisk(HANDLE h,const DiskInfo& disk,DiskInfo& now) {
    return ReadBoundDisk(h,now) && diskMatches(disk,now);
}
bool isWritable(HANDLE h) {
    DWORD n=0;
    return !!DeviceIoControl(h,IOCTL_DISK_IS_WRITABLE,nullptr,0,nullptr,0,&n,nullptr);
}
bool sameFile(const BY_HANDLE_FILE_INFORMATION& a,const BY_HANDLE_FILE_INFORMATION& b) {
    return a.dwVolumeSerialNumber==b.dwVolumeSerialNumber &&
        a.nFileIndexHigh==b.nFileIndexHigh && a.nFileIndexLow==b.nFileIndexLow &&
        (a.nFileIndexHigh || a.nFileIndexLow) && !(b.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT);
}
// Never run diskpart from a shared, predictable and replaceable .txt path.
// A unique script is created and checked before destructive work, then held
// read-only (no write/delete sharing) through execution. Clean is never scripted.
struct Script {
    std::wstring path;
    Device pin;
    BY_HANDLE_FILE_INFORMATION identity{};
    bool prepare(const std::wstring& folder,const std::string& text) {
        wchar_t name[42]{};
        GUID id{};
        if(text.empty() || text.size()>1024 || FAILED(CoCreateGuid(&id)) ||
           !StringFromGUID2(id,name,42)) return false;
        path=folder+L"SeedRe-"+name+L".txt";
        Device output(CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
                                  FILE_ATTRIBUTE_TEMPORARY,nullptr));
        DWORD written=0;
        if(!output.valid() || !WriteFile(output.h,text.data(),DWORD(text.size()),&written,nullptr) ||
            written!=text.size() || !FlushFileBuffers(output.h) ||
            !GetFileInformationByHandle(output.h,&identity)) return false;
        output.close();
        pin.h=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                          FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
        BY_HANDLE_FILE_INFORMATION check{};
        char bytes[1025]{};
        DWORD got=0;
        return pin.valid() && GetFileInformationByHandle(pin.h,&check) && sameFile(identity,check) &&
            ReadFile(pin.h,bytes,sizeof(bytes),&got,nullptr) && got==text.size() &&
            std::string(bytes,got)==text;
    }
    ~Script() {
        if(path.empty() || !(identity.nFileIndexHigh || identity.nFileIndexLow)) return;
        pin.close();
        Device f(CreateFileW(path.c_str(),DELETE|FILE_READ_ATTRIBUTES,FILE_SHARE_READ,nullptr,
                          OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        BY_HANDLE_FILE_INFORMATION check{};
        FILE_DISPOSITION_INFO remove{TRUE};
        if(f.valid() && GetFileInformationByHandle(f.h,&check) && sameFile(identity,check))
            SetFileInformationByHandle(f.h,FileDispositionInfo,&remove,sizeof(remove));
    }
};
bool mappedTo(const std::wstring& volume,uint32_t index,uint64_t start) {
    Device h(CreateFileW(volume.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,
                         nullptr,OPEN_EXISTING,0,nullptr));
    uint32_t actual=0;uint64_t offset=0;
    return h.valid() && queryExtents(h.h,actual,&offset) && actual==index && offset==start;
}
bool internalTarget(const DiskInfo& d) {
    if((d.style==PartitionStyle::Unknown && !d.parts.empty()) ||
       !IsWinPE() || d.serial.empty() || d.model.empty() || d.isUsb || d.isRemovable ||
       !supportedBus(d.busType)) return false;
    for(const auto& part:d.parts) {
        if(part.isSystem || part.diskIndex!=d.index || !part.sizeBytes || !part.offsetBytes ||
           part.sizeBytes>d.sizeBytes || part.offsetBytes>d.sizeBytes-part.sizeBytes) return false;
    }
    return true;
}
} // namespace

bool QuickSourceDisk(const std::wstring& path,uint32_t& index,bool& ram) {
    ram=false;index=DWORD(-1);
    if(path.empty()) return false;
    std::wstring normalized=path;
    while(normalized.size()>3 && normalized.back()==L'\\') normalized.pop_back();
    Device file(CreateFileW(normalized.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                            nullptr,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,nullptr));
    if(!file.valid()) return false;
    wchar_t actual[32768]{};
    DWORD n=GetFinalPathNameByHandleW(file.h,actual,32768,FILE_NAME_NORMALIZED|VOLUME_NAME_NT);
    if(n && n<32768 && _wcsnicmp(actual,L"\\Device\\Ramdisk",15)==0) {
        auto* suffix=actual+15;
        if(_wcsnicmp(suffix,L"Volume",6)==0) suffix+=6;
        if(*suffix==L'{') {
            auto* end=wcschr(suffix,L'}');
            if(!end || end-suffix!=37) return false;
            suffix=end+1;
        }
        while(*suffix>=L'0' && *suffix<=L'9') ++suffix;
        if(*suffix==L'\\' || !*suffix) {ram=true;return true;}
    }
    n=GetFinalPathNameByHandleW(file.h,actual,32768,FILE_NAME_NORMALIZED|VOLUME_NAME_GUID);
    if(!n || n>=32768 || _wcsnicmp(actual,L"\\\\?\\Volume{",11)!=0) return false;
    wchar_t* end=wcschr(actual,L'}');
    if(!end || end[1]!=L'\\') return false;
    end[1]=0;
    Device volume(CreateFileW(actual,GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,
                               OPEN_EXISTING,0,nullptr));
    if(!volume.valid() || !queryExtents(volume.h,index)) return false;
    // A VHD or pool may reside on another disk. A single extent alone does not
    // identify the physical backing media of such a source.
    Device disk(CreateFileW(devicePath(index).c_str(),0,FILE_SHARE_READ|FILE_SHARE_WRITE,
                            nullptr,OPEN_EXISTING,0,nullptr));
    STORAGE_PROPERTY_QUERY q{};
    q.PropertyId=StorageDeviceProperty;
    q.QueryType=PropertyStandardQuery;
    alignas(STORAGE_DEVICE_DESCRIPTOR) BYTE data[4096]{};
    DWORD bytes=0;
    if(!disk.valid() || !DeviceIoControl(disk.h,IOCTL_STORAGE_QUERY_PROPERTY,&q,sizeof(q),
        data,sizeof(data),&bytes,nullptr) || bytes<offsetof(STORAGE_DEVICE_DESCRIPTOR,RawDeviceProperties))
        return false;
    const auto t=reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(data)->BusType;
    return supportedBus(t) || t==BusTypeUsb || t==BusTypeSd || t==BusTypeMmc;
}
bool QuickDiskSupported(const DiskInfo& d) {
    if(!internalTarget(d)) return false;
    Device h(CreateFileW(devicePath(d.index).c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,
                         nullptr,OPEN_EXISTING,0,nullptr));
    DiskInfo now;
    return h.valid() && currentDisk(h.h,d,now) && layoutMatches(d,now) && isWritable(h.h);
}

struct QuickDiskWriter::Impl {
    DiskInfo frozen,created;
    Device bound;
    std::vector<Device> locks;
    std::vector<std::unique_ptr<Script>> scripts;
    std::vector<PartScriptStep> steps;
    QuickLetters letters;
    PartInitPlan plan;
    std::wstring folder,tool;
    bool ready=false,erased=false;
    bool live(DiskInfo& current) const {
        if(!IsWinPE() || !bound.valid() || !currentDisk(bound.h,frozen,current)) return false;
        Device fresh(CreateFileW(devicePath(frozen.index).c_str(),GENERIC_READ,
                                  FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr));
        DiskInfo named;
        return fresh.valid() && currentDisk(fresh.h,frozen,named) && layoutMatches(current,named);
    }
    bool prefixes(const DiskInfo& d,size_t count) const {
        if(!count) return d.parts.empty();
        const bool gpt=plan.scheme==DiskScheme::Gpt;
        if(d.style!=(gpt?PartitionStyle::GPT:PartitionStyle::MBR) || count>d.parts.size()) return false;
        for(size_t i=0;i<count;++i) {
            const auto& p=d.parts[i];
            if(!p.offsetBytes || (!p.isMsr && !p.partNumber) || p.isRecovery || !p.sizeBytes ||
               (gpt?p.guid.empty():!p.mbrSignature)) return false;
            if(gpt && i==0) {
                if(!p.isEsp || p.sizeBytes!=(300ull<<20)) return false;
            } else if(gpt && i==1) {
                if(!p.isMsr || p.sizeBytes!=(16ull<<20)) return false;
            } else if(p.isMsr || p.isEsp || (i==(gpt?2u:0u) && p.sizeBytes!=(plan.systemGb<<30))) return false;
        }
        return true;
    }
};
QuickDiskWriter::QuickDiskWriter():p_(new Impl){}
QuickDiskWriter::~QuickDiskWriter()=default;
QuickLetters QuickDiskWriter::letters() const {return p_->letters;}
bool QuickDiskWriter::check(const DiskInfo& current) const {
    DiskInfo device;
    return p_->erased && !p_->created.parts.empty() && p_->live(device) &&
        layoutMatches(device,p_->created) && layoutMatches(device,current) &&
        diskMatches(current,device) && p_->prefixes(device,device.parts.size());
}

bool QuickDiskWriter::bind(const DiskInfo& d,const PartInitPlan& plan,std::wstring& why) {
    auto& s=*p_;
    if(!internalTarget(d) || s.bound.valid() || plan.diskIndex!=d.index || d.serial!=plan.diskSerial ||
       plan.allowMissingSerial || d.sizeBytes!=plan.diskSizeBytes || d.model!=plan.diskModel ||
       d.locator!=plan.diskLocator || plan.espMb!=300 || plan.msrMb!=16 ||
       plan.systemGb>d.sizeBytes/(1ull<<30) || !ValidatePartInitPlan(plan,d.sizeBytes,why)) return false;
    s.frozen=d;s.plan=plan;
    s.bound.h=CreateFileW(devicePath(d.index).c_str(),GENERIC_READ|GENERIC_WRITE,
                         FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);
    DiskInfo current;
    if(!s.live(current) || !layoutMatches(d,current) || !isWritable(s.bound.h)) {
        why=Tr(L"硬盘已变化、离线或无法写入，请重新选择。");return false;
    }
    wchar_t temp[MAX_PATH]{};
    const DWORD n=GetTempPathW(MAX_PATH,temp);
    s.tool=SysToolPath(L"diskpart.exe");
    uint32_t tempDisk=0;
    bool ram=false;
    if(!n || n+64>=MAX_PATH || !QuickSourceDisk(temp,tempDisk,ram) || (!ram && tempDisk==d.index) ||
       !plainTool(s.tool)) {
        why=Tr(L"PE 缺少分区工具或安全的临时目录，请更换 PE。");return false;
    }
    s.folder=temp;
    const bool gpt=plan.scheme==DiskScheme::Gpt;
    const auto root=BootAssetDirFor(AppDir())+L"\\bootfiles\\";
    auto asset=[&](const wchar_t* file,DWORD size){
        WIN32_FILE_ATTRIBUTE_DATA info{};
        const auto path=root+file;
        uint32_t physical=0;
        bool memory=false;
        return plainTool(path) && GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&info) &&
            !info.nFileSizeHigh && info.nFileSizeLow>=size &&
            QuickSourceDisk(path,physical,memory) && (memory || physical!=d.index);
    };
    if(!asset(gpt?L"bcd\\uefi.bcd":L"bcd\\bios.bcd",4096)) {
        why=Tr(L"启动模板缺失或位置不安全，请检查 EXE 和 PE 的可用空间。");return false;
    }
    if(!gpt) {
        if(!asset(L"mbr-boot-code.bin",440) || !asset(L"ntfs-boot-code.bin",426) ||
           !asset(L"ntfs-boot-cont.bin",4096)) {
            why=Tr(L"缺少 MBR 启动文件，请检查 EXE 和 PE 的可用空间。");return false;
        }
        DISK_GEOMETRY geometry{};
        DWORD bytes=0;
        if(!DeviceIoControl(s.bound.h,IOCTL_DISK_GET_DRIVE_GEOMETRY,nullptr,0,&geometry,
             sizeof(geometry),&bytes,nullptr) || bytes<sizeof(geometry) || geometry.BytesPerSector!=512) {
            why=Tr(L"此硬盘不支持传统 BIOS 方案，请使用 UEFI 方式启动 PE。");return false;
        }
    }
    DWORD mask=GetLogicalDrives();
    if(!mask) return false;
    auto take=[&]()->wchar_t {
        for(wchar_t c=L'D';c<=L'Z';++c) if(!(mask&(1u<<(c-L'A')))) {
            mask|=1u<<(c-L'A');return c;
        }
        return 0;
    };
    s.letters.system=take();
    if(gpt) s.letters.esp=take();
    if(plan.createData) s.letters.data=take();
    if(!s.letters.system || (gpt && !s.letters.esp) || (plan.createData && !s.letters.data)) {
        why=Tr(L"没有足够的空闲盘符可分配");return false;
    }
    s.steps=BuildDiskpartSteps(gpt,d.index,300,16,plan.systemGb,plan.createData,
                                s.letters.esp,s.letters.system,s.letters.data);
    if(s.steps.size()<3 || s.steps.front().stage!="partinit-clean") return false;
    // The destructive step uses the verified volume locks and device handle, never a disk number script.
    s.steps.erase(s.steps.begin());
    for(const auto& step:s.steps) {
        auto script=std::make_unique<Script>();
        if(step.script.find("clean")!=std::string::npos || !script->prepare(s.folder,step.script)) {
            why=Tr(L"无法安全保存分区计划，请检查 PE 临时目录。");return false;
        }
        s.scripts.push_back(std::move(script));
    }
    for(const auto& part:d.parts) {
        if(part.volumeName.empty()) continue;
        auto name=part.volumeName;
        if(name.back()==L'\\') name.pop_back();
        Device volume(CreateFileW(name.c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,
                                   nullptr,OPEN_EXISTING,0,nullptr));
        DWORD nBytes=0;
        uint32_t actual=0;uint64_t offset=0;
        if(!volume.valid() || !queryExtents(volume.h,actual,&offset) || actual!=d.index ||
           offset!=part.offsetBytes || !DeviceIoControl(volume.h,FSCTL_LOCK_VOLUME,nullptr,0,
                                      nullptr,0,&nBytes,nullptr)) {
            why=Tr(L"无法独占硬盘上的分区。请关闭占用它的程序，检查加密状态后重试。");
            return false;
        }
        s.locks.push_back(std::move(volume));
    }
    s.ready=true;
    return true;
}
bool QuickDiskWriter::erase(std::wstring& why) {
    auto& s=*p_;
    DiskInfo current;
    if(!s.ready || s.erased || !s.live(current) || !layoutMatches(s.frozen,current) ||
       !isWritable(s.bound.h)) {
        why=Tr(L"最终核对时硬盘发生变化，已停止。");return false;
    }
    s.ready=false;
    DWORD n=0;
    for(const auto& v:s.locks)
        if(!DeviceIoControl(v.h,FSCTL_DISMOUNT_VOLUME,nullptr,0,nullptr,0,&n,nullptr)) {
            why=Tr(L"无法安全卸载分区，已停止。");return false;
        }
    if(current.style!=PartitionStyle::Unknown &&
       !DeviceIoControl(s.bound.h,IOCTL_DISK_DELETE_DRIVE_LAYOUT,nullptr,0,nullptr,0,&n,nullptr)) {
        why=Tr(L"清除旧分区表失败。请检查硬盘当前状态，切勿直接重试。");return false;
    }
    s.locks.clear();
    DeviceIoControl(s.bound.h,IOCTL_DISK_UPDATE_PROPERTIES,nullptr,0,nullptr,0,&n,nullptr);
    s.erased=true;
    if(!s.live(current) || !current.parts.empty()) {
        why=Tr(L"未能确认旧分区已经清除，已停止创建分区。");return false;
    }
    return true;
}
bool QuickDiskWriter::create(const std::function<bool(int,const std::string&)>& report,std::wstring& why) {
    auto& s=*p_;
    if(!s.erased || s.steps.empty() || s.steps.size()!=s.scripts.size()) return false;
    DiskInfo prior;
    if(!s.live(prior) || !prior.parts.empty()) return false;
    size_t expected=0;
    const bool gpt=s.plan.scheme==DiskScheme::Gpt;
    for(size_t i=0;i<s.steps.size();++i) {
        const auto& step=s.steps[i];
        if(!report(int(i*90/s.steps.size()),step.stage)) return false;
        DiskInfo before;
        if(!s.live(before) || !layoutMatches(before,prior) || !isWritable(s.bound.h) ||
            !s.prefixes(before,expected)) {
            why=Tr(L"分区过程中硬盘或分区表发生变化，已停止。");return false;
        }
        if(i==0 && before.style==(gpt?PartitionStyle::GPT:PartitionStyle::MBR)) continue;
        auto& script=*s.scripts[i];
        Device recheck(CreateFileW(script.path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                                    FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
        BY_HANDLE_FILE_INFORMATION b{};
        if(!recheck.valid() || !GetFileInformationByHandle(recheck.h,&b) || !sameFile(script.identity,b)) {
            why=Tr(L"分区计划发生变化，已停止。");return false;
        }
        std::string log;
        const int rc=RunProcess(s.tool,L"/s \""+script.path+L"\"",log);
        LogInfo("quick "+step.stage+" rc="+std::to_string(rc)+"\n"+log);
        if(rc!=0) {
            why=Tr(L"创建分区失败，硬盘可能已经清空。请打开日志查看详情。");return false;
        }
        if(i>0) ++expected;
        DiskInfo after;
        if(!s.live(after) || after.style!=(gpt?PartitionStyle::GPT:PartitionStyle::MBR) ||
           after.parts.size()!=expected || !s.prefixes(after,expected)) {
            why=Tr(L"新建分区与方案不一致，已停止安装。");return false;
        }
        if(i>0) {
            auto prefix=after;
            prefix.parts.pop_back();
            // An empty MBR may receive its signature when the first partition is created.
            if(!gpt && expected==1 && before.tableId==L"0" && !prefix.tableId.empty() &&
               prefix.tableId!=L"0") before.tableId=prefix.tableId;
            if(!layoutMatches(before,prefix)) {
                why=Tr(L"已有分区信息发生变化，已停止。");return false;
            }
        }
        prior=std::move(after);
    }
    if(!gpt) {
        std::string log;
        DiskInfo current;
        if(!report(95,"partinit-bootsect") || !s.live(current) || !layoutMatches(prior,current) ||
           current.parts.empty() || !mappedTo(std::wstring(L"\\\\.\\")+s.letters.system+L":",
               current.index,current.parts.front().offsetBytes) ||
           !EnsureDiskMbrCode(s.frozen.index,BootAssetDirFor(AppDir()),log)) {
            LogWarn("quick: MBR not verified "+log);
            why=Tr(L"写入 MBR 启动代码失败，已停止安装。");return false;
        }
    }
    s.created=prior;
    s.scripts.clear();
    return true;
}
} // namespace seedrecover
