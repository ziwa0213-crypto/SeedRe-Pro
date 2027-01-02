#pragma once
// Shared by the PE coordinator and its isolated safety tests. No disk I/O here.
#include "disk/partinit.h"
#include "restore_plan.h"
#include <algorithm>
#include <cwctype>
#include <functional>
#include <string>
#include <vector>

namespace seedrecover::quick {
constexpr uint64_t GiB = 1ull << 30;
constexpr uint64_t MiB = 1ull << 20;
struct Environment {
    bool pe=false, known=false;
    std::vector<uint32_t> protectedDisks;
    std::vector<DiskInfo> disks;
};

inline std::wstring serialKey(std::wstring s) {
    while(!s.empty() && iswspace(s.back())) s.pop_back();
    const auto first=s.find_first_not_of(L" \t\r\n");
    if(first==std::wstring::npos) return {};
    s.erase(0,first);
    for(auto& c:s) if(c>=L'a' && c<=L'z') c-=L'a'-L'A';
    return s;
}
inline bool serialKnown(const std::wstring& key) {
    if(key.size()<4 || key.find_first_not_of(L"0- _.")==std::wstring::npos ||
       key.find_first_not_of(L"F- _.")==std::wstring::npos) return false;
    for(const auto* bad:{L"NONE",L"NULL",L"UNKNOWN",L"INVALID",L"DEFAULT STRING",
        L"TO BE FILLED BY O.E.M.",L"NOT SPECIFIED",L"NOT AVAILABLE",L"NO SERIAL",
        L"0123456789",L"123456789",L"1234567890",L"SERIAL NUMBER"})
        if(key==bad) return false;
    return true;
}
inline bool eligible(const DiskInfo& d,const Environment& e) {
    const auto key=serialKey(d.serial);
    if(!e.pe || !e.known || e.protectedDisks.empty() || d.isUsb || d.isRemovable ||
       !serialKnown(key) || d.model.empty() || d.sizeBytes==0 ||
       std::find(e.protectedDisks.begin(),e.protectedDisks.end(),d.index)!=e.protectedDisks.end())
        return false;
    int n=0;
    for(const auto& other:e.disks) if(serialKey(other.serial)==key) ++n;
    if(n!=1) return false;
    for(const auto& p:d.parts) if(p.diskIndex!=d.index) return false;
    return true;
}
inline bool sameLayout(const DiskInfo& frozen,const DiskInfo& now) {
    if(frozen.style!=now.style || frozen.parts.size()!=now.parts.size() ||
       frozen.tableId!=now.tableId) return false;
    for(size_t i=0;i<frozen.parts.size();++i) {
        const auto& a=frozen.parts[i];
        const auto& b=now.parts[i];
        if(a.partNumber!=b.partNumber || a.diskIndex!=b.diskIndex ||
           a.offsetBytes!=b.offsetBytes || a.sizeBytes!=b.sizeBytes || a.guid!=b.guid ||
           a.mbrSignature!=b.mbrSignature || a.volumeName!=b.volumeName || a.letter!=b.letter ||
           a.fs!=b.fs || a.label!=b.label || a.isEsp!=b.isEsp || a.isMsr!=b.isMsr ||
           a.isRecovery!=b.isRecovery || a.isSystem!=b.isSystem) return false;
    }
    return true;
}
inline bool sameDevice(const DiskInfo& frozen,const DiskInfo& now) {
    return frozen.index==now.index && frozen.model==now.model &&
        frozen.locator==now.locator && frozen.sizeBytes==now.sizeBytes &&
        frozen.busType==now.busType && serialKnown(serialKey(frozen.serial)) &&
        serialKey(frozen.serial)==serialKey(now.serial) && !now.isUsb && !now.isRemovable;
}
inline bool matches(const DiskInfo& frozen,const Environment& now,bool originalLayout) {
    if(!eligible(frozen,now)) return false;
    unsigned found=0;
    for(const auto& d:now.disks) if(d.index==frozen.index) {
        if(!eligible(d,now) || !sameDevice(frozen,d) || (originalLayout && !sameLayout(frozen,d)))
            return false;
        ++found;
    }
    return found==1;
}
inline bool eligibleTarget(const DiskInfo& d,const PartitionInfo& p,const Environment& e,
                           bool uefi,uint64_t requiredBytes) {
    if(!eligible(d,e) || p.diskIndex!=d.index || p.partNumber==0 ||
       p.letter.size()!=1 || p.volumeName.empty() || p.offsetBytes==0 ||
       p.sizeBytes<requiredBytes || p.offsetBytes>d.sizeBytes ||
       p.sizeBytes>d.sizeBytes-p.offsetBytes || p.isEsp || p.isMsr ||
       p.isRecovery || _wcsicmp(p.fs.c_str(),L"NTFS")!=0 ||
       d.style!=(uefi?PartitionStyle::GPT:PartitionStyle::MBR)) return false;
    if((d.style==PartitionStyle::GPT &&
        (p.guid.empty() || _wcsicmp(p.guid.c_str(),L"00000000-0000-0000-0000-000000000000")==0)) ||
       (d.style==PartitionStyle::MBR && p.mbrSignature==0)) return false;
    unsigned samePart=0,sameVolume=0,sameLetter=0;
    for(const auto& disk:e.disks) {
        for(const auto& other:disk.parts) {
            if(disk.index==d.index && other.partNumber==p.partNumber) ++samePart;
            if(_wcsicmp(other.volumeName.c_str(),p.volumeName.c_str())==0) ++sameVolume;
            if(other.letter.size()==1 && towupper(other.letter[0])==towupper(p.letter[0])) ++sameLetter;
        }
    }
    return samePart==1 && sameVolume==1 && sameLetter==1;
}
inline bool matchesTarget(const DiskInfo& frozenDisk,const PartitionInfo& frozenPart,
                          const Environment& now,bool uefi,uint64_t requiredBytes) {
    if(!eligibleTarget(frozenDisk,frozenPart,now,uefi,requiredBytes)) return false;
    unsigned found=0;
    for(const auto& disk:now.disks) {
        if(disk.index!=frozenDisk.index) continue;
        if(!sameDevice(frozenDisk,disk) || !sameLayout(frozenDisk,disk)) return false;
        for(const auto& part:disk.parts) {
            if(part.partNumber!=frozenPart.partNumber) continue;
            if(part.volumeName!=frozenPart.volumeName || part.letter!=frozenPart.letter ||
               part.offsetBytes!=frozenPart.offsetBytes || part.sizeBytes!=frozenPart.sizeBytes ||
               part.guid!=frozenPart.guid || part.mbrSignature!=frozenPart.mbrSignature) return false;
            ++found;
        }
    }
    return found==1;
}
inline bool sameTargetLocation(const DiskInfo& frozenDisk,const PartitionInfo& frozenPart,
                               const std::vector<DiskInfo>& disks) {
    unsigned found=0;
    for(const auto& disk:disks) {
        if(disk.index!=frozenDisk.index || !sameDevice(frozenDisk,disk)) continue;
        for(const auto& part:disk.parts) {
            if(part.partNumber!=frozenPart.partNumber) continue;
            if(part.offsetBytes!=frozenPart.offsetBytes || part.sizeBytes!=frozenPart.sizeBytes ||
               part.guid!=frozenPart.guid || part.mbrSignature!=frozenPart.mbrSignature ||
               part.letter!=frozenPart.letter) return false;
            ++found;
        }
    }
    return found==1;
}
struct Layout {
    bool valid=false;
    DiskScheme scheme=DiskScheme::Gpt;
    uint64_t systemGb=0;
    bool data=false;
};
inline Layout layout(const DiskInfo& d,bool uefi,uint64_t expanded) {
    Layout a;
    if(!expanded || expanded>d.sizeBytes || expanded>(1ull<<60) ||
       (!uefi && d.sizeBytes>2ull*1024*GiB)) return a;
    a.scheme=uefi?DiskScheme::Gpt:DiskScheme::Mbr;
    // Allow for partition alignment, metadata and setup. On compact disks give
    // all remaining space to Windows instead of making a tiny data partition.
    const uint64_t reserve=(uefi?316:0)*MiB+16*MiB;
    if(d.sizeBytes<=reserve) return a;
    const uint64_t usable=(d.sizeBytes-reserve)/GiB;
    const uint64_t minimum=(std::max<uint64_t>)(60,(expanded+expanded/10+2*GiB+GiB-1)/GiB);
    if(usable<minimum) return a;
    const uint64_t want=(std::max<uint64_t>)(100,minimum);
    a.data=usable>=want+5;
    a.systemGb=a.data?want:usable;
    a.valid=true;
    return a;
}
inline bool samePlan(const Layout& a,const Layout& b) {
    return a.valid && b.valid && a.systemGb==b.systemGb && a.data==b.data && a.scheme==b.scheme;
}
// Identify only the system partition we just created. Never rely on list order,
// a volume label, or guessing which of two newly created partitions is Windows.
inline bool createdSystem(const DiskInfo& d,const Layout& plan,wchar_t systemLetter,
                          wchar_t espLetter,wchar_t dataLetter,PartitionInfo& out) {
    out={};
    const bool gpt=plan.scheme==DiskScheme::Gpt;
    if(!plan.valid || !systemLetter || d.style!=(gpt?PartitionStyle::GPT:PartitionStyle::MBR) ||
       d.parts.size()!=(gpt?3u:1u)+(plan.data?1u:0u)) return false;
    bool system=false,esp=false,msr=false,data=false;
    uint64_t last=0;
    for(const auto& p:d.parts) {
        if(p.diskIndex!=d.index || (!p.isMsr && !p.partNumber) || !p.sizeBytes || !p.offsetBytes ||
           p.offsetBytes<last || p.offsetBytes>d.sizeBytes || p.sizeBytes>d.sizeBytes-p.offsetBytes ||
           p.isSystem || p.isRecovery || (gpt?p.guid.empty():p.mbrSignature==0)) return false;
        if((gpt && p.guid==L"00000000-0000-0000-0000-000000000000") ||
           (!gpt && p.mbrSignature!=d.parts.front().mbrSignature)) return false;
        for(const auto& other:d.parts) {
            if(&other==&p) break;
            if((p.partNumber && p.partNumber==other.partNumber) ||
               (gpt && _wcsicmp(p.guid.c_str(),other.guid.c_str())==0) ||
               (!p.volumeName.empty() && _wcsicmp(p.volumeName.c_str(),other.volumeName.c_str())==0))
                return false;
        }
        last=p.offsetBytes+p.sizeBytes;
        if(p.isMsr) {
            if(!gpt || msr || !esp || system || p.isEsp || !p.letter.empty() || p.sizeBytes!=16*MiB) return false;
            msr=true;continue;
        }
        if(p.letter.size()!=1 || p.volumeName.empty()) return false;
        if(p.isEsp) {
            if(!gpt || esp || system || p.letter[0]!=espLetter || p.sizeBytes!=300*MiB ||
               _wcsicmp(p.fs.c_str(),L"FAT32")!=0) return false;
            esp=true;continue;
        }
        if(_wcsicmp(p.fs.c_str(),L"NTFS")!=0) return false;
        if(p.letter[0]==systemLetter) {
            if(system || data || (gpt && (!msr || !esp)) || p.sizeBytes!=plan.systemGb*GiB ||
               _wcsicmp(p.label.c_str(),L"Windows")!=0) return false;
            out=p;system=true;
        } else if(p.letter[0]==dataLetter) {
            if(!plan.data || data || !system || d.sizeBytes-last>GiB || p.sizeBytes<4*GiB ||
               _wcsicmp(p.label.c_str(),L"Data")!=0) return false;
            data=true;
        } else return false;
    }
    return system && data==plan.data && esp==gpt && msr==gpt;
}

struct Outcome {
    bool touched=false, filesApplied=false, success=false, cancelled=false;
    std::wstring reason;
};
struct Steps {
    std::function<bool()> preflight,revalidate,erase,create,readBack;
    std::function<int()> apply;
    std::function<bool()> cancelled;
};
// Only the caller can grant consent, and only for its immutable request.
// Mark the first attempted write conservatively even on an ambiguous return.
inline void execute(bool confirmed,const Steps& s,Outcome& out) {
    out={};
    const auto stop=[&] {out.cancelled=s.cancelled(); return out.cancelled;};
    if(!confirmed || stop() || !s.preflight() || stop() || !s.revalidate() || stop()) return;
    out.touched=true;
    if(!s.erase() || stop() || !s.create() || stop() || !s.readBack() || stop()) return;
    const int result=s.apply();
    out.success=result==0;
    out.filesApplied=out.success || RestoreFilesApplied(result);
    if(!out.success) out.cancelled=s.cancelled() || result==6;
}
} // namespace seedrecover::quick
