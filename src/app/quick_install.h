#pragma once

#include "quick_plan.h"
#include "ops_iso.h"
#include "staged_identity.h"
#include "wim/wim.h"
#include <memory>

namespace seedrecover::quick {
// Return false from a notice to stop at a safe boundary.
using Notice=std::function<bool(int,const std::wstring&)>;
struct Iso {
    std::wstring path;
    IsoImageCandidate entry;
    ExistingPathIdentity identity;
    uint64_t modified=0;
};
struct Staging {
    virtual ~Staging()=default;
};
struct Prepared {
    Iso iso;
    ExistingPathIdentity file;
    std::shared_ptr<Staging> owner;
    std::vector<ImageDesc> editions;
    bool uefi=false;
};
struct Choice {
    DiskInfo disk;
    PartitionInfo target;
    Layout plan;
    bool healthWarning=false;
};
struct Request {
    std::shared_ptr<const Prepared> media;
    int edition=-1;
    Choice target;
    bool confirmed=false;
};
struct Session {
    std::vector<Iso> found;
    std::shared_ptr<Prepared> prepared;
    std::vector<Choice> targets;
    int iso=-1,edition=-1,disk=-1;
    bool hasIso() const {return iso>=0 && size_t(iso)<found.size();}
    bool ready() const {
        return hasIso() && prepared && prepared->iso.path==found[iso].path &&
            prepared->iso.entry.firstEntryPath==found[iso].entry.firstEntryPath &&
            edition>=0 && size_t(edition)<prepared->editions.size();
    }
    bool selected() const {return ready() && disk>=0 && size_t(disk)<targets.size() && targets[disk].plan.valid;}
    Request snapshot() const {
        if(!selected()) return {};
        return Request{prepared,edition,targets[disk],false};
    }
    bool unchanged(const Request& frozen) const {
        if(!selected() || prepared!=frozen.media || edition!=frozen.edition) return false;
        const auto& t=targets[disk];
        return sameDevice(frozen.target.disk,t.disk) && sameLayout(frozen.target.disk,t.disk) &&
            t.target.partNumber==frozen.target.target.partNumber &&
            t.target.offsetBytes==frozen.target.target.offsetBytes &&
            t.target.sizeBytes==frozen.target.target.sizeBytes &&
            t.target.guid==frozen.target.target.guid &&
            t.target.mbrSignature==frozen.target.target.mbrSignature &&
            t.target.volumeName==frozen.target.target.volumeName &&
            t.target.letter==frozen.target.target.letter &&
            samePlan(frozen.target.plan,t.plan) && frozen.target.healthWarning==t.healthWarning;
    }
    void resetTarget() {targets.clear();disk=-1;}
    void resetImage() {resetTarget(); prepared.reset();edition=-1;}
};
bool inspect(const std::wstring& path,std::vector<Iso>& images,std::wstring& why);
std::vector<Iso> discover(const std::vector<std::wstring>& roots,const Notice& notice,bool& limited);
std::vector<std::wstring> localRoots();
bool readInstallFile(const Iso& source,Prepared& media,const Notice& progress,std::wstring& why);
bool mediaBootCompatible(const Prepared& media,const ImageDesc& edition);
bool prepare(const Iso& source,Prepared& media,const Notice& notice,std::wstring& why);
bool candidates(const Prepared& media,int edition,std::vector<Choice>& out,std::wstring& why);
void RunQuickInstall(const Request& request,const Notice& notice,Outcome& outcome);
} // namespace seedrecover::quick
