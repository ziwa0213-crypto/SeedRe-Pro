#pragma once
#include "disk.h"
#include "partinit.h"
#include <functional>
#include <memory>

namespace seedrecover {
// Only used for a manually selected, confirmed physical disk in Windows PE.
// Ordinary new-disk initialization still requires an empty disk.
struct QuickLetters {
    wchar_t esp=0,system=0,data=0;
};
bool QuickDiskSupported(const DiskInfo& disk);
bool QuickSourceDisk(const std::wstring& path,uint32_t& index,bool& ram);
class QuickDiskWriter {
    struct Impl;
    std::unique_ptr<Impl> p_;
public:
    QuickDiskWriter();
    ~QuickDiskWriter();
    bool bind(const DiskInfo& frozen,const PartInitPlan& plan,std::wstring& why);
    bool erase(std::wstring& why);
    bool create(const std::function<bool(int,const std::string&)>& report,std::wstring& why);
    bool check(const DiskInfo& current) const;
    QuickLetters letters() const;
};
} // namespace seedrecover
