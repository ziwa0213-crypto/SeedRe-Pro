#include "plugin_boot.h"

#include "../boot/grub.h"
#include "../common/pathutil.h"
#include "../common/selfarch.h"
#include "ops_internal.h"
#include "staged_identity.h"

#include <windows.h>

namespace seedrecover {
namespace {

bool PlainDirectory(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
           (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

bool EnsurePlainDirectory(const std::wstring& path) {
    if (path.empty()) return false;
    DWORD attrs = GetFileAttributesW(path.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        if (!MakeDirTree(path)) return false;
        attrs = GetFileAttributesW(path.c_str());
    }
    return attrs != INVALID_FILE_ATTRIBUTES &&
           (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
           (attrs & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

}  // namespace

bool PrepareCurrentSystemPluginBootTarget(
    PreparedPluginBootTarget& out, std::string& error) {
    out = {};
    error.clear();
    const std::string prefix = "current-system-plugin-target: ";
    const auto disks = EnumerateDisks(false);
    unsigned matches = 0;
    PartitionInfo target;
    std::wstring serial;
    for (const auto& disk : disks) {
        for (const auto& part : disk.parts) {
            if (!part.isSystem) continue;
            ++matches;
            target = part;
            serial = disk.serial;
        }
    }
    if (matches != 1) {
        error = prefix + (matches == 0
                              ? "running system partition was not found"
                              : "multiple running-system partitions matched");
        return false;
    }
    const std::string identity = BuildStagedTargetIdentity(target, serial);
    if (identity.empty()) {
        error = prefix + "running system partition has no strong target identity";
        return false;
    }
    const std::wstring assetDir = BootAssetDirFor(AppDir());
    if (!PlainDirectory(assetDir) ||
        !PlainDirectory(JoinPath(assetDir, L"bootfiles"))) {
        error = prefix + "core boot asset directory is unavailable";
        return false;
    }
    const std::wstring stateDir =
        ParentDir(plugin::DefaultBootBrokerStateFile());
    if (stateDir.empty() || !EnsurePlainDirectory(stateDir)) {
        error = prefix + "machine Boot Broker state directory is unavailable or unsafe";
        return false;
    }
    const std::wstring backupDir = JoinPath(stateDir, L"plugin-boot-backup");
    if (!EnsurePlainDirectory(backupDir)) {
        error = prefix + "plugin BCD backup directory is unavailable or unsafe";
        return false;
    }

    out.expectedTarget = target;
    out.diskSerial = serial;
    out.plan.platform = IsUefiBootSession() ? PluginBootPlatform::Uefi
                                             : PluginBootPlatform::Bios;
    out.plan.targetIdentity = identity;
    out.plan.assetDir = assetDir;
    out.plan.backupDir = backupDir;
    if (out.plan.platform == PluginBootPlatform::Bios) {
        out.plan.deployRoot = SystemDrive();
        if (target.letter.empty() ||
            _wcsicmp(out.plan.deployRoot.c_str(),
                     (target.letter + L":\\").c_str()) != 0) {
            error = prefix + "BIOS deployment root differs from the running system volume";
            out = {};
            return false;
        }
    } else {
        bool guidMatched = false;
        std::string log;
        if (!AcquireEspRoot(out.plan.deployRoot, guidMatched, log,
                            static_cast<int>(target.diskIndex),
                            &out.espIdentity)) {
            error = prefix + "no verified ESP belongs to the running system disk";
            if (!log.empty()) error += "\n" + log;
            out = {};
            return false;
        }
        out.hasEspIdentity = true;
    }
    return true;
}

void ReleasePreparedPluginBootTarget(PreparedPluginBootTarget& target) {
    if (target.hasEspIdentity && !target.plan.deployRoot.empty()) {
        std::string log;
        UnmountEsp(target.plan.deployRoot, log);
    }
    target = {};
}

}  // namespace seedrecover
