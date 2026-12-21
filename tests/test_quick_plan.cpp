#include "tiny_test.h"
#include "app/quick_plan.h"
#include "gui/wizard.h"
using namespace seedrecover;
namespace q=seedrecover::quick;
namespace {
DiskInfo testDisk(uint32_t index,const wchar_t* serial) {
    DiskInfo d;
    d.index=index; d.serial=serial; d.model=L"Sample SSD"; d.locator=L"port-1";
    d.sizeBytes=512ull<<30; d.style=PartitionStyle::GPT;
    PartitionInfo p;
    p.diskIndex=index; p.offsetBytes=1u<<20; p.sizeBytes=100ull<<30; p.partNumber=1;
    p.letter=L"C"; p.guid=L"abc"; p.volumeName=L"Volume-C"; p.fs=L"NTFS";
    d.parts.push_back(p);
    return d;
}
}
TEST(quick_not_a_restore_shortcut) {
    wizard::State f;
    f.partition=true;
    f.open(wizard::Task::Quick);
    CHECK(!f.acceptDrop());
    CHECK(!f.partition);
    CHECK(!f.canNext());
    f.file=true;CHECK(f.next());
    CHECK(!f.canNext());
    f.partition=true;CHECK(f.next());
    CHECK(!f.canRun()); f.checked=true;
    CHECK(f.canRun());f.advanced();
    CHECK(f.page==wizard::Page::Review);
    CHECK(f.back());CHECK(f.next());CHECK(!f.canRun());
}
TEST(quick_disk_guard_rejects_same_device_and_ambiguous_identity) {
    auto d=testDisk(0,L"AB-123456");
    auto second=testDisk(1,L"XY654321");
    q::Environment e{true,true,{1,3},{d,second}};
    CHECK(q::eligible(d,e));
    CHECK(!q::eligible(second,e));
    e.pe=false; CHECK(!q::eligible(d,e)); e.pe=true;
    e.known=false; CHECK(!q::eligible(d,e)); e.known=true;
    e.protectedDisks.push_back(0);
    CHECK(!q::eligible(d,e));e.protectedDisks.pop_back();
    e.disks[1].serial=L" ab-123456  ";CHECK(!q::eligible(d,e));e.disks[1]=second;
    e.disks[0].parts[0].isSystem=true; CHECK(!q::eligible(e.disks[0],e));
    e.disks[0]=d;e.disks[0].isUsb=true;CHECK(!q::eligible(e.disks[0],e));
    e.disks[0]=d;e.disks[0].isRemovable=true;CHECK(!q::eligible(e.disks[0],e));
    for(auto placeholder:{L"",L" ",L"?",L"0",L"0000000000",L"UNKNOWN",L"To be filled by O.E.M.",L"None"}) {
        e.disks[0]=testDisk(0,placeholder);
        CHECK(!q::eligible(e.disks[0],e));
    }
    e.disks[0]=d;
    CHECK(q::matches(d,e,true));
    e.disks[0].parts[0].sizeBytes--;CHECK(!q::matches(d,e,true));
    e.disks[0]=d;e.disks[0].parts[0].guid=L"changed"; CHECK(!q::matches(d,e,true));
    e.disks[0]=d;e.disks[0].parts[0].letter=L"F"; CHECK(!q::matches(d,e,true));
    e.disks[0]=d;e.disks[0].parts.clear();
    CHECK(!q::matches(d,e,true)); CHECK(q::matches(d,e,false));
    e.disks[0].index=4;CHECK(!q::matches(d,e,false));
}
TEST(quick_automatic_layout_and_no_guessing) {
    auto d=testDisk(0,L"AB-123456");
    auto a=q::layout(d,true,22ull<<30);
    CHECK(a.valid && a.scheme==DiskScheme::Gpt && a.systemGb==100 && a.data);
    auto b=q::layout(d,false,22ull<<30);
    CHECK(b.valid && b.scheme==DiskScheme::Mbr && b.systemGb==100 && b.data);
    d.sizeBytes=86ull<<30;
    b=q::layout(d,true,22ull<<30);
    CHECK(b.valid && b.systemGb>=80 && !b.data);
    CHECK(!q::layout(d,true,85ull<<30).valid);
    CHECK(!q::layout(d,true,~0ull).valid);
    CHECK(!q::layout(d,true,0).valid);
    d.sizeBytes=3ull<<40;
    CHECK(!q::layout(d,false,22ull<<30).valid);
    CHECK(q::layout(d,true,22ull<<30).valid);
    d.sizeBytes=24ull<<30;
    CHECK(!q::layout(d,true,15ull<<30).valid);
}
TEST(quick_execute_order_and_irreversible_boundary) {
    for(int fail=0;fail<=9;++fail) {
        int seq=0;
        std::string other="kept",iso="iso",target="old",image="checked";
        q::Outcome out;
        q::Steps steps;
        steps.preflight=[&] { ++seq;return fail!=1 && image=="checked"; };
        steps.revalidate=[&] { ++seq;return fail!=2; };
        steps.erase=[&] { ++seq;target="empty";return fail!=3; };
        steps.create=[&] { ++seq;target="new partitions";return fail!=4; };
        steps.readBack=[&] { ++seq;return fail!=5; };
        steps.apply=[&] { ++seq;target="new files";return fail==6 ? 7 : fail==7 ? 1:0; };
        steps.cancelled=[&] {return (fail==8 && seq==2) || (fail==9 && seq==3);};
        q::execute(fail!=0,steps,out);
        CHECK(other=="kept" && iso=="iso");
        if(fail<3 || fail==8) {
            CHECK(!out.touched && !out.success && target=="old");
            CHECK(seq==(fail==8?2:fail));
        } else {
            CHECK(out.touched && !out.success);
            if(fail==3 || fail==9) CHECK(target=="empty");
            if(fail==4 || fail==5) CHECK(target=="new partitions");
            if(fail==6 || fail==7) CHECK(target=="new files");
            CHECK(out.filesApplied==(fail==6));
        }
    }
    std::string target="old";
    q::Steps s;
    q::Outcome out;
    s.preflight=[] {return true;}; s.revalidate=[] {return true;};
    s.erase=[&] {target.clear();return true;};
    s.create=[&] {target="new";return true;};
    s.readBack=[&] {return target=="new";};
    s.apply=[&] {target="Windows";return 0;};
    s.cancelled=[] {return false;};
    q::execute(true,s,out);
    CHECK(out.touched && out.success && out.filesApplied && target=="Windows");
}

