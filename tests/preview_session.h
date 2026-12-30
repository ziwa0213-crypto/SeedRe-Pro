#pragma once

// A session lives only as long as the preview window. No callbacks, paths,
// handles or references to production services belong in this model.
namespace preview {
enum class Job { Idle, Scan, Extract, Verify, Backup, Install, Restore, Data, Boot, Quick, Clear, Tool };
enum class Tool {
    Logs=1, Repair=2, RemoveBoot=3, Export=7, Pack=8, Unpack=9, Pending=12,
    Return=13, OldFiles=14, Tidy=15, RemoveApp=16, ClearLogs=17,
    ClearOld=21, Key=24, About=25, Plugins=27, Layout=28
};
enum class Plugin { Install=1, Toggle, Remove, Verify, Repair, Status };
enum class Package { Missing, Disabled, Enabled };
struct Session {
    Job job=Job::Idle;
    int percent=0;
    bool boot=false, old=true, portable=true, pending=true;
    bool backup=false, dataBackup=false, protectedBackup=false;
    Package package=Package::Enabled;

    constexpr bool start(Job next) {
        if (job!=Job::Idle || next==Job::Idle) return false;
        percent=0;
        job=next;
        return true;
    }
    constexpr void cancel() { job=Job::Idle; percent=0; }
    constexpr bool tick() {
        if (job==Job::Idle) return false;
        percent+=job==Job::Scan?10:job==Job::Verify || job==Job::Tool?5:2;
        if (percent<100) return false;
        percent=100;
        job=Job::Idle;
        return true;
    }
    constexpr void plugin(Plugin action) {
        if (action==Plugin::Install) package=Package::Disabled;
        if (action==Plugin::Toggle && package!=Package::Missing)
            package=package==Package::Enabled?Package::Disabled:Package::Enabled;
        if (action==Plugin::Remove) package=Package::Missing;
    }
    constexpr void tool(Tool action) {
        switch (action) {
        case Tool::RemoveBoot: boot=false; break;
        case Tool::Pack: portable=true; break;
        case Tool::Unpack: portable=false; break;
        case Tool::Pending: pending=false; break;
        case Tool::ClearOld: case Tool::Return: old=false; break;
        default: break;
        }
    }
};
} // namespace preview