TEST(quick_readback_rejects_stale_or_ambiguous_layout) {
    auto d=testDisk(2,L"FIXTURE-002");
    d.parts.clear();
    auto make=[&](const wchar_t* letter,const wchar_t* label,uint64_t size) {
        PartitionInfo p;
        p.diskIndex=d.index;p.partNumber=unsigned(d.parts.size()+1);
        p.offsetBytes=d.parts.empty()?q::MiB:d.parts.back().offsetBytes+d.parts.back().sizeBytes;
        p.sizeBytes=size;p.letter=letter;p.label=label;
        p.fs=L"NTFS";p.guid=L"guid-"+std::to_wstring(p.partNumber);
        p.volumeName=L"volume-"+p.letter;
        d.parts.push_back(p);
    };
    make(L"J",L"ESP",300*q::MiB);d.parts[0].isEsp=true;d.parts[0].fs=L"FAT32";
    make(L"",L"",16*q::MiB);d.parts[1].isMsr=true;
    make(L"K",L"Windows",100*q::GiB);
    make(L"L",L"Data",411*q::GiB);
    const auto plan=q::layout(d,true,25*q::GiB);
    PartitionInfo p;
    auto read=[&](const DiskInfo& cur){return q::createdSystem(cur,plan,L'K',L'J',L'L',p);};
    CHECK(read(d) && p.partNumber==3 && p.letter==L"K");
    auto reserved=d;
    reserved.parts[1].partNumber=0;CHECK(read(reserved));
    reserved.parts[1].letter=L"Z";CHECK(!read(reserved));
    auto dupe=d;
    dupe.parts[2].guid=dupe.parts[0].guid;CHECK(!read(dupe));
    dupe=d;dupe.parts[2].volumeName=dupe.parts[0].volumeName;CHECK(!read(dupe));
    dupe=d;dupe.parts[3].partNumber=dupe.parts[2].partNumber;CHECK(!read(dupe));
    dupe=d;dupe.parts[3].sizeBytes=q::GiB;CHECK(!read(dupe));
    for(size_t i=0;i<d.parts.size();++i) {
        auto bad=d;bad.parts[i].guid.clear();CHECK(!read(bad));
        bad=d;bad.parts[i].isSystem=true;CHECK(!read(bad));
        bad=d;bad.parts[i].offsetBytes=0;CHECK(!read(bad));
        bad=d;bad.parts[i].diskIndex=0;CHECK(!read(bad));
    }
    auto bad=d;bad.parts[0].letter=L"F";CHECK(!read(bad));
    bad=d;bad.parts[2].sizeBytes--;CHECK(!read(bad));
    bad=d;bad.parts[2].label=L"data";CHECK(!read(bad));
    bad=d;bad.parts[2].volumeName.clear();CHECK(!read(bad));
    bad=d;bad.parts[2].fs=L"FAT32";CHECK(!read(bad));
    bad=d;bad.parts.pop_back();CHECK(!read(bad));
    bad=d;bad.parts[3].letter=L"K";CHECK(!read(bad));
    d.parts.clear();d.style=PartitionStyle::MBR;
    make(L"K",L"Windows",100*q::GiB);
    make(L"L",L"Data",411*q::GiB);
    for(auto& x:d.parts) {x.mbrSignature=1234;x.guid.clear();}
    auto bios=q::layout(d,false,25*q::GiB);
    CHECK(q::createdSystem(d,bios,L'K',0,L'L',p) && p.partNumber==1);
    d.parts.front().mbrSignature=0;
    CHECK(!q::createdSystem(d,bios,L'K',0,L'L',p));
}
